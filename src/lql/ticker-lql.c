/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql.c - libreticker's data as LQL sources, and running queries.
 *
 * One source class serves every source command; its kind says which
 * market service request it makes and which rows it builds (the shared
 * row builders of ticker-market-rows.c). A fetch resolves its symbols,
 * then requests them one after another, appending rows; a symbol nobody
 * knows is skipped (a list of twenty should not fail on one delisting),
 * any other failure fails the query with the provider's message.
 */

#include <string.h>

#include "ticker.h"
#include "ticker-lql-private.h"
#include "../market/ticker-market-rows-private.h"

typedef enum
{
	SOURCE_QUOTES = 0,
	SOURCE_HISTORY,
	SOURCE_DIVIDENDS,
	SOURCE_SPLITS,
	SOURCE_FUNDAMENTALS,
	SOURCE_PROFILES,
	SOURCE_METRICS,
	SOURCE_UNIVERSE,
	SOURCE_DIVIDEND_STATS,
	SOURCE_DIVIDEND_CALENDAR,
	SOURCE_FFO
} SourceKind;

static const struct {
	SourceKind   kind;
	const gchar *name;
	const gchar *about;
} source_names[] = {
	{ SOURCE_QUOTES, "quotes", "latest quotes of the given symbols" },
	{ SOURCE_HISTORY, "history", "daily prices of the given symbols" },
	{ SOURCE_DIVIDENDS, "dividends", "dividend payments of the given symbols" },
	{ SOURCE_SPLITS, "splits", "splits of the given symbols" },
	{ SOURCE_FUNDAMENTALS, "fundamentals", "fundamental metrics, one row per symbol" },
	{ SOURCE_PROFILES, "profiles", "who issues each symbol" },
	{ SOURCE_METRICS, "metrics", "reported histories of a metric" },
	{ SOURCE_UNIVERSE, "universe", "every symbol libreticker knows, with its profile" },
	{ SOURCE_DIVIDEND_STATS, "dividend_stats", "what each symbol's dividend history says: growth, streaks, next payment" },
	{ SOURCE_DIVIDEND_CALENDAR, "dividend_calendar", "dividends expected between two dates, announced or projected" },
	{ SOURCE_FFO, "ffo", "REIT funds from operations: FFO, AFFO and the dividend's payout ratio over each" }
};

#define TICKER_TYPE_MARKET_SOURCE (ticker_market_source_get_type())
G_DECLARE_FINAL_TYPE(TickerMarketSource, ticker_market_source, TICKER, MARKET_SOURCE, GObject)

struct _TickerMarketSource
{
	GObject parent_instance;

	SourceKind           kind;
	TickerMarketService *market;
	TickerContext       *context;   /* not owned: for tag:, watchlist:, portfolio:, held: */
};

static void ticker_market_source_iface_init(LqlSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerMarketSource, ticker_market_source, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(LQL_TYPE_SOURCE, ticker_market_source_iface_init))

static void
ticker_market_source_dispose(
	GObject *object
){
	g_clear_object(&TICKER_MARKET_SOURCE(object)->market);

	G_OBJECT_CLASS(ticker_market_source_parent_class)->dispose(object);
}

static void
ticker_market_source_class_init(
	TickerMarketSourceClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_market_source_dispose;
}

static void
ticker_market_source_init(
	TickerMarketSource *self
){
	(void)self;
}

/* ---------------------------------------------------------------------------
 * Declarations for editors and help
 * ------------------------------------------------------------------------- */

static const gchar *
source_get_name(
	LqlSource *source
){
	return source_names[TICKER_MARKET_SOURCE(source)->kind].name;
}

/* the columns, from the row builders' own table layout */
static GPtrArray *
source_get_columns(
	LqlSource *source
){
	g_autoptr(LqlTable) table = NULL;
	GPtrArray *columns;
	guint i;

	table = lql_table_new();
	switch (TICKER_MARKET_SOURCE(source)->kind) {
	case SOURCE_QUOTES:
		ticker_rows_quote_columns(table);
		break;
	case SOURCE_HISTORY:
		ticker_rows_bar_columns(table, TRUE);
		break;
	case SOURCE_DIVIDENDS:
		ticker_rows_dividend_columns(table, TRUE);
		break;
	case SOURCE_SPLITS:
		ticker_rows_split_columns(table, TRUE);
		break;
	case SOURCE_METRICS:
		ticker_rows_metric_columns(table, TRUE);
		break;
	case SOURCE_FUNDAMENTALS:
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "as_of", LQL_VALUE_TYPE_TIMESTAMP);
		lql_table_add_column(table, "pe_ttm", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "dividend_yield", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "payout_ratio", LQL_VALUE_TYPE_DOUBLE);
		break;
	case SOURCE_PROFILES:
	case SOURCE_UNIVERSE:
		ticker_rows_profile_columns(table);
		break;
	case SOURCE_DIVIDEND_STATS:
		ticker_rows_dividend_stats_columns(table);
		break;
	case SOURCE_DIVIDEND_CALENDAR:
		ticker_rows_dividend_columns(table, TRUE);
		lql_table_add_column(table, "status", LQL_VALUE_TYPE_STRING);
		break;
	case SOURCE_FFO:
		ticker_rows_ffo_columns(table);
		break;
	}
	columns = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	for (i = 0; i < lql_table_get_n_columns(table); i++)
		g_ptr_array_add(columns, lql_column_ref(lql_table_get_column(table, i)));
	return columns;
}

static GPtrArray *
source_get_parameters(
	LqlSource *source
){
	GPtrArray *params;
	SourceKind kind;

	kind = TICKER_MARKET_SOURCE(source)->kind;
	params = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	if (kind == SOURCE_HISTORY || kind == SOURCE_DIVIDENDS || kind == SOURCE_METRICS ||
	    kind == SOURCE_DIVIDEND_CALENDAR) {
		g_ptr_array_add(params, lql_column_new("from", LQL_VALUE_TYPE_STRING,
			"First date: YYYY-MM-DD, or an offset such as \"-5y\""));
		g_ptr_array_add(params, lql_column_new("to", LQL_VALUE_TYPE_STRING, "Last date"));
	}
	if (kind == SOURCE_METRICS)
		g_ptr_array_add(params, lql_column_new("metric", LQL_VALUE_TYPE_STRING,
			"The metric: eps_diluted, revenue, dividends_per_share, ..."));
	if (kind != SOURCE_UNIVERSE)
		ticker_lql_add_selection_parameters(params);
	g_ptr_array_add(params, lql_column_new("refresh", LQL_VALUE_TYPE_BOOLEAN,
		"Ask the providers even when the cache is fresh"));
	g_ptr_array_add(params, lql_column_new("offline", LQL_VALUE_TYPE_BOOLEAN,
		"Use cached data only"));
	return params;
}

/* symbol == "X" is applied while fetching: only X is requested */
static LqlPushdown
source_classify(
	LqlSource       *source,
	LqlFetchRequest *request,
	LqlNode         *predicate
){
	LqlNode *value;

	(void)source;
	if (lql_fetch_request_get_n_args(request) > 0)
		return LQL_PUSHDOWN_NONE;
	if (lql_node_get_kind(predicate) != LQL_NODE_BINARY ||
	    lql_node_get_operator(predicate) != LQL_OP_EQ ||
	    !lql_node_is_field(lql_node_get_child(predicate, 0), "symbol"))
		return LQL_PUSHDOWN_NONE;
	value = lql_node_get_child(predicate, 1);
	if (lql_node_get_kind(value) != LQL_NODE_LITERAL ||
	    lql_value_get_value_type(lql_node_get_value(value)) != LQL_VALUE_TYPE_STRING)
		return LQL_PUSHDOWN_NONE;
	/* still checked by LQL: a normalised symbol may differ in case */
	return LQL_PUSHDOWN_HINT;
}

/* ---------------------------------------------------------------------------
 * Fetching
 * ------------------------------------------------------------------------- */

typedef struct
{
	SourceKind         kind;
	GPtrArray         *symbols;   /* gchar*, normalised */
	guint              next;
	TickerDay          from;
	TickerDay          to;
	gchar             *metric;
	TickerFetchPolicy  policy;
	LqlTable          *table;
} FetchJob;

static void
fetch_job_free(
	gpointer data
){
	FetchJob *job;

	job = data;
	g_ptr_array_unref(job->symbols);
	g_free(job->metric);
	g_clear_pointer(&job->table, lql_table_unref);
	g_free(job);
}

/* adds one symbol (normalised, deduplicated) or fails on a bad one */
static gboolean
add_symbol(
	FetchJob     *job,
	LqlValue     *value,
	GError      **error
){
	g_autofree gchar *symbol = NULL;
	guint i;

	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);

		for (i = 0; i < items->len; i++)
			if (!add_symbol(job, g_ptr_array_index(items, i), error))
				return FALSE;
		return TRUE;
	}
	if (lql_value_get_value_type(value) != LQL_VALUE_TYPE_STRING) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s takes symbols as strings, e.g. %s \"SCHD\"", source_names[job->kind].name,
			source_names[job->kind].name);
		return FALSE;
	}
	symbol = ticker_symbol_normalize(lql_value_get_string(value));
	if (!ticker_symbol_is_valid(symbol)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s' is not a valid symbol",
			lql_value_get_string(value));
		return FALSE;
	}
	for (i = 0; i < job->symbols->len; i++)
		if (strcmp(g_ptr_array_index(job->symbols, i), symbol) == 0)
			return TRUE;
	g_ptr_array_add(job->symbols, g_steal_pointer(&symbol));
	return TRUE;
}

/* a from:/to: value: a string date or offset, or a timestamp */
static gboolean
day_param(
	LqlFetchRequest  *request,
	const gchar      *name,
	TickerDay        *day,
	GError          **error
){
	LqlValue *value;
	GError *cause;

	value = lql_fetch_request_get_param(request, name);
	if (value == NULL || lql_value_is_null(value))
		return TRUE;
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_TIMESTAMP) {
		*day = ticker_day_from_unix_usec(lql_value_get_timestamp(value));
		return TRUE;
	}
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING) {
		cause = NULL;
		*day = ticker_day_parse_relative(lql_value_get_string(value), ticker_day_today(), &cause);
		if (*day == TICKER_DAY_NONE) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s: %s", name,
				cause->message);
			g_error_free(cause);
			return FALSE;
		}
		return TRUE;
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
		"%s: must be a date, e.g. \"2024-01-01\" or \"-5y\"", name);
	return FALSE;
}

/* a boolean named parameter */
static gboolean
bool_param(
	LqlFetchRequest *request,
	const gchar     *name
){
	LqlValue *value;

	value = lql_fetch_request_get_param(request, name);
	return value != NULL && lql_value_get_value_type(value) == LQL_VALUE_TYPE_BOOLEAN &&
		lql_value_get_boolean(value);
}

static void fetch_next(GTask *task);

/* NOT_FOUND skips the symbol; anything else fails the query */
static gboolean
symbol_failed(
	GTask  *task,
	GError *error
){
	if (g_error_matches(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND)) {
		g_debug("LQL source skips a symbol: %s", error->message);
		g_error_free(error);
		return FALSE;
	}
	g_task_return_error(task, error);
	g_object_unref(task);
	return TRUE;
}

static void
history_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerBarSeries) bars = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	bars = ticker_market_service_history_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (bars == NULL && symbol_failed(task, error))
		return;
	for (i = 0; bars != NULL && i < ticker_bar_series_get_n_bars(bars); i++)
		lql_table_take_row(job->table, ticker_rows_bar(bars->symbol, ticker_bar_series_get_bar(bars, i)));
	fetch_next(task);
}

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) dividends = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (dividends == NULL && symbol_failed(task, error))
		return;
	for (i = 0; dividends != NULL && i < dividends->len; i++)
		lql_table_take_row(job->table, ticker_rows_dividend(g_ptr_array_index(dividends, i), TRUE));
	fetch_next(task);
}

static void
splits_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) splits = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	splits = ticker_market_service_splits_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (splits == NULL && symbol_failed(task, error))
		return;
	for (i = 0; splits != NULL && i < splits->len; i++)
		lql_table_take_row(job->table, ticker_rows_split(g_ptr_array_index(splits, i), TRUE));
	fetch_next(task);
}

static void
fundamentals_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerFundamentals) fundamentals = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;

	fundamentals = ticker_market_service_fundamentals_finish(TICKER_MARKET_SERVICE(source), result,
		&error);
	if (fundamentals == NULL && symbol_failed(task, error))
		return;
	if (fundamentals != NULL)
		lql_table_take_row(job->table, ticker_rows_fundamentals(fundamentals));
	fetch_next(task);
}

static void
profile_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerProfile) profile = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;

	profile = ticker_market_service_profile_finish(TICKER_MARKET_SERVICE(source), result, &error);
	/* the universe lists what it can describe; it never fails on one */
	if (profile == NULL && job->kind == SOURCE_UNIVERSE) {
		g_clear_error(&error);
	} else if (profile == NULL && symbol_failed(task, error)) {
		return;
	}
	if (profile != NULL)
		lql_table_take_row(job->table, ticker_rows_profile(profile));
	fetch_next(task);
}

static void
metric_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerMetricSeries) series = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	series = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (series == NULL && symbol_failed(task, error))
		return;
	/* the service returns the whole reported history: keep the periods
	 * that end inside from..to */
	for (i = 0; series != NULL && i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (job->from != TICKER_DAY_NONE && point->period_end < job->from)
			continue;
		if (job->to != TICKER_DAY_NONE && point->period_end > job->to)
			continue;
		lql_table_take_row(job->table, ticker_rows_metric(series, point, TRUE));
	}
	fetch_next(task);
}

static void
quotes_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) failures = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures,
		&error);
	if (quotes == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	for (i = 0; i < quotes->len; i++)
		lql_table_take_row(job->table, ticker_rows_quote(g_ptr_array_index(quotes, i)));
	job->next = job->symbols->len;
	fetch_next(task);
}

static void
dividend_stats_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) stats = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	stats = ticker_dividend_stats_fetch_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (stats == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	for (i = 0; i < stats->len; i++)
		lql_table_take_row(job->table, ticker_rows_dividend_stats(g_ptr_array_index(stats, i)));
	job->next = job->symbols->len;
	fetch_next(task);
}

static void
ffo_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) records = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	records = ticker_ffo_fetch_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (records == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	for (i = 0; i < records->len; i++)
		lql_table_take_row(job->table, ticker_rows_ffo(g_ptr_array_index(records, i)));
	job->next = job->symbols->len;
	fetch_next(task);
}

static void
dividend_calendar_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) payments = NULL;
	GTask *task = user_data;
	FetchJob *job = g_task_get_task_data(task);
	GError *error = NULL;
	guint i;

	payments = ticker_dividend_calendar_fetch_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (payments == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	for (i = 0; i < payments->len; i++) {
		TickerDividend *payment = g_ptr_array_index(payments, i);
		LqlRecord *row = ticker_rows_dividend(payment, TRUE);

		lql_record_take(row, "status", lql_value_new_string(
			g_strcmp0(payment->provider, "projected") == 0 ? "projected" :
			payment->ex_day > ticker_day_today() ? "announced" : "paid"));
		lql_table_take_row(job->table, row);
	}
	job->next = job->symbols->len;
	fetch_next(task);
}

/* the job's symbols as a strv */
static GStrv
job_symbols(
	FetchJob *job
){
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	guint i;

	for (i = 0; i < job->symbols->len; i++)
		g_strv_builder_add(builder, g_ptr_array_index(job->symbols, i));
	return g_strv_builder_end(builder);
}

/*
 * fetch_next:
 * Requests the next symbol, or completes with the table.
 */
static void
fetch_next(
	GTask *task
){
	TickerMarketSource *self;
	FetchJob *job;
	GCancellable *cancellable;
	const gchar *symbol;

	self = TICKER_MARKET_SOURCE(g_task_get_source_object(task));
	job = g_task_get_task_data(task);
	cancellable = g_task_get_cancellable(task);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	if (job->next >= job->symbols->len) {
		g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
		g_object_unref(task);
		return;
	}
	symbol = g_ptr_array_index(job->symbols, job->next++);
	switch (job->kind) {
	case SOURCE_QUOTES: {
		/* all symbols in one request: quotes tolerate unknown symbols */
		g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
		g_auto(GStrv) symbols = NULL;
		guint i;

		for (i = 0; i < job->symbols->len; i++)
			g_strv_builder_add(builder, g_ptr_array_index(job->symbols, i));
		symbols = g_strv_builder_end(builder);
		ticker_market_service_quotes_async(self->market, (const gchar * const *)symbols,
			job->policy, cancellable, quotes_done, task);
		break;
	}
	case SOURCE_HISTORY:
		ticker_market_service_history_async(self->market, symbol, job->from, job->to, job->policy,
			cancellable, history_done, task);
		break;
	case SOURCE_DIVIDENDS:
		ticker_market_service_dividends_async(self->market, symbol, job->from, job->to, job->policy,
			cancellable, dividends_done, task);
		break;
	case SOURCE_SPLITS:
		ticker_market_service_splits_async(self->market, symbol, job->policy, cancellable,
			splits_done, task);
		break;
	case SOURCE_FUNDAMENTALS:
		ticker_market_service_fundamentals_async(self->market, symbol, job->policy, cancellable,
			fundamentals_done, task);
		break;
	case SOURCE_PROFILES:
	case SOURCE_UNIVERSE:
		ticker_market_service_profile_async(self->market, symbol, job->policy, cancellable,
			profile_done, task);
		break;
	case SOURCE_METRICS:
		ticker_market_service_metric_async(self->market, symbol, job->metric, job->policy,
			cancellable, metric_done, task);
		break;
	case SOURCE_DIVIDEND_STATS: {
		g_auto(GStrv) symbols = job_symbols(job);

		ticker_dividend_stats_fetch_async(self->market, (const gchar * const *)symbols, TICKER_DAY_NONE,
			job->policy, cancellable, dividend_stats_done, task);
		break;
	}
	case SOURCE_FFO: {
		g_auto(GStrv) symbols = job_symbols(job);

		ticker_ffo_fetch_async(self->market, (const gchar * const *)symbols, TICKER_DAY_NONE,
			job->policy, cancellable, ffo_done, task);
		break;
	}
	case SOURCE_DIVIDEND_CALENDAR: {
		g_auto(GStrv) symbols = job_symbols(job);

		/* a window: today to three months out unless given */
		ticker_dividend_calendar_fetch_async(self->market, (const gchar * const *)symbols,
			job->from != TICKER_DAY_NONE ? job->from : ticker_day_today(),
			job->to != TICKER_DAY_NONE ? job->to : ticker_day_add_months(ticker_day_today(), 3),
			job->policy, cancellable, dividend_calendar_done, task);
		break;
	}
	}
}

/* every symbol the universe lists: cached profiles and the demo market */
static void
universe_symbols(
	TickerMarketSource *self,
	FetchJob           *job
){
	g_auto(GStrv) stored = NULL;
	TickerProvider *demo;
	guint i;

	stored = ticker_store_list_symbols(ticker_market_service_get_store(self->market), NULL);
	for (i = 0; stored != NULL && stored[i] != NULL; i++) {
		g_autoptr(LqlValue) value = lql_value_new_string(stored[i]);

		add_symbol(job, value, NULL);
	}
	demo = ticker_market_service_get_provider(self->market, "demo");
	if (demo != NULL && TICKER_IS_DEMO_PROVIDER(demo)) {
		g_auto(GStrv) symbols = ticker_demo_provider_list_symbols(TICKER_DEMO_PROVIDER(demo));

		for (i = 0; symbols[i] != NULL; i++) {
			g_autoptr(LqlValue) value = lql_value_new_string(symbols[i]);

			add_symbol(job, value, NULL);
		}
	}
}

static void
source_fetch_async(
	LqlSource           *source,
	LqlFetchRequest     *request,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerMarketSource *self;
	FetchJob *job;
	GTask *task;
	GError *error;
	LqlValue *metric;
	guint i;

	self = TICKER_MARKET_SOURCE(source);
	task = g_task_new(source, cancellable, callback, user_data);
	job = g_new0(FetchJob, 1);
	job->kind = self->kind;
	job->symbols = g_ptr_array_new_with_free_func(g_free);
	job->from = TICKER_DAY_NONE;
	job->to = TICKER_DAY_NONE;
	job->table = lql_table_new();
	g_task_set_task_data(task, job, fetch_job_free);
	error = NULL;

	/* the columns, fixed even when no row comes back */
	switch (job->kind) {
	case SOURCE_QUOTES:
		ticker_rows_quote_columns(job->table);
		break;
	case SOURCE_HISTORY:
		ticker_rows_bar_columns(job->table, TRUE);
		break;
	case SOURCE_DIVIDENDS:
		ticker_rows_dividend_columns(job->table, TRUE);
		break;
	case SOURCE_SPLITS:
		ticker_rows_split_columns(job->table, TRUE);
		break;
	case SOURCE_METRICS:
		ticker_rows_metric_columns(job->table, TRUE);
		break;
	case SOURCE_PROFILES:
	case SOURCE_UNIVERSE:
		ticker_rows_profile_columns(job->table);
		break;
	case SOURCE_FUNDAMENTALS:
		break;
	case SOURCE_DIVIDEND_STATS:
		ticker_rows_dividend_stats_columns(job->table);
		break;
	case SOURCE_DIVIDEND_CALENDAR:
		ticker_rows_dividend_columns(job->table, TRUE);
		lql_table_add_column(job->table, "status", LQL_VALUE_TYPE_STRING);
		break;
	case SOURCE_FFO:
		ticker_rows_ffo_columns(job->table);
		break;
	}

	/* symbols: arguments, or a pushed-down symbol == "X" */
	for (i = 0; i < lql_fetch_request_get_n_args(request); i++)
		if (!add_symbol(job, lql_fetch_request_get_arg(request, i), &error))
			goto fail;
	for (i = 0; job->symbols->len == 0 && i < lql_fetch_request_get_n_predicates(request); i++) {
		if (lql_fetch_request_get_pushdown(request, i) == LQL_PUSHDOWN_NONE)
			continue;
		if (!add_symbol(job, lql_node_get_value(lql_node_get_child(
				lql_fetch_request_get_predicate(request, i), 1)), &error))
			goto fail;
	}
	/* symbols: chosen by tag:, watchlist:, portfolio: or held: */
	if (job->kind != SOURCE_UNIVERSE && self->context != NULL) {
		g_autoptr(GPtrArray) selected = NULL;

		if (!ticker_lql_selected_symbols(self->context, request, &selected, &error))
			goto fail;
		if (selected != NULL) {
			for (i = 0; i < selected->len; i++) {
				g_autoptr(LqlValue) value = lql_value_new_string(g_ptr_array_index(selected, i));

				if (!add_symbol(job, value, &error))
					goto fail;
			}
			/* a selection of nothing is an empty answer, not an error */
			if (job->symbols->len == 0) {
				g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
				g_object_unref(task);
				return;
			}
		}
	}
	if (job->kind == SOURCE_UNIVERSE)
		universe_symbols(self, job);
	else if (job->symbols->len == 0) {
		g_set_error(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s needs symbols: %s \"SCHD\", \"O\" (or a list parameter such as $symbols)",
			source_names[job->kind].name, source_names[job->kind].name);
		goto fail;
	}

	if (!day_param(request, "from", &job->from, &error) || !day_param(request, "to", &job->to, &error))
		goto fail;
	if (job->kind == SOURCE_METRICS) {
		metric = lql_fetch_request_get_param(request, "metric");
		if (metric == NULL || lql_value_get_value_type(metric) != LQL_VALUE_TYPE_STRING) {
			g_set_error_literal(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"metrics needs metric: \"eps_diluted\" (or revenue, dividends_per_share, ...)");
			goto fail;
		}
		job->metric = g_strdup(lql_value_get_string(metric));
	}
	job->policy = bool_param(request, "offline") ? TICKER_FETCH_OFFLINE :
		bool_param(request, "refresh") ? TICKER_FETCH_REFRESH : TICKER_FETCH_CACHED;
	fetch_next(task);
	return;

fail:
	g_task_return_error(task, error);
	g_object_unref(task);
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
	return g_strdup_printf("libreticker %s (%s)", source_names[TICKER_MARKET_SOURCE(source)->kind].name,
		source_names[TICKER_MARKET_SOURCE(source)->kind].about);
}

static void
ticker_market_source_iface_init(
	LqlSourceInterface *iface
){
	iface->get_name = source_get_name;
	iface->get_columns = source_get_columns;
	iface->get_parameters = source_get_parameters;
	iface->classify_predicate = source_classify;
	iface->explain = source_explain;
	iface->fetch_async = source_fetch_async;
	iface->fetch_finish = source_fetch_finish;
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

/**
 * ticker_lql_register:
 * @context: a context
 * @environment: an LQL environment
 * @error: return location for an error
 *
 * Registers libreticker's source commands (see the file description) in
 * @environment, which may belong to another host: cmacs's LQL REPL, a
 * script. The sources keep the context's market service alive.
 *
 * Returns: %FALSE when a name is already taken in @environment
 */
gboolean
ticker_lql_register(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), FALSE);
	g_return_val_if_fail(environment != NULL, FALSE);

	for (i = 0; i < G_N_ELEMENTS(source_names); i++) {
		g_autoptr(TickerMarketSource) source = NULL;

		source = g_object_new(TICKER_TYPE_MARKET_SOURCE, NULL);
		source->kind = source_names[i].kind;
		source->market = g_object_ref(ticker_context_get_market(context));
		source->context = context;
		if (!lql_environment_register_source_command(environment, source_names[i].name,
				LQL_SOURCE(source), error))
			return FALSE;
	}
	return ticker_lql_register_ledger(context, environment, error) &&
	       ticker_lql_register_collections(context, environment, error) &&
	       ticker_lql_register_strategies(context, environment, error);
}

/**
 * ticker_lql_value_from_text:
 * @text: a value as text (a parameter from a command line or a form)
 *
 * Types @text the way the lql program types a parameter: an integer, a
 * number, TRUE or FALSE, an ISO date (a timestamp at midnight UTC), a
 * comma-separated list of those (an array), otherwise a string. A list
 * may also be written in brackets, as LQL and YAML write it ("[O, MAIN]",
 * "[\"O\"]" and "[]" are arrays even with one element or none), and a
 * value in double or single quotes is a string as it stands ("\"42\"").
 *
 * Returns: (transfer full): the value
 */
LqlValue *
ticker_lql_value_from_text(
	const gchar *text
){
	gint64 integer;
	gdouble number;
	gchar *end;
	TickerDay day;
	gsize length;

	g_return_val_if_fail(text != NULL, NULL);

	length = strlen(text);
	/* a quoted string is taken literally, without the quotes */
	if (length >= 2 && (text[0] == '"' || text[0] == '\'') && text[length - 1] == text[0])
		return lql_value_new_string_take(g_strndup(text + 1, length - 2));
	/* a bracketed list is an array whatever its length */
	if (length >= 2 && text[0] == '[' && text[length - 1] == ']') {
		g_autofree gchar *inner = g_strndup(text + 1, length - 2);
		g_auto(GStrv) parts = g_strsplit(inner, ",", -1);
		g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
		guint i;

		for (i = 0; parts[i] != NULL; i++) {
			g_strstrip(parts[i]);
			if (*parts[i] != '\0')
				g_ptr_array_add(items, ticker_lql_value_from_text(parts[i]));
		}
		return lql_value_new_array(items);
	}
	if (strchr(text, ',') != NULL) {
		g_auto(GStrv) parts = g_strsplit(text, ",", -1);
		g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
		guint i;

		for (i = 0; parts[i] != NULL; i++) {
			g_strstrip(parts[i]);
			if (*parts[i] != '\0')
				g_ptr_array_add(items, ticker_lql_value_from_text(parts[i]));
		}
		return lql_value_new_array(items);
	}
	if (g_ascii_string_to_signed(text, 10, G_MININT64, G_MAXINT64, &integer, NULL))
		return lql_value_new_int(integer);
	number = g_ascii_strtod(text, &end);
	if (end != text && *end == '\0')
		return lql_value_new_double(number);
	if (g_ascii_strcasecmp(text, "true") == 0)
		return lql_value_new_boolean(TRUE);
	if (g_ascii_strcasecmp(text, "false") == 0)
		return lql_value_new_boolean(FALSE);
	if (strlen(text) == 10 && text[4] == '-' && (day = ticker_day_parse(text, NULL)) != TICKER_DAY_NONE)
		return lql_value_new_timestamp(ticker_day_to_unix_usec(day));
	return lql_value_new_string(text);
}

typedef struct
{
	gchar       *text;
	LqlQuery    *query;
	LqlExecutor *executor;
} RunData;

static void
run_data_free(
	gpointer data
){
	RunData *run;

	run = data;
	g_free(run->text);
	g_clear_pointer(&run->query, lql_query_unref);
	g_clear_object(&run->executor);
	g_free(run);
}

/* an LQL failure as TICKER_ERROR_QUERY, positioned; ours pass through */
static GError *
query_error(
	const gchar *text,
	GError      *error
){
	GError *wrapped;
	g_autofree gchar *message = NULL;

	if (error->domain == TICKER_ERROR || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return error;
	message = lql_error_format(text, error);
	wrapped = g_error_new_literal(TICKER_ERROR, TICKER_ERROR_QUERY, message);
	g_error_free(error);
	return wrapped;
}

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task;
	RunData *run;
	LqlTable *table;
	GError *error;

	task = user_data;
	run = g_task_get_task_data(task);
	error = NULL;
	table = lql_executor_execute_finish(LQL_EXECUTOR(source), result, &error);
	if (table == NULL)
		g_task_return_error(task, query_error(run->text, error));
	else
		g_task_return_pointer(task, table, (GDestroyNotify)lql_table_unref);
	g_object_unref(task);
}

/**
 * ticker_lql_run_async:
 * @context: a context
 * @query: LQL text
 * @params: (nullable): values for the query's $parameters
 * @cancellable: (nullable): a cancellable
 * @callback: called with the result table
 * @user_data: data for @callback
 *
 * Runs a query in the context's LQL environment (libreticker's sources and
 * every LQL built-in). Parameters are bound as values, never pasted into
 * the text.
 */
void
ticker_lql_run_async(
	TickerContext       *context,
	const gchar         *query,
	LqlRecord           *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	RunData *run;
	GTask *task;
	GError *error;

	g_return_if_fail(TICKER_IS_CONTEXT(context));
	g_return_if_fail(query != NULL);

	task = g_task_new(context, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_lql_run_async);
	run = g_new0(RunData, 1);
	run->text = g_strdup(query);
	g_task_set_task_data(task, run, run_data_free);

	error = NULL;
	run->query = lql_environment_prepare(ticker_context_get_lql(context), query, params, &error);
	if (run->query == NULL) {
		g_task_return_error(task, query_error(query, error));
		g_object_unref(task);
		return;
	}
	/* the run owns its executor until it completes */
	run->executor = lql_executor_new();
	lql_executor_execute_async(run->executor, run->query, cancellable, run_done, task);
}

/**
 * ticker_lql_run_finish:
 * @context: a context
 * @result: the result
 * @error: return location for a %TICKER_ERROR_QUERY (or provider) error
 *
 * Returns: (transfer full) (nullable): the result table, with its chart
 *   when the query ended in a chart stage
 */
LqlTable *
ticker_lql_run_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
){
	g_return_val_if_fail(g_task_is_valid(result, context), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
