/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql-collections.c - watchlists, portfolios, tags and screens as
 * LQL sources, the has_tag() function, and the parameters every market
 * source takes to choose its symbols.
 *
 *   watchlists ["NAME"], value:       each watchlist's symbols, with the
 *                                     latest price and the way to the target
 *   portfolios                        every portfolio
 *   portfolio_holdings "NAME", as_of: what a portfolio holds, valued, with
 *                                     each holding's sleeve and weight ("":
 *                                     the first portfolio, by name)
 *   portfolio_drift "NAME", band:     each sleeve: target, actual, drift
 *                                     and the trade that closes it
 *   tags ["SYMBOL"], tag:             symbols' tags and where they came from
 *   screens                           every screen and its query
 *
 *   has_tag(symbol, "reit")           whether a symbol has a tag
 *
 * Market sources (quotes, dividend_stats, history, ...) take their symbols
 * from tag: (a tag or a list of tags), watchlist:, portfolio: or held: TRUE
 * (watchlist: "" is every watchlist) as well as from arguments, so a
 * screen reads
 *   dividend_stats tag: "dividend_aristocrat" | filter yield > 0.03
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "ticker-lql-private.h"
#include "../market/ticker-market-rows-private.h"
#include "../ledger/ticker-ledger-rows-private.h"

typedef enum
{
	COLLECTION_WATCHLISTS = 0,
	COLLECTION_PORTFOLIOS,
	COLLECTION_PORTFOLIO_HOLDINGS,
	COLLECTION_PORTFOLIO_DRIFT,
	COLLECTION_TAGS,
	COLLECTION_SCREENS
} CollectionKind;

static const struct {
	CollectionKind  kind;
	const gchar    *name;
	const gchar    *about;
} collection_names[] = {
	{ COLLECTION_WATCHLISTS, "watchlists", "the symbols of your watchlists, with prices and targets" },
	{ COLLECTION_PORTFOLIOS, "portfolios", "your portfolios" },
	{ COLLECTION_PORTFOLIO_HOLDINGS, "portfolio_holdings", "what a portfolio holds, valued, by sleeve" },
	{ COLLECTION_PORTFOLIO_DRIFT, "portfolio_drift", "a portfolio's sleeves against their targets" },
	{ COLLECTION_TAGS, "tags", "the tags of symbols: yours and computed ones" },
	{ COLLECTION_SCREENS, "screens", "the saved screens and their queries" }
};

#define TICKER_TYPE_COLLECTION_SOURCE (ticker_collection_source_get_type())
G_DECLARE_FINAL_TYPE(TickerCollectionSource, ticker_collection_source, TICKER, COLLECTION_SOURCE, GObject)

struct _TickerCollectionSource
{
	GObject parent_instance;

	CollectionKind  kind;
	TickerContext  *context;   /* not owned: the context owns the environment */
};

static void ticker_collection_source_iface_init(LqlSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerCollectionSource, ticker_collection_source, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(LQL_TYPE_SOURCE, ticker_collection_source_iface_init))

static void
ticker_collection_source_class_init(
	TickerCollectionSourceClass *klass
){
	(void)klass;
}

static void
ticker_collection_source_init(
	TickerCollectionSource *self
){
	(void)self;
}

static const gchar *
source_get_name(
	LqlSource *source
){
	return collection_names[TICKER_COLLECTION_SOURCE(source)->kind].name;
}

/* ---------------------------------------------------------------------------
 * Rows
 * ------------------------------------------------------------------------- */

static void
add_columns(
	CollectionKind  kind,
	LqlTable       *table
){
	switch (kind) {
	case COLLECTION_WATCHLISTS:
		lql_table_add_column(table, "watchlist", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "position", LQL_VALUE_TYPE_INT);
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "change_pct", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "target_price", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "to_target_pct", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "note", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "added", LQL_VALUE_TYPE_TIMESTAMP);
		break;
	case COLLECTION_PORTFOLIOS:
		lql_table_add_column(table, "portfolio", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "accounts", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "holdings", LQL_VALUE_TYPE_INT);
		lql_table_add_column(table, "sleeves", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
		break;
	case COLLECTION_PORTFOLIO_HOLDINGS:
		lql_table_add_column(table, "portfolio", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "sleeve", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "quantity", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "cost", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "gain", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "gain_pct", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "weight", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "income", LQL_VALUE_TYPE_DOUBLE);
		break;
	case COLLECTION_PORTFOLIO_DRIFT:
		lql_table_add_column(table, "portfolio", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "sleeve", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "selector", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "target", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "actual", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "drift", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "difference", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "action", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "symbols", LQL_VALUE_TYPE_STRING);
		break;
	case COLLECTION_TAGS:
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "tag", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "source", LQL_VALUE_TYPE_STRING);
		break;
	case COLLECTION_SCREENS:
		lql_table_add_column(table, "screen", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "builtin", LQL_VALUE_TYPE_BOOLEAN);
		lql_table_add_column(table, "query", LQL_VALUE_TYPE_STRING);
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

	add_columns(TICKER_COLLECTION_SOURCE(source)->kind, table);
	columns = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	for (i = 0; i < lql_table_get_n_columns(table); i++)
		g_ptr_array_add(columns, lql_column_ref(lql_table_get_column(table, i)));
	return columns;
}

static GPtrArray *
source_get_parameters(
	LqlSource *source
){
	CollectionKind kind = TICKER_COLLECTION_SOURCE(source)->kind;
	GPtrArray *params = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);

	switch (kind) {
	case COLLECTION_WATCHLISTS:
		g_ptr_array_add(params, lql_column_new("watchlist", LQL_VALUE_TYPE_STRING, "Only this watchlist"));
		g_ptr_array_add(params, lql_column_new("value", LQL_VALUE_TYPE_BOOLEAN,
			"Look up the latest prices (default true)"));
		break;
	case COLLECTION_PORTFOLIO_HOLDINGS:
	case COLLECTION_PORTFOLIO_DRIFT:
		g_ptr_array_add(params, lql_column_new("portfolio", LQL_VALUE_TYPE_STRING, "The portfolio"));
		g_ptr_array_add(params, lql_column_new("as_of", LQL_VALUE_TYPE_STRING, "Positions at the end of this day"));
		if (kind == COLLECTION_PORTFOLIO_DRIFT)
			g_ptr_array_add(params, lql_column_new("band", LQL_VALUE_TYPE_DOUBLE,
				"Drift, in percent points, below which a sleeve is left alone (default 5)"));
		break;
	case COLLECTION_TAGS:
		g_ptr_array_add(params, lql_column_new("symbol", LQL_VALUE_TYPE_STRING, "Only this symbol's tags"));
		g_ptr_array_add(params, lql_column_new("tag", LQL_VALUE_TYPE_STRING, "Only this tag"));
		break;
	case COLLECTION_PORTFOLIOS:
	case COLLECTION_SCREENS:
		break;
	}
	return params;
}

/* an optional double, NULL when not a finite number */
static LqlValue *
maybe_double(
	gdouble value
){
	return isfinite(value) ? lql_value_new_double(value) : lql_value_new_null();
}

/* a parameter or the first argument, as text; NULL when absent or "" */
static gchar *
name_arg(
	LqlFetchRequest *request,
	const gchar     *param
){
	LqlValue *value = lql_fetch_request_get_n_args(request) > 0 ? lql_fetch_request_get_arg(request, 0) :
		lql_fetch_request_get_param(request, param);
	gchar *text;

	if (value == NULL || lql_value_is_null(value))
		return NULL;
	text = lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING ? g_strdup(lql_value_get_string(value)) :
		lql_value_to_string(value);
	if (*text == '\0') {
		g_free(text);
		return NULL;
	}
	return text;
}

/* whether a portfolio was named at all, even as "" */
static gboolean
portfolio_given(
	LqlFetchRequest *request
){
	LqlValue *value = lql_fetch_request_get_n_args(request) > 0 ? lql_fetch_request_get_arg(request, 0) :
		lql_fetch_request_get_param(request, "portfolio");

	return value != NULL && !lql_value_is_null(value);
}

static gboolean
as_of_param(
	LqlFetchRequest  *request,
	TickerDay        *out,
	GError          **error
){
	LqlValue *value = lql_fetch_request_get_param(request, "as_of");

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
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
		"as_of: must be a date, e.g. \"2026-01-01\" or \"-1m\"");
	return FALSE;
}

typedef struct
{
	LqlTable  *table;
	GPtrArray *watchlists;   /* TickerWatchlist */
	gdouble    band;
} Job;

static void
job_free(
	gpointer data
){
	Job *job = data;

	g_clear_pointer(&job->table, lql_table_unref);
	g_clear_pointer(&job->watchlists, g_ptr_array_unref);
	g_free(job);
}

/* the watchlists' rows, with @quotes (or none) */
static void
watchlist_rows(
	Job       *job,
	GPtrArray *quotes
){
	g_autoptr(GHashTable) by_symbol = g_hash_table_new(g_str_hash, g_str_equal);
	guint i;
	guint j;

	for (i = 0; quotes != NULL && i < quotes->len; i++)
		g_hash_table_insert(by_symbol, ((TickerQuote *)g_ptr_array_index(quotes, i))->symbol,
			g_ptr_array_index(quotes, i));
	for (i = 0; i < job->watchlists->len; i++) {
		TickerWatchlist *list = g_ptr_array_index(job->watchlists, i);

		for (j = 0; j < list->items->len; j++) {
			TickerWatchlistItem *item = g_ptr_array_index(list->items, j);
			TickerQuote *quote = g_hash_table_lookup(by_symbol, item->symbol);
			LqlRecord *row = lql_record_new();
			gdouble price = quote != NULL ? ticker_decimal_to_double(&quote->price) : NAN;
			gdouble previous = quote != NULL && quote->has_previous_close ?
				ticker_decimal_to_double(&quote->previous_close) : NAN;
			gdouble target = item->has_target ? ticker_decimal_to_double(&item->target_price) : NAN;

			lql_record_take(row, "watchlist", lql_value_new_string(list->name));
			lql_record_take(row, "position", lql_value_new_int(j + 1));
			lql_record_take(row, "symbol", lql_value_new_string(item->symbol));
			lql_record_take(row, "price", maybe_double(price));
			lql_record_take(row, "change_pct", maybe_double(previous > 0 ? (price - previous) / previous * 100 : NAN));
			lql_record_take(row, "target_price", maybe_double(target));
			/* how far the price must move to reach the target, in percent */
			lql_record_take(row, "to_target_pct", maybe_double(price > 0 ? (target - price) / price * 100 : NAN));
			lql_record_take(row, "note", ticker_rows_string(item->note));
			lql_record_take(row, "added", ticker_rows_day(item->added));
			lql_table_take_row(job->table, row);
		}
	}
}

static void
watchlist_quotes_done(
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
	watchlist_rows(job, quotes);
	g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
}

/* one portfolio's holdings, valued */
static void
holdings_rows(
	LqlTable              *table,
	const TickerValuation *valuation
){
	guint i;

	for (i = 0; i < valuation->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(valuation->positions, i);
		TickerQuote *quote = g_hash_table_lookup(valuation->quotes, position->symbol);
		const gchar *sleeve = g_hash_table_lookup(valuation->sleeve_of, position->symbol);
		LqlRecord *row = lql_record_new();
		gdouble cost = position->basis_known ? ticker_decimal_to_double(&position->cost) : NAN;
		gdouble price = quote != NULL ? ticker_decimal_to_double(&quote->price) : NAN;
		TickerDecimal multiplier;
		gdouble value;
		gdouble total = ticker_decimal_to_double(&valuation->value);

		ticker_symbol_get_multiplier(position->symbol, &multiplier);
		value = price * ticker_decimal_to_double(&position->quantity) * ticker_decimal_to_double(&multiplier);

		lql_record_take(row, "portfolio", lql_value_new_string(valuation->portfolio->name));
		lql_record_take(row, "symbol", lql_value_new_string(position->symbol));
		lql_record_take(row, "sleeve", ticker_rows_string(sleeve));
		lql_record_take(row, "quantity", ticker_rows_decimal(&position->quantity));
		lql_record_take(row, "cost", maybe_double(cost));
		lql_record_take(row, "price", maybe_double(price));
		lql_record_take(row, "value", maybe_double(value));
		lql_record_take(row, "gain", maybe_double(value - cost));
		lql_record_take(row, "gain_pct", maybe_double(cost > 0 ? (value - cost) / cost * 100 : NAN));
		lql_record_take(row, "weight", maybe_double(total > 0 ? value / total * 100 : NAN));
		lql_record_take(row, "income", ticker_rows_decimal(&position->income));
		lql_table_take_row(table, row);
	}
	/* the cash, as a row of its own */
	if (!ticker_decimal_is_zero(&valuation->cash)) {
		LqlRecord *row = lql_record_new();
		gdouble cash = ticker_decimal_to_double(&valuation->cash);
		gdouble total = ticker_decimal_to_double(&valuation->value);
		const TickerSleeveState *sleeve = NULL;
		guint j;

		for (i = 0; i < valuation->sleeves->len && sleeve == NULL; i++) {
			TickerSleeveState *state = g_ptr_array_index(valuation->sleeves, i);

			for (j = 0; j < state->symbols->len; j++)
				if (g_strcmp0(g_ptr_array_index(state->symbols, j), "(cash)") == 0)
					sleeve = state;
		}
		lql_record_take(row, "portfolio", lql_value_new_string(valuation->portfolio->name));
		lql_record_take(row, "symbol", lql_value_new_string("(cash)"));
		lql_record_take(row, "sleeve", ticker_rows_string(sleeve != NULL ? sleeve->sleeve : NULL));
		lql_record_take(row, "quantity", lql_value_new_null());
		lql_record_take(row, "cost", lql_value_new_double(cash));
		lql_record_take(row, "price", lql_value_new_null());
		lql_record_take(row, "value", lql_value_new_double(cash));
		lql_record_take(row, "gain", lql_value_new_double(0));
		lql_record_take(row, "gain_pct", lql_value_new_null());
		lql_record_take(row, "weight", maybe_double(total > 0 ? cash / total * 100 : NAN));
		lql_record_take(row, "income", lql_value_new_null());
		lql_table_take_row(table, row);
	}
}

/* one portfolio's sleeves; @band in percent points */
static void
drift_rows(
	LqlTable              *table,
	const TickerValuation *valuation,
	gdouble                band
){
	guint i;
	guint j;

	for (i = 0; i < valuation->sleeves->len; i++) {
		TickerSleeveState *state = g_ptr_array_index(valuation->sleeves, i);
		LqlRecord *row = lql_record_new();
		g_autoptr(GString) symbols = g_string_new(NULL);
		const gchar *action;

		for (j = 0; j < state->symbols->len; j++)
			g_string_append_printf(symbols, "%s%s", j > 0 ? ", " : "", (gchar *)g_ptr_array_index(state->symbols, j));
		if (fabs(state->drift * 100) < band)
			action = "hold";
		else
			action = ticker_decimal_sign(&state->difference) > 0 ? "buy" : "sell";
		lql_record_take(row, "portfolio", lql_value_new_string(valuation->portfolio->name));
		lql_record_take(row, "sleeve", lql_value_new_string(state->sleeve));
		lql_record_take(row, "selector", ticker_rows_string(state->selector));
		lql_record_take(row, "target", lql_value_new_double(state->target * 100));
		lql_record_take(row, "actual", lql_value_new_double(state->actual * 100));
		lql_record_take(row, "drift", lql_value_new_double(state->drift * 100));
		lql_record_take(row, "value", ticker_rows_decimal(&state->value));
		lql_record_take(row, "difference", ticker_rows_decimal(&state->difference));
		lql_record_take(row, "action", lql_value_new_string(action));
		lql_record_take(row, "symbols", lql_value_new_string(symbols->str));
		lql_table_take_row(table, row);
	}
}

static void
valued(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(TickerValuation) valuation = NULL;
	TickerCollectionSource *self = TICKER_COLLECTION_SOURCE(g_task_get_source_object(task));
	Job *job = g_task_get_task_data(task);
	GError *error = NULL;

	valuation = ticker_portfolio_value_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (valuation == NULL) {
		g_task_return_error(task, error);
		return;
	}
	if (self->kind == COLLECTION_PORTFOLIO_DRIFT)
		drift_rows(job->table, valuation, job->band);
	else
		holdings_rows(job->table, valuation);
	g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
}

/* the account names of @portfolio, joined */
static gchar *
account_names(
	TickerContext   *context,
	TickerPortfolio *portfolio
){
	g_autoptr(GString) names = g_string_new(NULL);
	guint i;

	for (i = 0; i < portfolio->accounts->len; i++) {
		g_autoptr(TickerAccount) account = ticker_ledger_get_account(ticker_context_get_ledger(context),
			g_array_index(portfolio->accounts, gint64, i), NULL);

		g_string_append_printf(names, "%s%s", i > 0 ? ", " : "", account != NULL ? account->name : "(deleted)");
	}
	return g_string_free(g_steal_pointer(&names), FALSE);
}

static void
source_fetch_async(
	LqlSource           *source,
	LqlFetchRequest     *request,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerCollectionSource *self = TICKER_COLLECTION_SOURCE(source);
	TickerCollections *collections = ticker_context_get_collections(self->context);
	g_autoptr(GTask) task = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autofree gchar *name = NULL;
	Job *job;
	GError *error = NULL;
	guint i;

	task = g_task_new(source, cancellable, callback, user_data);
	job = g_new0(Job, 1);
	job->table = lql_table_new();
	g_task_set_task_data(task, job, job_free);
	add_columns(self->kind, job->table);

	switch (self->kind) {
	case COLLECTION_WATCHLISTS: {
		LqlValue *value = lql_fetch_request_get_param(request, "value");
		g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
		g_auto(GStrv) symbols = NULL;

		name = name_arg(request, "watchlist");
		if (name != NULL) {
			TickerWatchlist *one = ticker_collections_get_watchlist(collections, name, &error);

			if (one == NULL)
				break;
			job->watchlists = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_watchlist_unref);
			g_ptr_array_add(job->watchlists, one);
		} else
			job->watchlists = ticker_collections_list_watchlists(collections, &error);
		if (job->watchlists == NULL)
			break;
		for (i = 0; i < job->watchlists->len; i++) {
			g_auto(GStrv) some = ticker_watchlist_dup_symbols(g_ptr_array_index(job->watchlists, i));
			guint j;

			for (j = 0; some[j] != NULL; j++)
				g_strv_builder_add(builder, some[j]);
		}
		symbols = g_strv_builder_end(builder);
		if ((value != NULL && lql_value_get_value_type(value) == LQL_VALUE_TYPE_BOOLEAN &&
		     !lql_value_get_boolean(value)) || symbols[0] == NULL) {
			watchlist_rows(job, NULL);
			break;
		}
		ticker_market_service_quotes_async(ticker_context_get_market(self->context), (const gchar * const *)symbols,
			TICKER_FETCH_CACHED, cancellable, watchlist_quotes_done, g_steal_pointer(&task));
		return;
	}
	case COLLECTION_PORTFOLIOS:
		list = ticker_collections_list_portfolios(collections, &error);
		for (i = 0; list != NULL && i < list->len; i++) {
			TickerPortfolio *portfolio = g_ptr_array_index(list, i);
			LqlRecord *row = lql_record_new();
			g_autoptr(GString) sleeves = g_string_new(NULL);
			guint j;

			for (j = 0; j < portfolio->targets->len; j++) {
				TickerTarget *target = g_ptr_array_index(portfolio->targets, j);

				g_string_append_printf(sleeves, "%s%s %g%%", j > 0 ? ", " : "", target->sleeve, target->weight * 100);
			}
			lql_record_take(row, "portfolio", lql_value_new_string(portfolio->name));
			lql_record_take(row, "kind", lql_value_new_string(ticker_portfolio_is_model(portfolio) ? "model" :
				"accounts"));
			lql_record_take(row, "accounts", lql_value_new_string_take(account_names(self->context, portfolio)));
			lql_record_take(row, "holdings", lql_value_new_int(portfolio->model->len));
			lql_record_take(row, "sleeves", lql_value_new_string(sleeves->str));
			lql_record_take(row, "description", ticker_rows_string(portfolio->description));
			lql_table_take_row(job->table, row);
		}
		break;
	case COLLECTION_PORTFOLIO_HOLDINGS:
	case COLLECTION_PORTFOLIO_DRIFT: {
		g_autoptr(TickerPortfolio) portfolio = NULL;
		LqlValue *band = lql_fetch_request_get_param(request, "band");
		TickerDay as_of;

		name = name_arg(request, "portfolio");
		if (name == NULL && !portfolio_given(request)) {
			g_set_error(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s needs a portfolio: %s \"Bridge\"",
				collection_names[self->kind].name, collection_names[self->kind].name);
			break;
		}
		if (!as_of_param(request, &as_of, &error))
			break;
		/* "" (a dashboard's default): the first portfolio, by name; none: no rows */
		if (name == NULL) {
			g_autoptr(GPtrArray) all = ticker_collections_list_portfolios(collections, &error);

			if (all == NULL || all->len == 0)
				break;
			portfolio = ticker_portfolio_ref(g_ptr_array_index(all, 0));
		} else
			portfolio = ticker_collections_get_portfolio(collections, name, &error);
		if (portfolio == NULL)
			break;
		job->band = 5;
		if (band != NULL && (lql_value_get_value_type(band) == LQL_VALUE_TYPE_DOUBLE ||
		                     lql_value_get_value_type(band) == LQL_VALUE_TYPE_INT))
			job->band = lql_value_get_value_type(band) == LQL_VALUE_TYPE_INT ? (gdouble)lql_value_get_int(band) :
				lql_value_get_double(band);
		ticker_portfolio_value_async(ticker_context_get_market(self->context), ticker_context_get_ledger(self->context),
			collections, portfolio, as_of, TICKER_FETCH_CACHED, cancellable, valued, g_steal_pointer(&task));
		return;
	}
	case COLLECTION_TAGS: {
		LqlValue *only = lql_fetch_request_get_param(request, "tag");

		name = name_arg(request, "symbol");
		list = ticker_collections_list_tags(collections, name, &error);
		for (i = 0; list != NULL && i < list->len; i++) {
			gchar **entry = g_ptr_array_index(list, i);
			LqlRecord *row;

			if (only != NULL && lql_value_get_value_type(only) == LQL_VALUE_TYPE_STRING &&
			    g_ascii_strcasecmp(lql_value_get_string(only), entry[1]) != 0)
				continue;
			row = lql_record_new();
			lql_record_take(row, "symbol", lql_value_new_string(entry[0]));
			lql_record_take(row, "tag", lql_value_new_string(entry[1]));
			lql_record_take(row, "source", lql_value_new_string(entry[2]));
			lql_table_take_row(job->table, row);
		}
		break;
	}
	case COLLECTION_SCREENS:
		list = ticker_context_list_screens(self->context, &error);
		for (i = 0; list != NULL && i < list->len; i++) {
			TickerScreen *screen = g_ptr_array_index(list, i);
			LqlRecord *row = lql_record_new();

			lql_record_take(row, "screen", lql_value_new_string(screen->name));
			lql_record_take(row, "description", ticker_rows_string(screen->description));
			lql_record_take(row, "builtin", lql_value_new_boolean(screen->builtin));
			lql_record_take(row, "query", lql_value_new_string(screen->query));
			lql_table_take_row(job->table, row);
		}
		break;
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

static gchar *
source_explain(
	LqlSource       *source,
	LqlFetchRequest *request
){
	(void)request;
	return g_strdup_printf("libreticker %s (%s)", collection_names[TICKER_COLLECTION_SOURCE(source)->kind].name,
		collection_names[TICKER_COLLECTION_SOURCE(source)->kind].about);
}

static void
ticker_collection_source_iface_init(
	LqlSourceInterface *iface
){
	iface->get_name = source_get_name;
	iface->get_columns = source_get_columns;
	iface->get_parameters = source_get_parameters;
	iface->explain = source_explain;
	iface->fetch_async = source_fetch_async;
	iface->fetch_finish = source_fetch_finish;
}

/* ---------------------------------------------------------------------------
 * has_tag()
 * ------------------------------------------------------------------------- */

static LqlValue *
has_tag_call(
	LqlFunctionCall  *call,
	gpointer          user_data,
	GError          **error
){
	TickerCollections *collections = user_data;
	LqlValue *symbol;
	LqlValue *tag;

	if (lql_function_call_get_n_args(call) != 2) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"has_tag takes a symbol and a tag: has_tag(symbol, \"reit\")");
		return NULL;
	}
	symbol = lql_function_call_get_arg(call, 0);
	tag = lql_function_call_get_arg(call, 1);
	if (lql_value_is_null(symbol) || lql_value_is_null(tag))
		return lql_value_new_null();
	if (lql_value_get_value_type(symbol) != LQL_VALUE_TYPE_STRING ||
	    lql_value_get_value_type(tag) != LQL_VALUE_TYPE_STRING) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"has_tag takes two strings: has_tag(symbol, \"reit\")");
		return NULL;
	}
	return lql_value_new_boolean(ticker_collections_has_tag(collections, lql_value_get_string(symbol),
		lql_value_get_string(tag)));
}

/* ---------------------------------------------------------------------------
 * Choosing symbols for market sources
 * ------------------------------------------------------------------------- */

/* every symbol with a quantity in @positions */
static void
add_positions(
	GPtrArray *into,
	GPtrArray *positions
){
	guint i;

	for (i = 0; positions != NULL && i < positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(positions, i);

		if (!ticker_decimal_is_zero(&position->quantity))
			g_ptr_array_add(into, g_strdup(position->symbol));
	}
}

/* the strings of a string or a list of strings */
static GStrv
strings_of(
	LqlValue *value
){
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	guint i;

	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING)
		g_strv_builder_add(builder, lql_value_get_string(value));
	else if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);

		for (i = 0; i < items->len; i++)
			if (lql_value_get_value_type(g_ptr_array_index(items, i)) == LQL_VALUE_TYPE_STRING)
				g_strv_builder_add(builder, lql_value_get_string(g_ptr_array_index(items, i)));
	}
	return g_strv_builder_end(builder);
}

gboolean
ticker_lql_selected_symbols(
	TickerContext    *context,
	LqlFetchRequest  *request,
	GPtrArray       **symbols,
	GError          **error
){
	TickerCollections *collections = ticker_context_get_collections(context);
	TickerLedger *ledger = ticker_context_get_ledger(context);
	g_autoptr(GPtrArray) chosen = NULL;
	LqlValue *value;
	gboolean any = FALSE;
	guint i;

	chosen = g_ptr_array_new_with_free_func(g_free);

	value = lql_fetch_request_get_param(request, "tag");
	if (value != NULL && !lql_value_is_null(value)) {
		g_auto(GStrv) tags = strings_of(value);

		if (tags[0] == NULL) {
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"tag: takes a tag or a list of tags, e.g. tag: \"reit\" or tag: [\"reit\", \"bdc\"]");
			return FALSE;
		}
		any = TRUE;
		for (i = 0; tags[i] != NULL; i++) {
			g_auto(GStrv) tagged = ticker_collections_symbols_tagged(collections, tags[i]);
			guint j;

			for (j = 0; tagged[j] != NULL; j++)
				g_ptr_array_add(chosen, g_strdup(tagged[j]));
		}
	}

	value = lql_fetch_request_get_param(request, "watchlist");
	if (value != NULL && !lql_value_is_null(value)) {
		g_auto(GStrv) names = strings_of(value);

		any = TRUE;
		/* "" (a dashboard's default): every watchlist */
		if (names[0] != NULL && names[1] == NULL && *names[0] == '\0') {
			g_autoptr(GPtrArray) lists = ticker_collections_list_watchlists(collections, error);

			if (lists == NULL)
				return FALSE;
			for (i = 0; i < lists->len; i++) {
				g_auto(GStrv) watched = ticker_watchlist_dup_symbols(g_ptr_array_index(lists, i));
				guint j;

				for (j = 0; watched[j] != NULL; j++)
					g_ptr_array_add(chosen, g_strdup(watched[j]));
			}
			g_clear_pointer(&names, g_strfreev);
			names = g_new0(gchar *, 1);
		}
		for (i = 0; names[i] != NULL; i++) {
			g_autoptr(TickerWatchlist) list = ticker_collections_get_watchlist(collections, names[i], error);
			g_auto(GStrv) watched = NULL;
			guint j;

			if (list == NULL)
				return FALSE;
			watched = ticker_watchlist_dup_symbols(list);
			for (j = 0; watched[j] != NULL; j++)
				g_ptr_array_add(chosen, g_strdup(watched[j]));
		}
	}

	value = lql_fetch_request_get_param(request, "portfolio");
	if (value != NULL && !lql_value_is_null(value)) {
		g_auto(GStrv) names = strings_of(value);

		any = TRUE;
		for (i = 0; names[i] != NULL; i++) {
			g_autoptr(TickerPortfolio) portfolio = NULL;
			g_autoptr(GPtrArray) positions = NULL;

			/* "" (a dashboard's default): the first portfolio; none: nothing */
			if (*names[i] == '\0') {
				g_autoptr(GPtrArray) all = ticker_collections_list_portfolios(collections, error);

				if (all == NULL)
					return FALSE;
				if (all->len == 0)
					continue;
				portfolio = ticker_portfolio_ref(g_ptr_array_index(all, 0));
			} else
				portfolio = ticker_collections_get_portfolio(collections, names[i], error);
			if (portfolio == NULL)
				return FALSE;
			positions = ticker_portfolio_positions(portfolio, ledger, TICKER_DAY_NONE, NULL, NULL, error);
			if (positions == NULL)
				return FALSE;
			add_positions(chosen, positions);
		}
	}

	value = lql_fetch_request_get_param(request, "held");
	if (value != NULL && lql_value_get_value_type(value) == LQL_VALUE_TYPE_BOOLEAN && lql_value_get_boolean(value)) {
		g_autoptr(TickerLedgerState) state = ticker_ledger_compute(ledger, 0, TICKER_DAY_NONE, error);

		if (state == NULL)
			return FALSE;
		any = TRUE;
		add_positions(chosen, state->positions);
	}

	*symbols = any ? g_steal_pointer(&chosen) : NULL;
	return TRUE;
}

void
ticker_lql_add_selection_parameters(
	GPtrArray *params
){
	g_ptr_array_add(params, lql_column_new("tag", LQL_VALUE_TYPE_STRING,
		"The symbols with this tag (or any of a list of tags)"));
	g_ptr_array_add(params, lql_column_new("watchlist", LQL_VALUE_TYPE_STRING, "The symbols of this watchlist"));
	g_ptr_array_add(params, lql_column_new("portfolio", LQL_VALUE_TYPE_STRING, "What this portfolio holds"));
	g_ptr_array_add(params, lql_column_new("held", LQL_VALUE_TYPE_BOOLEAN, "What your accounts hold"));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

gboolean
ticker_lql_register_collections(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
){
	g_autoptr(LqlFunction) has_tag = NULL;
	guint i;

	for (i = 0; i < G_N_ELEMENTS(collection_names); i++) {
		g_autoptr(TickerCollectionSource) source = g_object_new(TICKER_TYPE_COLLECTION_SOURCE, NULL);

		source->kind = collection_names[i].kind;
		source->context = context;
		if (!lql_environment_register_source_command(environment, collection_names[i].name, LQL_SOURCE(source),
				error))
			return FALSE;
	}
	has_tag = lql_function_new_scalar("has_tag", LQL_VALUE_TYPE_BOOLEAN, has_tag_call,
		g_object_ref(ticker_context_get_collections(context)), g_object_unref);
	return lql_environment_register_function(environment, has_tag, error);
}
