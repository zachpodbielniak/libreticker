/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dividend-report.c - dividend statistics and calendars for many
 * symbols: one symbol after another, each through the market service.
 *
 *   for each symbol:
 *     dividends (whole history)  -- a failure skips the symbol
 *     [stats]    quote           -- for the yield; a failure is no yield
 *     [stats]    fundamentals    -- the EPS; a failure is no payout ratio
 *     [stats]    metric          -- when fundamentals carry no EPS: the
 *                                   latest full-year diluted EPS reported
 *                                   (SEC EDGAR, keyless)
 *     compute the statistics, or project the calendar
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

typedef struct
{
	GStrv              symbols;
	guint              next;
	gboolean           stats;
	TickerDay          today;
	TickerDay          from;
	TickerDay          to;
	TickerFetchPolicy  policy;
	GPtrArray         *results;    /* TickerDividendStats, or TickerDividend */
	GPtrArray         *failures;   /* gchar* */
	/* the symbol in progress */
	const gchar       *symbol;
	GPtrArray         *dividends;
	TickerDecimal      price;
	gboolean           has_price;
} Report;

static void
report_free(
	gpointer data
){
	Report *report;

	report = data;
	g_strfreev(report->symbols);
	g_ptr_array_unref(report->results);
	g_ptr_array_unref(report->failures);
	g_clear_pointer(&report->dividends, g_ptr_array_unref);
	g_free(report);
}

static void next_symbol(GTask *task);

/* the symbol is complete: compute what was asked */
static void
finish_symbol(
	GTask *task,
	gdouble eps
){
	Report *report;

	report = g_task_get_task_data(task);
	if (report->stats) {
		g_ptr_array_add(report->results, ticker_dividend_stats_compute(report->symbol, report->dividends,
			report->today, report->has_price ? &report->price : NULL, eps));
	} else {
		g_autoptr(GPtrArray) expected = ticker_dividends_project(report->dividends, report->from, report->to);
		guint i;

		for (i = 0; i < expected->len; i++)
			g_ptr_array_add(report->results, ticker_dividend_ref(g_ptr_array_index(expected, i)));
	}
	g_clear_pointer(&report->dividends, g_ptr_array_unref);
	next_symbol(task);
}

/* the latest full-year value of a metric history, or NaN */
static gdouble
latest_full_year(
	TickerMetricSeries *series
){
	gdouble value = NAN;
	TickerDay end = TICKER_DAY_NONE;
	guint i;

	for (i = 0; series != NULL && i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (strcmp(point->fiscal_period, "FY") == 0 && (end == TICKER_DAY_NONE || point->period_end > end)) {
			end = point->period_end;
			value = point->value;
		}
	}
	return value;
}

static void
eps_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerMetricSeries) series = NULL;
	GTask *task = user_data;
	GError *error = NULL;

	series = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (series == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_clear_error(&error);
	finish_symbol(task, latest_full_year(series));
}

static void
fundamentals_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerFundamentals) fundamentals = NULL;
	GTask *task = user_data;
	GError *error = NULL;
	gdouble eps;

	fundamentals = ticker_market_service_fundamentals_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (fundamentals == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_clear_error(&error);
	if (fundamentals == NULL || !ticker_fundamentals_get(fundamentals, TICKER_METRIC_EPS_TTM, &eps)) {
		Report *report = g_task_get_task_data(task);

		ticker_market_service_metric_async(TICKER_MARKET_SERVICE(source), report->symbol, "eps_diluted",
			report->policy, g_task_get_cancellable(task), eps_done, task);
		return;
	}
	finish_symbol(task, eps);
}

static void
quote_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) failures = NULL;
	GTask *task = user_data;
	GError *error = NULL;
	Report *report;

	report = g_task_get_task_data(task);
	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (quotes == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_clear_error(&error);
	if (quotes != NULL && quotes->len > 0) {
		report->price = ((TickerQuote *)g_ptr_array_index(quotes, 0))->price;
		report->has_price = TRUE;
	}
	ticker_market_service_fundamentals_async(TICKER_MARKET_SERVICE(source), report->symbol, report->policy,
		g_task_get_cancellable(task), fundamentals_done, task);
}

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	GError *error = NULL;
	Report *report;
	const gchar *symbols[2];

	report = g_task_get_task_data(task);
	report->dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (report->dividends == NULL) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_task_return_error(task, error);
			g_object_unref(task);
			return;
		}
		g_ptr_array_add(report->failures, g_strdup(error->message));
		g_error_free(error);
		next_symbol(task);
		return;
	}
	if (!report->stats) {
		finish_symbol(task, NAN);
		return;
	}
	report->has_price = FALSE;
	symbols[0] = report->symbol;
	symbols[1] = NULL;
	ticker_market_service_quotes_async(TICKER_MARKET_SERVICE(source), symbols, report->policy,
		g_task_get_cancellable(task), quote_done, task);
}

static void
next_symbol(
	GTask *task
){
	Report *report;

	report = g_task_get_task_data(task);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	if (report->symbols[report->next] == NULL) {
		if (!report->stats)
			g_ptr_array_sort_values(report->results, (GCompareFunc)ticker_dividend_compare);
		g_task_return_pointer(task, g_ptr_array_ref(report->results), (GDestroyNotify)g_ptr_array_unref);
		g_object_unref(task);
		return;
	}
	report->symbol = report->symbols[report->next++];
	ticker_market_service_dividends_async(g_task_get_source_object(task), report->symbol, TICKER_DAY_NONE,
		TICKER_DAY_NONE, report->policy, g_task_get_cancellable(task), dividends_done, task);
}

static void
start(
	TickerMarketService *market,
	const gchar * const *symbols,
	gboolean             stats,
	TickerDay            today,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data,
	gpointer             tag
){
	GTask *task;
	Report *report;
	guint i;

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, tag);
	report = g_new0(Report, 1);
	report->stats = stats;
	report->today = today != TICKER_DAY_NONE ? today : ticker_day_today();
	report->from = from;
	report->to = to;
	report->policy = policy;
	report->results = g_ptr_array_new_with_free_func(stats ? (GDestroyNotify)ticker_dividend_stats_unref :
		(GDestroyNotify)ticker_dividend_unref);
	report->failures = g_ptr_array_new_with_free_func(g_free);
	/* normalised and without duplicates, in the order given */
	{
		GStrvBuilder *builder = g_strv_builder_new();
		g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

		for (i = 0; symbols != NULL && symbols[i] != NULL; i++) {
			gchar *symbol = ticker_symbol_normalize(symbols[i]);

			if (g_hash_table_contains(seen, symbol)) {
				g_free(symbol);
				continue;
			}
			g_strv_builder_add(builder, symbol);
			g_hash_table_add(seen, symbol);
		}
		report->symbols = g_strv_builder_end(builder);
		g_strv_builder_unref(builder);
	}
	g_task_set_task_data(task, report, report_free);
	next_symbol(task);
}

static GPtrArray *
finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
){
	Report *report;

	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	report = g_task_get_task_data(G_TASK(result));
	if (failures != NULL) {
		GStrvBuilder *builder = g_strv_builder_new();
		guint i;

		for (i = 0; i < report->failures->len; i++)
			g_strv_builder_add(builder, g_ptr_array_index(report->failures, i));
		*failures = g_strv_builder_end(builder);
		g_strv_builder_unref(builder);
	}
	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_dividend_stats_fetch_async:
 * @market: the market service
 * @symbols: (array zero-terminated=1): the symbols
 * @today: the reference day, or %TICKER_DAY_NONE for today
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called with the statistics
 * @user_data: data for @callback
 *
 * Reads each symbol's dividend statistics.
 */
void
ticker_dividend_stats_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            today,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));

	start(market, symbols, TRUE, today, TICKER_DAY_NONE, TICKER_DAY_NONE, policy, cancellable, callback,
		user_data, ticker_dividend_stats_fetch_async);
}

/**
 * ticker_dividend_stats_fetch_finish:
 * @market: the market service
 * @result: the result
 * @failures: (out) (optional) (transfer full): why symbols were left out
 * @error: return location for an error (only cancellation fails it)
 *
 * Returns: (transfer full) (element-type TickerDividendStats): the
 *   statistics, in the order the symbols were given
 */
GPtrArray *
ticker_dividend_stats_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
){
	return finish(market, result, failures, error);
}

/**
 * ticker_dividend_calendar_fetch_async:
 * @market: the market service
 * @symbols: (array zero-terminated=1): the symbols
 * @from: the first ex-day wanted
 * @to: the last ex-day wanted
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called with the payments
 * @user_data: data for @callback
 *
 * Reads the payments, known and projected, with ex-days between @from and
 * @to (see ticker_dividends_project()).
 */
void
ticker_dividend_calendar_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));

	start(market, symbols, FALSE, TICKER_DAY_NONE, from, to, policy, cancellable, callback, user_data,
		ticker_dividend_calendar_fetch_async);
}

/**
 * ticker_dividend_calendar_fetch_finish:
 * @market: the market service
 * @result: the result
 * @failures: (out) (optional) (transfer full): why symbols were left out
 * @error: return location for an error (only cancellation fails it)
 *
 * Returns: (transfer full) (element-type TickerDividend): the payments in
 *   ex-day order; projected ones have the provider "projected"
 */
GPtrArray *
ticker_dividend_calendar_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
){
	return finish(market, result, failures, error);
}
