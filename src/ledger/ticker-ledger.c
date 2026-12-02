/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger.c - accounts and transactions in the store; holdings,
 * income, reconciliation and imports.
 *
 * Imports are idempotent: each transaction carries a fingerprint, unique
 * per account (UNIQUE (account_id, fingerprint)), and is inserted with
 * INSERT OR IGNORE, so a row already imported is counted a duplicate and
 * left alone. An import runs in one transaction: it lands whole or not at
 * all. A dry run asks the same questions and writes nothing.
 */

#include <string.h>

#include "ticker.h"
#include "../store/ticker-store-private.h"
#include "../config/ticker-yaml-private.h"

struct _TickerLedger
{
	GObject parent_instance;

	TickerStore *store;
};

G_DEFINE_FINAL_TYPE(TickerLedger, ticker_ledger, G_TYPE_OBJECT)

G_DEFINE_BOXED_TYPE(TickerImportReport, ticker_import_report, ticker_import_report_ref, ticker_import_report_unref)
G_DEFINE_BOXED_TYPE(TickerReconcileItem, ticker_reconcile_item, ticker_reconcile_item_ref,
	ticker_reconcile_item_unref)

enum
{
	SIGNAL_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

#define ACCOUNT_COLUMNS "id, name, broker, number, type, currency, cost_method, opened, closed, notes"
#define TRANSACTION_COLUMNS \
	"id, account_id, day, settle_day, kind, symbol, quantity, price, amount, fees, currency, description, " \
	"fingerprint, import_id"

/* ---------------------------------------------------------------------------
 * Boxed results
 * ------------------------------------------------------------------------- */

/**
 * ticker_import_report_ref:
 * @self: a report
 *
 * Returns: (transfer full): @self
 */
TickerImportReport *
ticker_import_report_ref(
	TickerImportReport *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_import_report_unref:
 * @self: a report
 *
 * Drops a reference.
 */
void
ticker_import_report_unref(
	TickerImportReport *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->format);
	g_ptr_array_unref(self->accounts_created);
	g_ptr_array_unref(self->warnings);
	g_free(self);
}

/**
 * ticker_reconcile_item_ref:
 * @self: an item
 *
 * Returns: (transfer full): @self
 */
TickerReconcileItem *
ticker_reconcile_item_ref(
	TickerReconcileItem *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_reconcile_item_unref:
 * @self: an item
 *
 * Drops a reference.
 */
void
ticker_reconcile_item_unref(
	TickerReconcileItem *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self);
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_ledger_dispose(
	GObject *object
){
	g_clear_object(&TICKER_LEDGER(object)->store);

	G_OBJECT_CLASS(ticker_ledger_parent_class)->dispose(object);
}

static void
ticker_ledger_class_init(
	TickerLedgerClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_ledger_dispose;

	/**
	 * TickerLedger::changed:
	 * @self: the ledger
	 * @what: "accounts", "transactions" or "import"
	 *
	 * Stored accounts or transactions changed.
	 */
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
		NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
ticker_ledger_init(
	TickerLedger *self
){
	(void)self;
}

/**
 * ticker_ledger_new:
 * @store: the store
 *
 * Returns: (transfer full): a ledger over @store
 */
TickerLedger *
ticker_ledger_new(
	TickerStore *store
){
	TickerLedger *self;

	g_return_val_if_fail(TICKER_IS_STORE(store), NULL);

	self = g_object_new(TICKER_TYPE_LEDGER, NULL);
	self->store = g_object_ref(store);
	return self;
}

/* ---------------------------------------------------------------------------
 * Rows
 * ------------------------------------------------------------------------- */

static TickerAccount *
account_from_row(
	OrmRow *row
){
	TickerAccount *account;
	gint value;

	account = ticker_account_new(ticker_store_row_string(row, 1));
	account->id = orm_row_get_integer(row, 0);
	account->broker = g_strdup(ticker_store_row_string(row, 2));
	account->number = g_strdup(ticker_store_row_string(row, 3));
	if (ticker_enum_from_nick(TICKER_TYPE_ACCOUNT_TYPE, ticker_store_row_string(row, 4), &value))
		account->type = (TickerAccountType)value;
	g_strlcpy(account->currency, ticker_store_row_string(row, 5) != NULL ? ticker_store_row_string(row, 5) : "USD", 4);
	if (ticker_enum_from_nick(TICKER_TYPE_COST_METHOD, ticker_store_row_string(row, 6), &value))
		account->cost_method = (TickerCostMethod)value;
	account->opened = ticker_store_row_day(row, 7);
	account->closed = ticker_store_row_day(row, 8);
	account->notes = g_strdup(ticker_store_row_string(row, 9));
	return account;
}

static TickerTransaction *
transaction_from_row(
	OrmRow *row
){
	TickerTransaction *t;
	gint kind;

	if (!ticker_enum_from_nick(TICKER_TYPE_TRANSACTION_KIND, ticker_store_row_string(row, 4), &kind))
		kind = TICKER_TRANSACTION_KIND_OTHER;
	t = ticker_transaction_new((TickerTransactionKind)kind, ticker_store_row_day(row, 2));
	t->id = orm_row_get_integer(row, 0);
	t->account_id = orm_row_get_integer(row, 1);
	t->settle_day = ticker_store_row_day(row, 3);
	t->symbol = g_strdup(ticker_store_row_string(row, 5));
	t->quantity = ticker_store_row_decimal(row, 6);
	t->price = ticker_store_row_decimal(row, 7);
	t->amount = ticker_store_row_decimal(row, 8);
	t->fees = ticker_store_row_decimal(row, 9);
	g_strlcpy(t->currency, ticker_store_row_string(row, 10) != NULL ? ticker_store_row_string(row, 10) : "USD", 4);
	t->description = g_strdup(ticker_store_row_string(row, 11));
	t->fingerprint = g_strdup(ticker_store_row_string(row, 12));
	t->import_id = orm_row_is_null(row, 13) ? 0 : orm_row_get_integer(row, 13);
	return t;
}

/* the integer a one-column query answers, or -1 */
static gint64
scalar(
	TickerStore  *store,
	GError      **error,
	const gchar  *sql
){
	g_autoptr(OrmResult) result = ticker_store_query(store, error, sql, NULL);

	if (result == NULL || !orm_result_next(result))
		return -1;
	return orm_row_get_integer(orm_result_get_row(result), 0);
}

/* ---------------------------------------------------------------------------
 * Accounts
 * ------------------------------------------------------------------------- */

/**
 * ticker_ledger_list_accounts:
 * @self: a ledger
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerAccount) (nullable): every
 *   account, by name
 */
GPtrArray *
ticker_ledger_list_accounts(
	TickerLedger  *self,
	GError       **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *accounts;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT " ACCOUNT_COLUMNS " FROM accounts ORDER BY name", NULL);
	if (result == NULL)
		return NULL;
	accounts = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_account_unref);
	while (orm_result_next(result))
		g_ptr_array_add(accounts, account_from_row(orm_result_get_row(result)));
	return accounts;
}

/**
 * ticker_ledger_find_account:
 * @self: a ledger
 * @name_or_number: an account's name, number (or its last four digits) or id
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the account
 */
TickerAccount *
ticker_ledger_find_account(
	TickerLedger  *self,
	const gchar   *name_or_number,
	GError       **error
){
	g_autoptr(GPtrArray) accounts = NULL;
	TickerAccount *found;
	gint64 id;
	guint i;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);
	g_return_val_if_fail(name_or_number != NULL, NULL);

	accounts = ticker_ledger_list_accounts(self, error);
	if (accounts == NULL)
		return NULL;
	found = NULL;
	if (!g_ascii_string_to_signed(name_or_number, 10, 1, G_MAXINT64, &id, NULL))
		id = 0;
	/* exact name, number or id first; then a name ignoring case; then the last digits */
	for (i = 0; i < accounts->len && found == NULL; i++) {
		TickerAccount *account = g_ptr_array_index(accounts, i);

		if (g_strcmp0(account->name, name_or_number) == 0 || g_strcmp0(account->number, name_or_number) == 0 ||
		    (id != 0 && account->id == id))
			found = account;
	}
	for (i = 0; i < accounts->len && found == NULL; i++) {
		TickerAccount *account = g_ptr_array_index(accounts, i);

		if (g_ascii_strcasecmp(account->name, name_or_number) == 0)
			found = account;
	}
	for (i = 0; i < accounts->len && found == NULL; i++) {
		TickerAccount *account = g_ptr_array_index(accounts, i);

		if (account->number != NULL && strlen(name_or_number) >= 4 && g_str_has_suffix(account->number, name_or_number))
			found = account;
	}
	if (found == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"there is no account '%s' (see 'libreticker account list')", name_or_number);
		return NULL;
	}
	return ticker_account_ref(found);
}

/**
 * ticker_ledger_get_account:
 * @self: a ledger
 * @id: an account id
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the account
 */
TickerAccount *
ticker_ledger_get_account(
	TickerLedger  *self,
	gint64         id,
	GError       **error
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT " ACCOUNT_COLUMNS " FROM accounts WHERE id = ?",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no account %" G_GINT64_FORMAT, id);
		return NULL;
	}
	return account_from_row(orm_result_get_row(result));
}

/* whether another account (not @except) already has @name */
static gboolean
name_taken(
	TickerLedger *self,
	const gchar  *name,
	gint64        except
){
	g_autoptr(OrmResult) result = NULL;

	result = ticker_store_query(self->store, NULL, "SELECT id FROM accounts WHERE name = ? AND id != ?",
		ticker_store_value_string(name), ticker_store_value_int(except), NULL);
	return result != NULL && orm_result_next(result);
}

/* stores @account (in the current transaction, if any); sets its id */
static gboolean
insert_account(
	TickerLedger   *self,
	TickerAccount  *account,
	GError        **error
){
	if (account->name == NULL || *account->name == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "an account needs a name");
		return FALSE;
	}
	if (name_taken(self, account->name, 0)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "there already is an account named '%s'", account->name);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error,
			"INSERT INTO accounts (name, broker, number, type, currency, cost_method, opened, closed, notes,"
			" created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
			ticker_store_value_string(account->name),
			ticker_store_value_string(account->broker),
			ticker_store_value_string(account->number),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_ACCOUNT_TYPE, account->type)),
			ticker_store_value_string(account->currency),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_COST_METHOD, account->cost_method)),
			ticker_store_value_day(account->opened),
			ticker_store_value_day(account->closed),
			ticker_store_value_string(account->notes),
			ticker_store_value_int(g_get_real_time()),
			NULL))
		return FALSE;
	account->id = scalar(self->store, error, "SELECT last_insert_rowid()");
	return account->id > 0;
}

/**
 * ticker_ledger_add_account:
 * @self: a ledger
 * @account: an account (its id is set)
 * @error: return location for a %TICKER_ERROR_CONFLICT (the name is
 *   taken) or %TICKER_ERROR_STORE error
 *
 * Stores a new account.
 *
 * Returns: %FALSE on failure
 */
gboolean
ticker_ledger_add_account(
	TickerLedger   *self,
	TickerAccount  *account,
	GError        **error
){
	g_return_val_if_fail(TICKER_IS_LEDGER(self), FALSE);
	g_return_val_if_fail(account != NULL, FALSE);

	if (!insert_account(self, account, error))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "accounts");
	return TRUE;
}

/**
 * ticker_ledger_update_account:
 * @self: a ledger
 * @account: a stored account, changed
 * @error: return location for an error
 *
 * Saves an account's name, broker, number, type, currency, cost method,
 * dates and notes.
 *
 * Returns: %FALSE on failure
 */
gboolean
ticker_ledger_update_account(
	TickerLedger   *self,
	TickerAccount  *account,
	GError        **error
){
	g_autoptr(TickerAccount) existing = NULL;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), FALSE);
	g_return_val_if_fail(account != NULL, FALSE);

	existing = ticker_ledger_get_account(self, account->id, error);
	if (existing == NULL)
		return FALSE;
	if (name_taken(self, account->name, account->id)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "there already is an account named '%s'", account->name);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error,
			"UPDATE accounts SET name = ?, broker = ?, number = ?, type = ?, currency = ?, cost_method = ?,"
			" opened = ?, closed = ?, notes = ? WHERE id = ?",
			ticker_store_value_string(account->name),
			ticker_store_value_string(account->broker),
			ticker_store_value_string(account->number),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_ACCOUNT_TYPE, account->type)),
			ticker_store_value_string(account->currency),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_COST_METHOD, account->cost_method)),
			ticker_store_value_day(account->opened),
			ticker_store_value_day(account->closed),
			ticker_store_value_string(account->notes),
			ticker_store_value_int(account->id),
			NULL))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "accounts");
	return TRUE;
}

/**
 * ticker_ledger_delete_account:
 * @self: a ledger
 * @id: an account id
 * @error: return location for an error
 *
 * Deletes an account with its transactions and reported holdings.
 *
 * Returns: %FALSE on failure
 */
gboolean
ticker_ledger_delete_account(
	TickerLedger  *self,
	gint64         id,
	GError       **error
){
	g_autoptr(TickerAccount) existing = NULL;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), FALSE);

	existing = ticker_ledger_get_account(self, id, error);
	if (existing == NULL || !ticker_store_begin(self->store, error))
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM transactions WHERE account_id = ?",
			ticker_store_value_int(id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM holdings_reported WHERE account_id = ?",
			ticker_store_value_int(id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM accounts WHERE id = ?", ticker_store_value_int(id), NULL)) {
		ticker_store_rollback(self->store);
		return FALSE;
	}
	if (!ticker_store_commit(self->store, error))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "accounts");
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Transactions
 * ------------------------------------------------------------------------- */

/* stores @t; *added is FALSE when its fingerprint is already in the account */
static gboolean
insert_transaction(
	TickerLedger       *self,
	TickerTransaction  *t,
	gboolean           *added,
	GError            **error
){
	gint64 changes;

	if (!ticker_store_exec(self->store, error,
			"INSERT OR IGNORE INTO transactions (account_id, day, settle_day, kind, symbol, quantity, price, amount,"
			" fees, currency, description, fingerprint, import_id, created_at) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
			ticker_store_value_int(t->account_id),
			ticker_store_value_int(t->day),
			ticker_store_value_day(t->settle_day),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_TRANSACTION_KIND, t->kind)),
			ticker_store_value_string(t->symbol),
			ticker_store_value_decimal(&t->quantity),
			ticker_store_value_decimal(&t->price),
			ticker_store_value_decimal(&t->amount),
			ticker_store_value_decimal(&t->fees),
			ticker_store_value_string(t->currency),
			ticker_store_value_string(t->description),
			ticker_store_value_string(t->fingerprint),
			t->import_id > 0 ? ticker_store_value_int(t->import_id) : ticker_store_value_string(NULL),
			ticker_store_value_int(g_get_real_time()),
			NULL))
		return FALSE;
	changes = scalar(self->store, error, "SELECT changes()");
	if (changes < 0)
		return FALSE;
	*added = changes > 0;
	if (*added)
		t->id = scalar(self->store, NULL, "SELECT last_insert_rowid()");
	return TRUE;
}

/**
 * ticker_ledger_add_transaction:
 * @self: a ledger
 * @transaction: a transaction of a stored account (its id is set)
 * @error: return location for an error; %TICKER_ERROR_CONFLICT when the
 *   account already has its fingerprint
 *
 * Stores one transaction entered by hand.
 *
 * Returns: %FALSE on failure
 */
gboolean
ticker_ledger_add_transaction(
	TickerLedger       *self,
	TickerTransaction  *transaction,
	GError            **error
){
	g_autoptr(TickerAccount) account = NULL;
	gboolean added;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), FALSE);
	g_return_val_if_fail(transaction != NULL, FALSE);

	account = ticker_ledger_get_account(self, transaction->account_id, error);
	if (account == NULL)
		return FALSE;
	if (!ticker_day_is_valid(transaction->day)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a transaction needs a date");
		return FALSE;
	}
	if (!insert_transaction(self, transaction, &added, error))
		return FALSE;
	if (!added) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "the account already has this transaction");
		return FALSE;
	}
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "transactions");
	return TRUE;
}

/**
 * ticker_ledger_delete_transaction:
 * @self: a ledger
 * @id: a transaction id
 * @error: return location for an error
 *
 * Deletes one transaction.
 *
 * Returns: %FALSE on failure (%TICKER_ERROR_NOT_FOUND when there is none)
 */
gboolean
ticker_ledger_delete_transaction(
	TickerLedger  *self,
	gint64         id,
	GError       **error
){
	g_return_val_if_fail(TICKER_IS_LEDGER(self), FALSE);

	if (!ticker_store_exec(self->store, error, "DELETE FROM transactions WHERE id = ?", ticker_store_value_int(id), NULL))
		return FALSE;
	if (scalar(self->store, error, "SELECT changes()") <= 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no transaction %" G_GINT64_FORMAT, id);
		return FALSE;
	}
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "transactions");
	return TRUE;
}

/**
 * ticker_ledger_list_transactions:
 * @self: a ledger
 * @account_id: an account, or 0 for all
 * @symbol: (nullable): only this security
 * @from: the first day, or %TICKER_DAY_NONE
 * @to: the last day, or %TICKER_DAY_NONE
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type TickerTransaction) (nullable): the
 *   transactions, in replay order
 */
GPtrArray *
ticker_ledger_list_transactions(
	TickerLedger  *self,
	gint64         account_id,
	const gchar   *symbol,
	TickerDay      from,
	TickerDay      to,
	GError       **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autofree gchar *normal = NULL;
	GPtrArray *transactions;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);

	normal = symbol != NULL ? ticker_symbol_normalize(symbol) : NULL;
	result = ticker_store_query(self->store, error,
		"SELECT " TRANSACTION_COLUMNS " FROM transactions"
		" WHERE (? = 0 OR account_id = ?) AND (? IS NULL OR symbol = ?) AND day BETWEEN ? AND ?"
		" ORDER BY day, id",
		ticker_store_value_int(account_id), ticker_store_value_int(account_id),
		ticker_store_value_string(normal), ticker_store_value_string(normal),
		ticker_store_value_int(from == TICKER_DAY_NONE ? TICKER_DAY_MIN : from),
		ticker_store_value_int(to == TICKER_DAY_NONE ? TICKER_DAY_MAX : to),
		NULL);
	if (result == NULL)
		return NULL;
	transactions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_transaction_unref);
	while (orm_result_next(result))
		g_ptr_array_add(transactions, transaction_from_row(orm_result_get_row(result)));
	g_ptr_array_sort_values(transactions, (GCompareFunc)ticker_transaction_compare);
	return transactions;
}

/* ---------------------------------------------------------------------------
 * Holdings, income, reconciliation
 * ------------------------------------------------------------------------- */

/**
 * ticker_ledger_compute:
 * @self: a ledger
 * @account_id: an account, or 0 for every account
 * @as_of: the last day to count, or %TICKER_DAY_NONE
 * @error: return location for an error
 *
 * Works holdings out from the transactions, each account with its own
 * cost method. Across accounts, positions stay per account (their
 * @account_id) and the cash, realized gains and issues add up.
 *
 * Returns: (transfer full) (nullable): the state
 */
TickerLedgerState *
ticker_ledger_compute(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay      as_of,
	GError       **error
){
	g_autoptr(GPtrArray) accounts = NULL;
	TickerLedgerState *total;
	guint i;
	guint j;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);

	if (account_id != 0) {
		TickerAccount *account = ticker_ledger_get_account(self, account_id, error);

		if (account == NULL)
			return NULL;
		accounts = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_account_unref);
		g_ptr_array_add(accounts, account);
	} else {
		accounts = ticker_ledger_list_accounts(self, error);
		if (accounts == NULL)
			return NULL;
	}
	{
		g_autoptr(GPtrArray) none = g_ptr_array_new();

		total = ticker_lots_compute(none, TICKER_COST_METHOD_FIFO, as_of);
	}
	for (i = 0; i < accounts->len; i++) {
		TickerAccount *account = g_ptr_array_index(accounts, i);
		g_autoptr(GPtrArray) transactions = NULL;
		g_autoptr(TickerLedgerState) state = NULL;

		transactions = ticker_ledger_list_transactions(self, account->id, NULL, TICKER_DAY_NONE, as_of, error);
		if (transactions == NULL) {
			ticker_ledger_state_unref(total);
			return NULL;
		}
		state = ticker_lots_compute(transactions, account->cost_method, as_of);
		for (j = 0; j < state->lots->len; j++)
			g_ptr_array_add(total->lots, ticker_lot_ref(g_ptr_array_index(state->lots, j)));
		for (j = 0; j < state->positions->len; j++)
			g_ptr_array_add(total->positions, ticker_position_ref(g_ptr_array_index(state->positions, j)));
		for (j = 0; j < state->issues->len; j++)
			g_ptr_array_add(total->issues, g_strdup_printf("%s: %s", account->name,
				(const gchar *)g_ptr_array_index(state->issues, j)));
		ticker_decimal_add(&total->cash, &state->cash, &total->cash, NULL);
		ticker_decimal_add(&total->realized, &state->realized, &total->realized, NULL);
	}
	return total;
}

/**
 * ticker_ledger_list_income:
 * @self: a ledger
 * @account_id: an account, or 0 for all
 * @from: the first day, or %TICKER_DAY_NONE
 * @to: the last day, or %TICKER_DAY_NONE
 * @error: return location for an error
 *
 * The income received: dividends, interest and capital gain
 * distributions, as paid into the accounts (reinvested ones included:
 * the reinvestment is its own transaction).
 *
 * Returns: (transfer full) (element-type TickerTransaction) (nullable): the
 *   income transactions, by day
 */
GPtrArray *
ticker_ledger_list_income(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay      from,
	TickerDay      to,
	GError       **error
){
	GPtrArray *all;
	guint i;

	all = ticker_ledger_list_transactions(self, account_id, NULL, from, to, error);
	if (all == NULL)
		return NULL;
	for (i = all->len; i > 0; i--)
		if (!ticker_transaction_kind_is_income(((TickerTransaction *)g_ptr_array_index(all, i - 1))->kind))
			g_ptr_array_remove_index(all, i - 1);
	return all;
}

/* the day of the latest reported holdings of an account, or NONE */
static TickerDay
latest_report(
	TickerLedger *self,
	gint64        account_id
){
	g_autoptr(OrmResult) result = NULL;

	result = ticker_store_query(self->store, NULL, "SELECT MAX(day) FROM holdings_reported WHERE account_id = ?",
		ticker_store_value_int(account_id), NULL);
	if (result == NULL || !orm_result_next(result) || orm_row_is_null(orm_result_get_row(result), 0))
		return TICKER_DAY_NONE;
	return (TickerDay)orm_row_get_integer(orm_result_get_row(result), 0);
}

static TickerReconcileItem *
item_new(
	gint64       account_id,
	const gchar *symbol
){
	TickerReconcileItem *item;

	item = g_new0(TickerReconcileItem, 1);
	g_atomic_ref_count_init(&item->ref_count);
	item->account_id = account_id;
	item->symbol = g_strdup(symbol);
	return item;
}

static gint
compare_items(
	gconstpointer a,
	gconstpointer b
){
	return strcmp((*(TickerReconcileItem * const *)a)->symbol, (*(TickerReconcileItem * const *)b)->symbol);
}

/**
 * ticker_ledger_reconcile:
 * @self: a ledger
 * @account_id: an account
 * @day: (out) (optional): the day of the broker's report compared with
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error when the
 *   account has no reported holdings (import a positions export first)
 *
 * Compares the holdings the broker last reported with what the ledger
 * holds on that day, security by security: shares that agree to a
 * thousandth, and both cost bases.
 *
 * Returns: (transfer full) (element-type TickerReconcileItem) (nullable):
 *   one item per security either side holds
 */
GPtrArray *
ticker_ledger_reconcile(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay     *day,
	GError       **error
){
	g_autoptr(TickerLedgerState) state = NULL;
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GHashTable) items = NULL;
	GPtrArray *out;
	TickerDay reported;
	GHashTableIter iter;
	gpointer value;
	TickerDecimal tolerance;
	guint i;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);

	reported = latest_report(self, account_id);
	if (reported == TICKER_DAY_NONE) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"the broker's holdings were never imported for this account: import a positions export first");
		return NULL;
	}
	if (day != NULL)
		*day = reported;
	state = ticker_ledger_compute(self, account_id, reported, error);
	if (state == NULL)
		return NULL;
	items = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)ticker_reconcile_item_unref);
	result = ticker_store_query(self->store, error,
		"SELECT symbol, quantity, cost FROM holdings_reported WHERE account_id = ? AND day = ?",
		ticker_store_value_int(account_id), ticker_store_value_int(reported), NULL);
	if (result == NULL)
		return NULL;
	while (orm_result_next(result)) {
		OrmRow *row = orm_result_get_row(result);
		TickerReconcileItem *item = item_new(account_id, ticker_store_row_string(row, 0));

		item->reported = ticker_store_row_decimal(row, 1);
		item->reported_cost = ticker_store_row_decimal(row, 2);
		g_hash_table_insert(items, item->symbol, item);
	}
	for (i = 0; i < state->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(state->positions, i);
		TickerReconcileItem *item = g_hash_table_lookup(items, position->symbol);

		if (item == NULL) {
			if (ticker_decimal_is_zero(&position->quantity))
				continue;
			item = item_new(account_id, position->symbol);
			g_hash_table_insert(items, item->symbol, item);
		}
		item->computed = position->quantity;
		item->computed_cost = position->cost;
	}
	tolerance = ticker_decimal_from_units(1000);   /* 0.001 share */
	out = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_reconcile_item_unref);
	g_hash_table_iter_init(&iter, items);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		TickerReconcileItem *item = value;
		TickerDecimal difference;

		ticker_decimal_sub(&item->reported, &item->computed, &difference, NULL);
		ticker_decimal_abs(&difference, &difference, NULL);
		item->agrees = ticker_decimal_compare(&difference, &tolerance) <= 0;
		g_ptr_array_add(out, ticker_reconcile_item_ref(item));
	}
	g_ptr_array_sort(out, compare_items);
	return out;
}

/* ---------------------------------------------------------------------------
 * Imports
 * ------------------------------------------------------------------------- */

/* the account a batch key names: forced, known by number or name, or new */
static TickerAccount *
resolve_account(
	TickerLedger       *self,
	TickerImportBatch  *batch,
	const gchar        *key,
	TickerAccount      *into,
	gboolean            dry_run,
	TickerImportReport *report,
	GHashTable         *resolved,
	GError            **error
){
	TickerAccount *account;
	TickerAccount *hint;
	g_autoptr(GPtrArray) accounts = NULL;
	guint i;

	if (into != NULL)
		return into;
	account = g_hash_table_lookup(resolved, key);
	if (account != NULL)
		return account;
	/* what the file says about the account */
	hint = NULL;
	for (i = 0; i < batch->accounts->len && hint == NULL; i++) {
		TickerAccount *candidate = g_ptr_array_index(batch->accounts, i);

		if (g_strcmp0(candidate->number != NULL ? candidate->number : candidate->name, key) == 0)
			hint = candidate;
	}
	/* an account with that number, else that name */
	accounts = ticker_ledger_list_accounts(self, error);
	if (accounts == NULL)
		return NULL;
	for (i = 0; i < accounts->len && account == NULL; i++) {
		TickerAccount *known = g_ptr_array_index(accounts, i);

		if ((known->number != NULL && g_strcmp0(known->number, key) == 0) ||
		    (known->number == NULL && g_strcmp0(known->name, key) == 0))
			account = ticker_account_ref(known);
	}
	if (account == NULL) {
		g_autofree gchar *name = NULL;
		g_autofree gchar *redacted = NULL;

		account = ticker_account_new(hint != NULL ? hint->name : key);
		account->broker = g_strdup(hint != NULL ? hint->broker : batch->format);
		account->number = g_strdup(hint != NULL ? hint->number : NULL);
		/* "Individual" twice (two brokers, two accounts): the number tells them apart */
		redacted = ticker_account_redacted_number(account);
		if (name_taken(self, account->name, 0) && redacted != NULL) {
			name = g_strdup_printf("%s %s", account->name, redacted);
			g_free(account->name);
			account->name = g_steal_pointer(&name);
		}
		if (!dry_run && !insert_account(self, account, error)) {
			ticker_account_unref(account);
			return NULL;
		}
		g_ptr_array_add(report->accounts_created, g_strdup(account->name));
	}
	g_hash_table_insert(resolved, g_strdup(key), account);
	return account;
}

/* whether the account already has a transaction with @fingerprint */
static gboolean
known_fingerprint(
	TickerLedger *self,
	gint64        account_id,
	const gchar  *fingerprint
){
	g_autoptr(OrmResult) result = NULL;

	if (account_id <= 0 || fingerprint == NULL)
		return FALSE;
	result = ticker_store_query(self->store, NULL, "SELECT 1 FROM transactions WHERE account_id = ? AND fingerprint = ?",
		ticker_store_value_int(account_id), ticker_store_value_string(fingerprint), NULL);
	return result != NULL && orm_result_next(result);
}

/**
 * ticker_ledger_import:
 * @self: a ledger
 * @batch: what a file says
 * @into: (nullable): put every transaction into this account rather than
 *   the accounts the file names
 * @file: (nullable): the file's name, for the record
 * @dry_run: %TRUE to work out what would happen and write nothing
 * @error: return location for an error
 *
 * Applies an import batch in one transaction: accounts the file names
 * and the ledger lacks are created (matched by number, else by name);
 * transactions are added unless their account already has their
 * fingerprint (then they are duplicates); reported holdings replace those
 * of the same day. Importing a file twice adds nothing the second time.
 *
 * Returns: (transfer full) (nullable): what was (or would be) done
 */
TickerImportReport *
ticker_ledger_import(
	TickerLedger       *self,
	TickerImportBatch  *batch,
	TickerAccount      *into,
	const gchar        *file,
	gboolean            dry_run,
	GError            **error
){
	g_autoptr(TickerImportReport) report = NULL;
	g_autoptr(GHashTable) resolved = NULL;
	g_autoptr(GArray) reported = NULL;
	gint64 import_id;
	guint i;

	g_return_val_if_fail(TICKER_IS_LEDGER(self), NULL);
	g_return_val_if_fail(batch != NULL, NULL);

	report = g_new0(TickerImportReport, 1);
	g_atomic_ref_count_init(&report->ref_count);
	report->format = g_strdup(batch->format);
	report->rows = batch->rows;
	report->skipped = batch->skipped;
	report->dry_run = dry_run;
	report->accounts_created = g_ptr_array_new_with_free_func(g_free);
	report->warnings = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; i < batch->warnings->len; i++)
		g_ptr_array_add(report->warnings, g_strdup(g_ptr_array_index(batch->warnings, i)));
	resolved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		into != NULL ? NULL : (GDestroyNotify)ticker_account_unref);

	if (!dry_run && !ticker_store_begin(self->store, error))
		return NULL;
	import_id = 0;
	if (!dry_run) {
		if (!ticker_store_exec(self->store, error,
				"INSERT INTO imports (format, file, imported_at, rows, added, duplicates, skipped, warnings)"
				" VALUES (?,?,?,0,0,0,0,0)",
				ticker_store_value_string(batch->format), ticker_store_value_string(file),
				ticker_store_value_int(g_get_real_time()), NULL))
			goto fail;
		import_id = scalar(self->store, error, "SELECT last_insert_rowid()");
		if (import_id <= 0)
			goto fail;
	}

	/* the transactions */
	for (i = 0; i < batch->transactions->len; i++) {
		TickerTransaction *t = g_ptr_array_index(batch->transactions, i);
		const gchar *key = g_ptr_array_index(batch->transaction_accounts, i);
		g_autoptr(TickerTransaction) copy = NULL;
		TickerAccount *account;
		gboolean added;

		account = resolve_account(self, batch, key, into, dry_run, report, resolved, error);
		if (account == NULL)
			goto fail;
		if (dry_run) {
			if (known_fingerprint(self, account->id, t->fingerprint))
				report->duplicates++;
			else
				report->added++;
			continue;
		}
		copy = ticker_transaction_dup(t);
		copy->account_id = account->id;
		copy->import_id = import_id;
		if (!insert_transaction(self, copy, &added, error))
			goto fail;
		if (added)
			report->added++;
		else
			report->duplicates++;
	}

	/* the holdings the broker reported, replacing that day's */
	for (i = 0; i < batch->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(batch->positions, i);
		const gchar *key = g_ptr_array_index(batch->position_accounts, i);
		TickerAccount *account;

		account = resolve_account(self, batch, key, into, dry_run, report, resolved, error);
		if (account == NULL)
			goto fail;
		report->positions++;
		if (dry_run)
			continue;
		if (reported == NULL)
			reported = g_array_new(FALSE, FALSE, sizeof(gint64));
		g_array_append_val(reported, account->id);
		if (!ticker_store_exec(self->store, error,
				"INSERT OR REPLACE INTO holdings_reported (account_id, day, symbol, quantity, cost, basis_known,"
				" import_id) VALUES (?,?,?,?,?,?,?)",
				ticker_store_value_int(account->id), ticker_store_value_int(batch->snapshot_day),
				ticker_store_value_string(position->symbol), ticker_store_value_decimal(&position->quantity),
				position->basis_known ? ticker_store_value_decimal(&position->cost) : ticker_store_value_string(NULL),
				ticker_store_value_int(position->basis_known ? 1 : 0), ticker_store_value_int(import_id), NULL))
			goto fail;
	}
	/* holdings no longer reported that day are gone from the account */
	for (i = 0; reported != NULL && i < reported->len; i++) {
		if (!ticker_store_exec(self->store, error,
				"DELETE FROM holdings_reported WHERE account_id = ? AND day = ? AND (import_id IS NULL OR import_id != ?)",
				ticker_store_value_int(g_array_index(reported, gint64, i)), ticker_store_value_int(batch->snapshot_day),
				ticker_store_value_int(import_id), NULL))
			goto fail;
	}

	if (!dry_run) {
		if (!ticker_store_exec(self->store, error,
				"UPDATE imports SET rows = ?, added = ?, duplicates = ?, skipped = ?, warnings = ? WHERE id = ?",
				ticker_store_value_int(report->rows), ticker_store_value_int(report->added),
				ticker_store_value_int(report->duplicates), ticker_store_value_int(report->skipped),
				ticker_store_value_int(report->warnings->len), ticker_store_value_int(import_id), NULL) ||
		    !ticker_store_commit(self->store, error))
			goto fail;
		report->import_id = import_id;
		g_signal_emit(self, signals[SIGNAL_CHANGED], 0, "import");
	}
	return g_steal_pointer(&report);

fail:
	if (!dry_run)
		ticker_store_rollback(self->store);
	return NULL;
}
