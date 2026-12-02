/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-ledger.c - accounts, transactions, imports, holdings,
 * received income, realized gains and reconciliation.
 *
 * Every write goes through the ledger (TickerLedger), which validates,
 * stores in one transaction and announces the change; these commands read
 * arguments and present results. An account argument is a name, a number
 * (or its last four digits) or an id.
 */

#include <math.h>
#include <string.h>

#include "ticker-commands-private.h"
#include "../market/ticker-market-rows-private.h"
#include "../ledger/ticker-ledger-rows-private.h"

/* the --account argument's account, NULL when not given (all accounts);
 * FALSE with the invocation answered when it names no account */
static gboolean
account_arg(
	TickerCommandInvocation  *invocation,
	const gchar              *name,
	TickerAccount           **out
){
	TickerLedger *ledger;
	const gchar *text;
	GError *error = NULL;

	*out = NULL;
	text = ticker_command_invocation_get_string(invocation, name);
	if (text == NULL || *text == '\0')
		return TRUE;
	ledger = ticker_context_get_ledger(ticker_command_invocation_get_context(invocation));
	*out = ticker_ledger_find_account(ledger, text, &error);
	if (*out == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return FALSE;
	}
	return TRUE;
}

/* a record result taking @record (new_record only references it) */
static TickerCommandResult *
record_result(
	LqlRecord *record
){
	TickerCommandResult *result = ticker_command_result_new_record(record);

	lql_record_unref(record);
	return result;
}

static TickerLedger *
ledger_of(
	TickerCommandInvocation *invocation
){
	return ticker_context_get_ledger(ticker_command_invocation_get_context(invocation));
}

static void
add_account_param(
	TickerCommand    *command,
	TickerParamFlags  flags,
	const gchar      *description
){
	ticker_command_add_string(command, "account", description, TICKER_PARAM_KIND_PLAIN, flags, NULL);
}

/* ---------------------------------------------------------------------------
 * Accounts
 * ------------------------------------------------------------------------- */

static void
account_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) accounts = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error = NULL;
	guint i;

	(void)user_data;
	accounts = ticker_ledger_list_accounts(ledger_of(invocation), &error);
	if (accounts == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	ticker_rows_account_columns(table);
	for (i = 0; i < accounts->len; i++)
		lql_table_take_row(table, ticker_rows_account(g_ptr_array_index(accounts, i)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* sets the account fields the invocation gives */
static void
apply_account_args(
	TickerCommandInvocation *invocation,
	TickerAccount           *account
){
	if (ticker_command_invocation_has_arg(invocation, "broker")) {
		g_free(account->broker);
		account->broker = g_strdup(ticker_command_invocation_get_string(invocation, "broker"));
	}
	if (ticker_command_invocation_has_arg(invocation, "number")) {
		g_free(account->number);
		account->number = g_strdup(ticker_command_invocation_get_string(invocation, "number"));
	}
	if (ticker_command_invocation_has_arg(invocation, "type"))
		account->type = (TickerAccountType)ticker_command_invocation_get_enum(invocation, "type");
	if (ticker_command_invocation_has_arg(invocation, "cost_method"))
		account->cost_method = (TickerCostMethod)ticker_command_invocation_get_enum(invocation, "cost_method");
	if (ticker_command_invocation_has_arg(invocation, "currency"))
		g_strlcpy(account->currency, ticker_command_invocation_get_string(invocation, "currency"), 4);
	if (ticker_command_invocation_has_arg(invocation, "opened"))
		account->opened = ticker_command_invocation_get_day(invocation, "opened");
	if (ticker_command_invocation_has_arg(invocation, "closed"))
		account->closed = ticker_command_invocation_get_day(invocation, "closed");
	if (ticker_command_invocation_has_arg(invocation, "notes")) {
		g_free(account->notes);
		account->notes = g_strdup(ticker_command_invocation_get_string(invocation, "notes"));
	}
}

static void
account_add_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	GError *error = NULL;

	(void)user_data;
	account = ticker_account_new(ticker_command_invocation_get_string(invocation, "name"));
	apply_account_args(invocation, account);
	if (!ticker_ledger_add_account(ledger_of(invocation), account, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, record_result(ticker_rows_account(account)));
}

static void
account_edit_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	if (ticker_command_invocation_has_arg(invocation, "name")) {
		g_free(account->name);
		account->name = g_strdup(ticker_command_invocation_get_string(invocation, "name"));
	}
	apply_account_args(invocation, account);
	if (!ticker_ledger_update_account(ledger_of(invocation), account, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, record_result(ticker_rows_account(account)));
}

static void
account_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	if (!ticker_ledger_delete_account(ledger_of(invocation), account->id, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("deleted the account '%s' and its transactions", account->name);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* ---------------------------------------------------------------------------
 * Transactions
 * ------------------------------------------------------------------------- */

static void
transaction_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(GPtrArray) transactions = NULL;
	g_autoptr(GHashTable) names = NULL;
	g_autoptr(LqlTable) table = NULL;
	const gchar *kind_text;
	GError *error = NULL;
	gint kind;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	kind = -1;
	kind_text = ticker_command_invocation_get_string(invocation, "kind");
	if (kind_text != NULL && *kind_text != '\0' && !ticker_enum_from_nick(TICKER_TYPE_TRANSACTION_KIND, kind_text, &kind)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a kind of transaction (buy, sell, dividend, reinvest, interest, ...)", kind_text);
		return;
	}
	transactions = ticker_ledger_list_transactions(ledger_of(invocation), account != NULL ? account->id : 0,
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_command_invocation_get_day(invocation, "from"), ticker_command_invocation_get_day(invocation, "to"), &error);
	if (transactions == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	names = ticker_rows_account_names(ledger_of(invocation));
	table = lql_table_new();
	ticker_rows_transaction_columns(table);
	for (i = 0; i < transactions->len; i++) {
		TickerTransaction *t = g_ptr_array_index(transactions, i);

		if (kind >= 0 && t->kind != (TickerTransactionKind)kind)
			continue;
		lql_table_take_row(table, ticker_rows_transaction(t, g_hash_table_lookup(names, &t->account_id)));
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
transaction_add_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(TickerTransaction) t = NULL;
	g_autoptr(GHashTable) names = NULL;
	const gchar *kind_text;
	GError *error = NULL;
	gint kind;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	kind_text = ticker_command_invocation_get_string(invocation, "kind");
	if (!ticker_enum_from_nick(TICKER_TYPE_TRANSACTION_KIND, kind_text, &kind)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a kind of transaction (buy, sell, dividend, reinvest, interest, ...)", kind_text);
		return;
	}
	t = ticker_transaction_new((TickerTransactionKind)kind, ticker_command_invocation_get_day(invocation, "date"));
	t->account_id = account->id;
	ticker_transaction_set_symbol(t, ticker_command_invocation_get_string(invocation, "symbol"));
	ticker_command_invocation_get_decimal(invocation, "quantity", &t->quantity);
	ticker_command_invocation_get_decimal(invocation, "price", &t->price);
	ticker_command_invocation_get_decimal(invocation, "fees", &t->fees);
	ticker_transaction_set_description(t, ticker_command_invocation_get_string(invocation, "description"));
	/* the cash effect: given, or worked out for a trade */
	if (!ticker_command_invocation_get_decimal(invocation, "amount", &t->amount) &&
	    (t->kind == TICKER_TRANSACTION_KIND_BUY || t->kind == TICKER_TRANSACTION_KIND_SELL)) {
		TickerDecimal gross;

		/* an option's price is per share: 100 of them to a contract */
		ticker_symbol_value(t->symbol, &t->quantity, &t->price, &gross, NULL);
		if (t->kind == TICKER_TRANSACTION_KIND_BUY) {
			ticker_decimal_add(&gross, &t->fees, &t->amount, NULL);
			ticker_decimal_neg(&t->amount, &t->amount, NULL);
		} else {
			ticker_decimal_sub(&gross, &t->fees, &t->amount, NULL);
		}
	}
	/* shares leave on a sale or transfer out, whatever sign was typed */
	if (t->kind == TICKER_TRANSACTION_KIND_SELL || t->kind == TICKER_TRANSACTION_KIND_TRANSFER_OUT) {
		ticker_decimal_abs(&t->quantity, &t->quantity, NULL);
		ticker_decimal_neg(&t->quantity, &t->quantity, NULL);
	}
	if (!ticker_ledger_add_transaction(ledger_of(invocation), t, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, record_result(ticker_rows_transaction(t, account->name)));
}

static void
transaction_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	GError *error = NULL;

	(void)user_data;
	if (!ticker_ledger_delete_transaction(ledger_of(invocation), ticker_command_invocation_get_int(invocation, "id"),
			&error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty("deleted"));
}

/* ---------------------------------------------------------------------------
 * Imports
 * ------------------------------------------------------------------------- */

static void
import_formats_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) importers = NULL;
	g_autoptr(LqlTable) table = NULL;
	guint i;

	(void)user_data;
	importers = ticker_context_list_importers(ticker_command_invocation_get_context(invocation));
	table = lql_table_new();
	lql_table_add_column(table, "format", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < importers->len; i++) {
		TickerImporter *importer = g_ptr_array_index(importers, i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "format", lql_value_new_string(ticker_importer_get_name(importer)));
		lql_record_take(row, "label", lql_value_new_string(ticker_importer_get_label(importer)));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
import_file_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;
	g_autoptr(TickerAccount) into = NULL;
	g_autoptr(TickerImporter) named = NULL;
	g_autoptr(GPtrArray) importers = NULL;
	g_autoptr(GBytes) data = NULL;
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(TickerImportReport) report = NULL;
	g_autoptr(GString) created = NULL;
	TickerCommandResult *answer;
	TickerImporter *importer;
	LqlRecord *record;
	const gchar *path;
	const gchar *format;
	gchar *contents;
	gsize length;
	GError *error = NULL;
	guint i;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	if (!account_arg(invocation, "account", &into))
		return;
	path = ticker_command_invocation_get_string(invocation, "file");
	if (!g_file_get_contents(path, &contents, &length, &error)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_IO, "cannot read %s: %s", path,
			error->message);
		g_error_free(error);
		return;
	}
	data = g_bytes_new_take(contents, length);

	/* the importer: named, or the one most sure it reads the file */
	format = ticker_command_invocation_get_string(invocation, "format");
	if (format != NULL && *format != '\0' && g_strcmp0(format, "auto") != 0) {
		named = ticker_context_find_importer(context, format);
		if (named == NULL) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"there is no import format '%s' (see 'libreticker import formats')", format);
			return;
		}
		importer = named;
	} else {
		importers = ticker_context_list_importers(context);
		importer = ticker_importer_choose(importers, data, &error);
		if (importer == NULL) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	}
	batch = ticker_importer_parse(importer, data, &error);
	if (batch == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	report = ticker_ledger_import(ticker_context_get_ledger(context), batch, into, path,
		ticker_command_invocation_get_boolean(invocation, "dry_run"), &error);
	if (report == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}

	created = g_string_new(NULL);
	for (i = 0; i < report->accounts_created->len; i++)
		g_string_append_printf(created, "%s%s", i > 0 ? ", " : "", (const gchar *)g_ptr_array_index(report->accounts_created, i));
	record = lql_record_new();
	lql_record_take(record, "format", lql_value_new_string(report->format));
	lql_record_take(record, "dry_run", lql_value_new_boolean(report->dry_run));
	lql_record_take(record, "rows", lql_value_new_int(report->rows));
	lql_record_take(record, "added", lql_value_new_int(report->added));
	lql_record_take(record, "duplicates", lql_value_new_int(report->duplicates));
	lql_record_take(record, "skipped", lql_value_new_int(report->skipped));
	lql_record_take(record, "holdings", lql_value_new_int(report->positions));
	lql_record_take(record, "warnings", lql_value_new_int(report->warnings->len));
	lql_record_take(record, "accounts_created", created->len > 0 ? lql_value_new_string(created->str) :
		lql_value_new_null());
	answer = record_result(record);
	for (i = 0; i < report->warnings->len; i++)
		ticker_command_result_add_warning(answer, g_ptr_array_index(report->warnings, i));
	ticker_command_invocation_return_result(invocation, answer);
}

/* ---------------------------------------------------------------------------
 * Holdings
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerCommandInvocation *invocation;
	TickerLedgerState       *state;
	GHashTable              *names;
} Holdings;

static void
holdings_free(
	Holdings *holdings
){
	g_object_unref(holdings->invocation);
	ticker_ledger_state_unref(holdings->state);
	g_hash_table_unref(holdings->names);
	g_free(holdings);
}

/* the holdings table, valued at @quotes (NULL: unvalued) */
static void
holdings_answer(
	Holdings  *holdings,
	GPtrArray *quotes,
	GStrv      failures
){
	g_autoptr(LqlTable) table = NULL;
	TickerCommandResult *answer;
	gboolean closed;
	guint i;
	guint j;

	closed = ticker_command_invocation_get_boolean(holdings->invocation, "closed");
	table = lql_table_new();
	ticker_rows_holding_columns(table);
	for (i = 0; i < holdings->state->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(holdings->state->positions, i);
		TickerQuote *quote = NULL;

		/* positions sold out (income and gains only) are history */
		if (ticker_decimal_is_zero(&position->quantity) && !closed)
			continue;
		for (j = 0; quotes != NULL && j < quotes->len && quote == NULL; j++)
			if (g_strcmp0(((TickerQuote *)g_ptr_array_index(quotes, j))->symbol, position->symbol) == 0)
				quote = g_ptr_array_index(quotes, j);
		lql_table_take_row(table, ticker_rows_holding(position,
			g_hash_table_lookup(holdings->names, &position->account_id), quote));
	}
	ticker_rows_holdings_weigh(table);
	answer = ticker_command_result_new_table(table);
	for (i = 0; i < holdings->state->issues->len; i++)
		ticker_command_result_add_warning(answer, g_ptr_array_index(holdings->state->issues, i));
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(holdings->invocation, answer);
}

static void
holdings_quoted(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Holdings *holdings = user_data;
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) failures = NULL;
	GError *error = NULL;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (quotes == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		ticker_command_invocation_return_error(holdings->invocation, error);
		holdings_free(holdings);
		return;
	}
	/* without prices the holdings are still worth showing */
	if (quotes == NULL) {
		g_auto(GStrv) one = g_new0(gchar *, 2);

		one[0] = g_strdup_printf("no prices: %s", error->message);
		g_error_free(error);
		holdings_answer(holdings, NULL, one);
	} else {
		holdings_answer(holdings, quotes, failures);
	}
	holdings_free(holdings);
}

static void
holdings_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(GStrvBuilder) builder = NULL;
	g_auto(GStrv) symbols = NULL;
	Holdings *holdings;
	TickerLedgerState *state;
	GError *error = NULL;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	state = ticker_ledger_compute(ledger_of(invocation), account != NULL ? account->id : 0,
		ticker_command_invocation_get_day(invocation, "as_of"), &error);
	if (state == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	holdings = g_new0(Holdings, 1);
	holdings->invocation = g_object_ref(invocation);
	holdings->state = state;
	holdings->names = ticker_rows_account_names(ledger_of(invocation));
	builder = g_strv_builder_new();
	for (i = 0; i < state->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(state->positions, i);

		if (!ticker_decimal_is_zero(&position->quantity))
			g_strv_builder_add(builder, position->symbol);
	}
	symbols = g_strv_builder_end(builder);
	if (!ticker_command_invocation_get_boolean(invocation, "value") || symbols[0] == NULL) {
		holdings_answer(holdings, NULL, NULL);
		holdings_free(holdings);
		return;
	}
	ticker_market_service_quotes_async(ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		(const gchar * const *)symbols, ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation), holdings_quoted, holdings);
}

static void
lots_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(TickerLedgerState) state = NULL;
	g_autoptr(GHashTable) names = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_autofree gchar *symbol = NULL;
	GError *error = NULL;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	state = ticker_ledger_compute(ledger_of(invocation), account != NULL ? account->id : 0,
		ticker_command_invocation_get_day(invocation, "as_of"), &error);
	if (state == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	symbol = ticker_command_invocation_get_string(invocation, "symbol") != NULL ?
		ticker_symbol_normalize(ticker_command_invocation_get_string(invocation, "symbol")) : NULL;
	names = ticker_rows_account_names(ledger_of(invocation));
	table = lql_table_new();
	lql_table_add_column(table, "account", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "acquired", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "quantity", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "cost_per_share", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "term", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < state->lots->len; i++) {
		TickerLot *lot = g_ptr_array_index(state->lots, i);
		LqlRecord *row;
		TickerDecimal each;

		if (symbol != NULL && g_strcmp0(lot->symbol, symbol) != 0)
			continue;
		row = lql_record_new();
		lql_record_take(row, "account", ticker_rows_string(g_hash_table_lookup(names, &lot->account_id)));
		lql_record_take(row, "symbol", lql_value_new_string(lot->symbol));
		lql_record_take(row, "acquired", ticker_rows_day(lot->acquired));
		lql_record_take(row, "quantity", ticker_rows_decimal(&lot->quantity));
		lql_record_take(row, "cost", lot->basis_known ? ticker_rows_decimal(&lot->cost) : lql_value_new_null());
		lql_record_take(row, "cost_per_share", lot->basis_known && ticker_decimal_sign(&lot->quantity) > 0 &&
			ticker_decimal_div_round(&lot->cost, &lot->quantity, TICKER_ROUND_HALF_EVEN, &each, NULL) ?
			ticker_rows_decimal(&each) : lql_value_new_null());
		/* held more than a year: long term for US taxes */
		lql_record_take(row, "term", lql_value_new_string(
			ticker_day_add_years(lot->acquired, 1) < ticker_day_today() ? "long" : "short"));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* ---------------------------------------------------------------------------
 * Income and gains
 * ------------------------------------------------------------------------- */

static void
income_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(GPtrArray) income = NULL;
	g_autoptr(GHashTable) names = NULL;
	g_autoptr(GHashTable) groups = NULL;
	g_autoptr(GPtrArray) order = NULL;
	g_autoptr(LqlTable) table = NULL;
	const gchar *by;
	GError *error = NULL;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	income = ticker_ledger_list_income(ledger_of(invocation), account != NULL ? account->id : 0,
		ticker_command_invocation_get_day(invocation, "from"), ticker_command_invocation_get_day(invocation, "to"), &error);
	if (income == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	names = ticker_rows_account_names(ledger_of(invocation));
	by = ticker_command_invocation_get_string(invocation, "by");
	table = lql_table_new();
	if (g_strcmp0(by, "none") == 0) {
		ticker_rows_transaction_columns(table);
		for (i = 0; i < income->len; i++) {
			TickerTransaction *t = g_ptr_array_index(income, i);

			lql_table_take_row(table, ticker_rows_transaction(t, g_hash_table_lookup(names, &t->account_id)));
		}
		ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
		return;
	}
	if (g_strcmp0(by, "month") != 0 && g_strcmp0(by, "year") != 0 && g_strcmp0(by, "symbol") != 0 &&
	    g_strcmp0(by, "account") != 0 && g_strcmp0(by, "kind") != 0) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--by takes month, year, symbol, account, kind or none, not '%s'", by);
		return;
	}
	/* sums per group, in the order groups first appear (by date) */
	groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	order = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; i < income->len; i++) {
		TickerTransaction *t = g_ptr_array_index(income, i);
		g_autofree gchar *key = NULL;
		TickerDecimal *sum;
		gint year;
		gint month;

		ticker_day_get_ymd(t->day, &year, &month, NULL);
		if (g_strcmp0(by, "month") == 0)
			key = g_strdup_printf("%04d-%02d", year, month);
		else if (g_strcmp0(by, "year") == 0)
			key = g_strdup_printf("%04d", year);
		else if (g_strcmp0(by, "symbol") == 0)
			key = g_strdup(t->symbol != NULL ? t->symbol : "(cash)");
		else if (g_strcmp0(by, "account") == 0)
			key = g_strdup(g_hash_table_lookup(names, &t->account_id));
		else
			key = g_strdup(ticker_enum_to_nick(TICKER_TYPE_TRANSACTION_KIND, t->kind));
		sum = g_hash_table_lookup(groups, key);
		if (sum == NULL) {
			sum = g_new0(TickerDecimal, 1);
			g_hash_table_insert(groups, g_strdup(key), sum);
			g_ptr_array_add(order, g_strdup(key));
		}
		ticker_decimal_add(sum, &t->amount, sum, NULL);
	}
	if (g_strcmp0(by, "symbol") == 0 || g_strcmp0(by, "account") == 0 || g_strcmp0(by, "kind") == 0)
		g_ptr_array_sort_values(order, (GCompareFunc)g_strcmp0);
	lql_table_add_column(table, by, g_strcmp0(by, "month") == 0 ? LQL_VALUE_TYPE_TIMESTAMP : LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "income", LQL_VALUE_TYPE_DOUBLE);
	for (i = 0; i < order->len; i++) {
		gchar *key = g_ptr_array_index(order, i);
		LqlRecord *row = lql_record_new();

		if (g_strcmp0(by, "month") == 0) {
			g_autofree gchar *first = g_strconcat(key, "-01", NULL);

			lql_record_take(row, by, ticker_rows_day(ticker_day_parse(first, NULL)));
		} else {
			lql_record_take(row, by, lql_value_new_string(key));
		}
		lql_record_take(row, "income", ticker_rows_decimal(g_hash_table_lookup(groups, key)));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
gains_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(TickerLedgerState) before = NULL;
	g_autoptr(TickerLedgerState) after = NULL;
	g_autoptr(GHashTable) names = NULL;
	g_autoptr(LqlTable) table = NULL;
	TickerDay from;
	TickerDay to;
	GError *error = NULL;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	from = ticker_command_invocation_get_day(invocation, "from");
	to = ticker_command_invocation_get_day(invocation, "to");
	/* realized in the window: at its end, less what had been by its start */
	after = ticker_ledger_compute(ledger_of(invocation), account != NULL ? account->id : 0, to, &error);
	if (after == NULL || (from != TICKER_DAY_NONE && (before = ticker_ledger_compute(ledger_of(invocation),
			account != NULL ? account->id : 0, from - 1, &error)) == NULL)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	names = ticker_rows_account_names(ledger_of(invocation));
	table = lql_table_new();
	lql_table_add_column(table, "account", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "realized", LQL_VALUE_TYPE_DOUBLE);
	for (i = 0; i < after->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(after->positions, i);
		TickerDecimal realized = position->realized;
		LqlRecord *row;
		guint j;

		for (j = 0; before != NULL && j < before->positions->len; j++) {
			TickerPosition *earlier = g_ptr_array_index(before->positions, j);

			if (earlier->account_id == position->account_id && g_strcmp0(earlier->symbol, position->symbol) == 0)
				ticker_decimal_sub(&realized, &earlier->realized, &realized, NULL);
		}
		if (ticker_decimal_is_zero(&realized))
			continue;
		row = lql_record_new();
		lql_record_take(row, "account", ticker_rows_string(g_hash_table_lookup(names, &position->account_id)));
		lql_record_take(row, "symbol", lql_value_new_string(position->symbol));
		lql_record_take(row, "realized", ticker_rows_decimal(&realized));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* ---------------------------------------------------------------------------
 * Reconciliation
 * ------------------------------------------------------------------------- */

static void
reconcile_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(GPtrArray) items = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_autofree gchar *day_text = NULL;
	TickerCommandResult *answer;
	TickerDay day;
	GError *error = NULL;
	guint disagreements;
	guint i;

	(void)user_data;
	if (!account_arg(invocation, "account", &account))
		return;
	items = ticker_ledger_reconcile(ledger_of(invocation), account->id, &day, &error);
	if (items == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "broker", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "ledger", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "difference", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "broker_cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "ledger_cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "status", LQL_VALUE_TYPE_STRING);
	disagreements = 0;
	for (i = 0; i < items->len; i++) {
		TickerReconcileItem *item = g_ptr_array_index(items, i);
		TickerDecimal difference;
		LqlRecord *row = lql_record_new();

		ticker_decimal_sub(&item->reported, &item->computed, &difference, NULL);
		lql_record_take(row, "symbol", lql_value_new_string(item->symbol));
		lql_record_take(row, "broker", ticker_rows_decimal(&item->reported));
		lql_record_take(row, "ledger", ticker_rows_decimal(&item->computed));
		lql_record_take(row, "difference", ticker_rows_decimal(&difference));
		lql_record_take(row, "broker_cost", ticker_rows_decimal(&item->reported_cost));
		lql_record_take(row, "ledger_cost", ticker_rows_decimal(&item->computed_cost));
		lql_record_take(row, "status", lql_value_new_string(item->agrees ? "agrees" : "differs"));
		if (!item->agrees)
			disagreements++;
		lql_table_take_row(table, row);
	}
	answer = ticker_command_result_new_table(table);
	day_text = ticker_day_to_iso(day);
	if (disagreements > 0) {
		g_autofree gchar *note = g_strdup_printf("%u of %u holdings differ from the broker's report of %s: import the "
			"activity that explains them, or add an adjustment", disagreements, items->len, day_text);

		ticker_command_result_add_warning(answer, note);
	}
	ticker_command_invocation_return_result(invocation, answer);
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

static void
add_account_fields(
	TickerCommand *command
){
	ticker_command_add_string(command, "broker", "Who keeps it (fidelity, schwab, ...)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "number", "The broker's account number (shown only by its last four)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_enum(command, "type", "Its tax treatment", TICKER_PARAM_FLAG_NONE, TICKER_TYPE_ACCOUNT_TYPE,
		TICKER_ACCOUNT_TYPE_TAXABLE);
	ticker_command_add_enum(command, "cost_method", "How sales are matched to lots", TICKER_PARAM_FLAG_NONE,
		TICKER_TYPE_COST_METHOD, TICKER_COST_METHOD_FIFO);
	ticker_command_add_string(command, "currency", "Its currency", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE,
		"USD");
	ticker_command_add_string(command, "opened", "When it was opened", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_string(command, "closed", "When it was closed", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_string(command, "notes", "Free text", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
}

void
ticker_commands_register_ledger(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags reads;
	TickerCommandFlags writes;

	reads = TICKER_COMMAND_FLAG_READ_ONLY;
	writes = TICKER_COMMAND_FLAG_MUTATES;

	command = ticker_command_new("account.list", "List the accounts", reads, account_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every account with its broker, number (its last four characters), tax treatment, cost method and dates.");
	ticker_command_add_example(command, "libreticker account list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("account.add", "Add an account", writes, account_add_run, NULL, NULL);
	ticker_command_set_description(command,
		"Adds an account to enter transactions into by hand. Imports create the accounts their file names.");
	ticker_command_add_string(command, "name", "A unique name", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	add_account_fields(command);
	ticker_command_add_example(command, "libreticker account add \"Roth IRA\" --broker fidelity --type roth-ira");
	ticker_command_add_example(command, "libreticker account add \"Vanguard 401k\" --type 401k --cost-method average");
	ticker_commands_add(registry, command);

	command = ticker_command_new("account.edit", "Change an account", writes, account_edit_run, NULL, NULL);
	ticker_command_set_description(command, "Renames an account or changes its details; what is not given stays.");
	add_account_param(command, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL,
		"The account: its name, number, last four digits or id");
	ticker_command_add_string(command, "name", "A new name", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	add_account_fields(command);
	ticker_command_add_example(command, "libreticker account edit Individual --name \"Fidelity taxable\"");
	ticker_command_add_example(command, "libreticker account edit 5678 --type roth-ira");
	ticker_commands_add(registry, command);

	command = ticker_command_new("account.delete", "Delete an account and its transactions",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, account_delete_run, NULL, NULL);
	ticker_command_set_description(command,
		"Deletes an account with every transaction and reported holding in it. Cannot be undone.");
	add_account_param(command, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, "The account");
	ticker_command_add_example(command, "libreticker --yes account delete \"Old brokerage\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("transaction.list", "List transactions", reads, transaction_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Transactions by date: kind, symbol, shares in (+) or out (-), price, the cash effect (+ in, - out), fees.");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Only this account");
	ticker_command_add_string(command, "symbol", "Only this security", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "kind", "Only this kind (buy, sell, dividend, ...)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "from", "First date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "to", "Last date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker transaction list --account Individual --from -3m");
	ticker_command_add_example(command, "libreticker transaction list --symbol O --kind dividend");
	ticker_commands_add(registry, command);

	command = ticker_command_new("transaction.add", "Add a transaction by hand", writes, transaction_add_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Adds one transaction. A buy or sell without --amount costs (or brings) quantity times price, fees "
		"included. Shares of a sale leave whatever sign is typed.");
	add_account_param(command, TICKER_PARAM_FLAG_REQUIRED, "The account");
	ticker_command_add_string(command, "kind", "buy, sell, dividend, reinvest, interest, capital-gain, "
		"return-of-capital, fee, tax, deposit, withdrawal, split, transfer-in, transfer-out, adjustment",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED, NULL);
	ticker_command_add_string(command, "date", "When", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, "today");
	ticker_command_add_string(command, "symbol", "The security", TICKER_PARAM_KIND_SYMBOL, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_string(command, "quantity", "Shares", TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "price", "Price per share", TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_string(command, "amount", "The cash effect: + in, - out", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "fees", "Fees and commissions", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "description", "A note", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command,
		"libreticker transaction add --account Roth --kind buy --symbol SCHD --quantity 10 --price 27.40");
	ticker_command_add_example(command,
		"libreticker transaction add --account Roth --kind dividend --symbol SCHD --amount 6.12 --date 2026-09-29");
	ticker_commands_add(registry, command);

	command = ticker_command_new("transaction.delete", "Delete a transaction",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, transaction_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes one transaction by its id (see transaction list).");
	ticker_command_add_int(command, "id", "The transaction's id", TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL,
		1, G_MAXINT64, 1);
	ticker_command_add_example(command, "libreticker --yes transaction delete 42");
	ticker_commands_add(registry, command);

	command = ticker_command_new("import.formats", "List the import formats", reads, import_formats_run, NULL, NULL);
	ticker_command_set_description(command,
		"The broker exports libreticker reads: Fidelity's Accounts History and Portfolio Positions, and every "
		"format described in YAML (data/importers, ~/.config/libreticker/importers).");
	ticker_command_add_example(command, "libreticker import formats");
	ticker_commands_add(registry, command);

	command = ticker_command_new("import.file", "Import a broker's CSV export", writes, import_file_run, NULL, NULL);
	ticker_command_set_description(command,
		"Reads a broker's export into the ledger. The format is recognised (or given with --format); the "
		"accounts the file names are created when missing (or --account puts everything into one). Importing "
		"the same file again adds nothing: every row has a fingerprint. Rows still processing, option "
		"contracts and unreadable rows are left out with a warning; an activity libreticker does not know is "
		"kept as \"other\" with a warning. --dry-run shows what would happen and writes nothing.");
	ticker_command_add_string(command, "file", "The CSV file", TICKER_PARAM_KIND_PATH,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "format", "The format (see import formats); auto recognises it",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, "auto");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Put everything into this account");
	ticker_command_add_boolean(command, "dry_run", "Show what would be imported; write nothing", FALSE);
	ticker_command_add_example(command, "libreticker import file ~/Downloads/Accounts_History.csv --dry-run");
	ticker_command_add_example(command, "libreticker import file Portfolio_Positions.csv");
	ticker_command_add_example(command, "libreticker import file schwab.csv --format schwab --account \"Schwab IRA\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("holdings.list", "What is held, its cost and its value",
		reads | TICKER_COMMAND_FLAG_NETWORK, holdings_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every holding worked out from the transactions: shares, cost basis and average cost, and at the latest "
		"price its value, gain (also in percent), today's change and weight; with the income it paid and the "
		"gains realized. One row per account and security.");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Only this account");
	ticker_command_add_string(command, "as_of", "Holdings at the end of this day", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_boolean(command, "value", "Value the holdings at the latest prices", TRUE);
	ticker_command_add_boolean(command, "closed", "Include positions sold out", FALSE);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker holdings list");
	ticker_command_add_example(command, "libreticker holdings list --account Roth --as-of 2025-12-31 --no-value");
	ticker_commands_add(registry, command);

	command = ticker_command_new("lots.list", "Tax lots still held", reads, lots_run, NULL, NULL);
	ticker_command_set_description(command,
		"The lots behind each holding: when acquired, shares, cost and cost per share, and whether they are "
		"held long term (over a year).");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Only this account");
	ticker_command_add_string(command, "symbol", "Only this security", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "as_of", "Lots at the end of this day", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker lots list --symbol SCHD");
	ticker_commands_add(registry, command);

	command = ticker_command_new("income.received", "Dividends and interest received", reads, income_run, NULL, NULL);
	ticker_command_set_description(command,
		"The income paid into the accounts -- dividends (reinvested ones too), interest and capital gain "
		"distributions -- summed by month, year, symbol, account or kind, or listed (--by none).");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Only this account");
	ticker_command_add_string(command, "from", "First date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, "-1y");
	ticker_command_add_string(command, "to", "Last date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "by", "month, year, symbol, account, kind or none", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, "month");
	ticker_command_add_example(command, "libreticker income received");
	ticker_command_add_example(command, "libreticker income received --by symbol --from 2026-01-01");
	ticker_commands_add(registry, command);

	command = ticker_command_new("gains.realized", "Gains realized by sales", reads, gains_run, NULL, NULL);
	ticker_command_set_description(command,
		"Proceeds less cost of the shares sold in a window, by account and security (each account with its "
		"own cost method), and returns of capital beyond the cost.");
	add_account_param(command, TICKER_PARAM_FLAG_NONE, "Only this account");
	ticker_command_add_string(command, "from", "First date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "to", "Last date", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker gains realized --from 2026-01-01 --to 2026-12-31");
	ticker_commands_add(registry, command);

	command = ticker_command_new("account.reconcile", "Compare holdings with the broker's report", reads,
		reconcile_run, NULL, NULL);
	ticker_command_set_description(command,
		"Compares the holdings in the account's last imported positions export with what the ledger holds on "
		"that day: shares (agreeing to a thousandth) and cost bases.");
	add_account_param(command, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, "The account");
	ticker_command_add_example(command, "libreticker account reconcile Individual");
	ticker_commands_add(registry, command);
}
