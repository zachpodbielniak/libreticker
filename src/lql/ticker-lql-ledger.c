/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql-ledger.c - the ledger as LQL sources.
 *
 *   accounts                          every account
 *   transactions ["ACCOUNT"], from:, to:, kind:
 *   holdings ["ACCOUNT"], as_of:, value:     what is held (valued at the
 *                                     latest prices unless value: false)
 *   income ["ACCOUNT"], from:, to:    dividends, interest and capital gain
 *                                     distributions received
 *
 * The account is a name, number, last four digits or id; without one,
 * every account. The rows are those of the matching commands
 * (ticker-ledger-rows.c), so a query and `libreticker holdings list` see
 * the same columns.
 */

#include <string.h>

#include "ticker.h"
#include "ticker-lql-private.h"
#include "../ledger/ticker-ledger-rows-private.h"
#include "../config/ticker-yaml-private.h"

typedef enum
{
	LEDGER_ACCOUNTS = 0,
	LEDGER_TRANSACTIONS,
	LEDGER_HOLDINGS,
	LEDGER_INCOME
} LedgerKind;

static const struct {
	LedgerKind   kind;
	const gchar *name;
	const gchar *about;
} ledger_names[] = {
	{ LEDGER_ACCOUNTS, "accounts", "your accounts" },
	{ LEDGER_TRANSACTIONS, "transactions", "the transactions of an account (or of all)" },
	{ LEDGER_HOLDINGS, "holdings", "what an account (or every account) holds, its cost and value" },
	{ LEDGER_INCOME, "income", "dividends, interest and distributions received" }
};

#define TICKER_TYPE_LEDGER_SOURCE (ticker_ledger_source_get_type())
G_DECLARE_FINAL_TYPE(TickerLedgerSource, ticker_ledger_source, TICKER, LEDGER_SOURCE, GObject)

struct _TickerLedgerSource
{
	GObject parent_instance;

	LedgerKind     kind;
	TickerContext *context;   /* not owned: the context owns the environment */
};

static void ticker_ledger_source_iface_init(LqlSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerLedgerSource, ticker_ledger_source, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(LQL_TYPE_SOURCE, ticker_ledger_source_iface_init))

static void
ticker_ledger_source_class_init(
	TickerLedgerSourceClass *klass
){
	(void)klass;
}

static void
ticker_ledger_source_init(
	TickerLedgerSource *self
){
	(void)self;
}

static const gchar *
source_get_name(
	LqlSource *source
){
	return ledger_names[TICKER_LEDGER_SOURCE(source)->kind].name;
}

static void
add_columns(
	LedgerKind  kind,
	LqlTable   *table
){
	switch (kind) {
	case LEDGER_ACCOUNTS:
		ticker_rows_account_columns(table);
		break;
	case LEDGER_TRANSACTIONS:
	case LEDGER_INCOME:
		ticker_rows_transaction_columns(table);
		break;
	case LEDGER_HOLDINGS:
		ticker_rows_holding_columns(table);
		break;
	}
}

static GPtrArray *
source_get_columns(
	LqlSource *source
){
	g_autoptr(LqlTable) table = lql_table_new();
	GPtrArray *columns;
	guint i;

	add_columns(TICKER_LEDGER_SOURCE(source)->kind, table);
	columns = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	for (i = 0; i < lql_table_get_n_columns(table); i++)
		g_ptr_array_add(columns, lql_column_ref(lql_table_get_column(table, i)));
	return columns;
}

static GPtrArray *
source_get_parameters(
	LqlSource *source
){
	LedgerKind kind = TICKER_LEDGER_SOURCE(source)->kind;
	GPtrArray *params;

	params = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	if (kind != LEDGER_ACCOUNTS)
		g_ptr_array_add(params, lql_column_new("account", LQL_VALUE_TYPE_STRING,
			"The account (name, number, last four digits or id); all when not given"));
	if (kind == LEDGER_TRANSACTIONS || kind == LEDGER_INCOME) {
		g_ptr_array_add(params, lql_column_new("from", LQL_VALUE_TYPE_STRING, "First date (YYYY-MM-DD or \"-1y\")"));
		g_ptr_array_add(params, lql_column_new("to", LQL_VALUE_TYPE_STRING, "Last date"));
	}
	if (kind == LEDGER_TRANSACTIONS)
		g_ptr_array_add(params, lql_column_new("kind", LQL_VALUE_TYPE_STRING, "Only this kind (buy, dividend, ...)"));
	if (kind == LEDGER_HOLDINGS) {
		g_ptr_array_add(params, lql_column_new("as_of", LQL_VALUE_TYPE_STRING, "Holdings at the end of this day"));
		g_ptr_array_add(params, lql_column_new("value", LQL_VALUE_TYPE_BOOLEAN,
			"Value at the latest prices (default true)"));
	}
	return params;
}

/* a date parameter: text (ISO or relative) or a timestamp; NONE if absent */
static gboolean
day_param(
	LqlFetchRequest  *request,
	const gchar      *name,
	TickerDay        *out,
	GError          **error
){
	LqlValue *value = lql_fetch_request_get_param(request, name);

	*out = TICKER_DAY_NONE;
	if (value == NULL || lql_value_is_null(value))
		return TRUE;
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_TIMESTAMP) {
		*out = ticker_day_from_unix_usec(lql_value_get_timestamp(value));
		return TRUE;
	}
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING) {
		*out = ticker_day_parse_relative(lql_value_get_string(value), ticker_day_today(), NULL);
		if (*out != TICKER_DAY_NONE)
			return TRUE;
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s: must be a date, e.g. \"2026-01-01\" or \"-1y\"",
		name);
	return FALSE;
}

typedef struct
{
	LqlTable          *table;
	TickerLedgerState *state;
	GHashTable        *names;
} Job;

static void
job_free(
	gpointer data
){
	Job *job = data;

	g_clear_pointer(&job->table, lql_table_unref);
	g_clear_pointer(&job->state, ticker_ledger_state_unref);
	g_clear_pointer(&job->names, g_hash_table_unref);
	g_free(job);
}

static void
holdings_rows(
	Job       *job,
	GPtrArray *quotes
){
	guint i;
	guint j;

	for (i = 0; i < job->state->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(job->state->positions, i);
		TickerQuote *quote = NULL;

		if (ticker_decimal_is_zero(&position->quantity))
			continue;
		for (j = 0; quotes != NULL && j < quotes->len && quote == NULL; j++)
			if (g_strcmp0(((TickerQuote *)g_ptr_array_index(quotes, j))->symbol, position->symbol) == 0)
				quote = g_ptr_array_index(quotes, j);
		lql_table_take_row(job->table, ticker_rows_holding(position, g_hash_table_lookup(job->names,
			&position->account_id), quote));
	}
	ticker_rows_holdings_weigh(job->table);
}

static void
quotes_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GPtrArray) quotes = NULL;
	Job *job = g_task_get_task_data(task);
	GError *error = NULL;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (quotes == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		return;
	}
	g_clear_error(&error);
	holdings_rows(job, quotes);
	g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
}

static void
source_fetch_async(
	LqlSource           *source,
	LqlFetchRequest     *request,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLedgerSource *self = TICKER_LEDGER_SOURCE(source);
	TickerLedger *ledger = ticker_context_get_ledger(self->context);
	g_autoptr(GTask) task = NULL;
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(GPtrArray) list = NULL;
	LqlValue *named;
	TickerDay from;
	TickerDay to;
	Job *job;
	GError *error = NULL;
	guint i;

	task = g_task_new(source, cancellable, callback, user_data);
	job = g_new0(Job, 1);
	job->table = lql_table_new();
	g_task_set_task_data(task, job, job_free);
	add_columns(self->kind, job->table);

	/* the account: an argument, or the account: parameter */
	named = lql_fetch_request_get_n_args(request) > 0 ? lql_fetch_request_get_arg(request, 0) :
		lql_fetch_request_get_param(request, "account");
	if (self->kind != LEDGER_ACCOUNTS && named != NULL && !lql_value_is_null(named)) {
		g_autofree gchar *text = lql_value_get_value_type(named) == LQL_VALUE_TYPE_STRING ?
			g_strdup(lql_value_get_string(named)) : lql_value_to_string(named);

		/* "" (a dashboard's default) is every account */
		account = *text != '\0' ? ticker_ledger_find_account(ledger, text, &error) : NULL;
		if (account == NULL && error != NULL) {
			g_task_return_error(task, error);
			return;
		}
	}
	if (!day_param(request, "from", &from, &error) || !day_param(request, "to", &to, &error)) {
		g_task_return_error(task, error);
		return;
	}

	switch (self->kind) {
	case LEDGER_ACCOUNTS:
		list = ticker_ledger_list_accounts(ledger, &error);
		for (i = 0; list != NULL && i < list->len; i++)
			lql_table_take_row(job->table, ticker_rows_account(g_ptr_array_index(list, i)));
		break;
	case LEDGER_TRANSACTIONS:
	case LEDGER_INCOME: {
		LqlValue *kind_value = lql_fetch_request_get_param(request, "kind");
		gint kind = -1;

		if (kind_value != NULL && !lql_value_is_null(kind_value) &&
		    !ticker_enum_from_nick(TICKER_TYPE_TRANSACTION_KIND, lql_value_get_string(kind_value), &kind)) {
			g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"kind: '%s' is not a kind of transaction", lql_value_get_string(kind_value));
			return;
		}
		list = self->kind == LEDGER_INCOME ?
			ticker_ledger_list_income(ledger, account != NULL ? account->id : 0, from, to, &error) :
			ticker_ledger_list_transactions(ledger, account != NULL ? account->id : 0, NULL, from, to, &error);
		job->names = ticker_rows_account_names(ledger);
		for (i = 0; list != NULL && i < list->len; i++) {
			TickerTransaction *t = g_ptr_array_index(list, i);

			if (kind < 0 || t->kind == (TickerTransactionKind)kind)
				lql_table_take_row(job->table, ticker_rows_transaction(t, g_hash_table_lookup(job->names,
					&t->account_id)));
		}
		break;
	}
	case LEDGER_HOLDINGS: {
		LqlValue *value = lql_fetch_request_get_param(request, "value");
		g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
		g_auto(GStrv) symbols = NULL;
		TickerDay as_of;

		if (!day_param(request, "as_of", &as_of, &error)) {
			g_task_return_error(task, error);
			return;
		}
		job->state = ticker_ledger_compute(ledger, account != NULL ? account->id : 0, as_of, &error);
		if (job->state == NULL)
			break;
		job->names = ticker_rows_account_names(ledger);
		for (i = 0; i < job->state->positions->len; i++) {
			TickerPosition *position = g_ptr_array_index(job->state->positions, i);

			if (!ticker_decimal_is_zero(&position->quantity))
				g_strv_builder_add(builder, position->symbol);
		}
		symbols = g_strv_builder_end(builder);
		if ((value != NULL && !lql_value_is_null(value) && !lql_value_get_boolean(value)) || symbols[0] == NULL) {
			holdings_rows(job, NULL);
			break;
		}
		ticker_market_service_quotes_async(ticker_context_get_market(self->context), (const gchar * const *)symbols,
			TICKER_FETCH_CACHED, cancellable, quotes_done, g_object_ref(task));
		return;
	}
	}
	if (error != NULL) {
		g_task_return_error(task, error);
		return;
	}
	g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
}

static LqlTable *
source_fetch_finish(
	LqlSource     *source,
	GAsyncResult  *result,
	GError       **error
){
	(void)source;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
ticker_ledger_source_iface_init(
	LqlSourceInterface *iface
){
	iface->get_name = source_get_name;
	iface->get_columns = source_get_columns;
	iface->get_parameters = source_get_parameters;
	iface->fetch_async = source_fetch_async;
	iface->fetch_finish = source_fetch_finish;
}

gboolean
ticker_lql_register_ledger(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
){
	guint i;

	for (i = 0; i < G_N_ELEMENTS(ledger_names); i++) {
		g_autoptr(TickerLedgerSource) source = g_object_new(TICKER_TYPE_LEDGER_SOURCE, NULL);

		source->kind = ledger_names[i].kind;
		source->context = context;
		if (!lql_environment_register_source_command(environment, ledger_names[i].name, LQL_SOURCE(source), error))
			return FALSE;
	}
	return TRUE;
}
