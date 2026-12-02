/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-derived-fundamentals.c - fundamentals from quotes, prices,
 * reported metrics and the dividend record (see ticker-derived-private.h
 * for each definition).
 *
 * The inputs are gathered one after another through the market service,
 * so each comes from its cache or providers like any other request; a
 * missing input only leaves the metrics that need it out:
 *
 *   quote -> a year of history -> eps_diluted -> shares_outstanding
 *         -> dividends -> derive
 *
 * The dividend statistics are computed here from the history, not through
 * ticker_dividend_stats_fetch_async(): that asks for fundamentals, which
 * would come back here.
 */

#include <math.h>
#include <string.h>

#include "ticker-derived-private.h"

/* ---------------------------------------------------------------------------
 * The computation
 * ------------------------------------------------------------------------- */

/* the point of @series for the period @period ending near @end, or NULL */
static const TickerMetricPoint *
find_period(
	TickerMetricSeries *series,
	const gchar        *period,
	TickerDay           end
){
	guint i;

	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (strcmp(point->fiscal_period, period) == 0 && ABS((gint)(point->period_end - end)) <= 20)
			return point;
	}
	return NULL;
}

gdouble
ticker_metric_trailing_year(
	TickerMetricSeries *series
){
	const TickerMetricPoint *year;
	gdouble total;
	guint i;

	if (series == NULL)
		return NAN;
	/* the latest full year */
	year = NULL;
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (strcmp(point->fiscal_period, "FY") == 0 && (year == NULL || point->period_end > year->period_end))
			year = point;
	}
	if (year == NULL)
		return NAN;
	/* plus each quarter reported since, minus the same quarter a year earlier */
	total = year->value;
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);
		const TickerMetricPoint *before;

		if (point->fiscal_period[0] != 'Q' || point->period_end <= year->period_end)
			continue;
		before = find_period(series, point->fiscal_period, ticker_day_add_years(point->period_end, -1));
		if (before == NULL)
			return year->value;    /* incomplete: the full year is the honest answer */
		total += point->value - before->value;
	}
	return total;
}

/* the latest value of a series (by period end), or NaN */
static gdouble
latest(
	TickerMetricSeries *series
){
	TickerDay end = TICKER_DAY_NONE;
	gdouble value = NAN;
	guint i;

	for (i = 0; series != NULL && i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (end == TICKER_DAY_NONE || point->period_end >= end) {
			end = point->period_end;
			value = point->value;
		}
	}
	return value;
}

TickerFundamentals *
ticker_fundamentals_derive(
	const gchar         *symbol,
	TickerQuote         *quote,
	TickerBarSeries     *year_of_bars,
	TickerMetricSeries  *eps,
	TickerMetricSeries  *shares,
	TickerDividendStats *dividends,
	TickerDay            today
){
	g_autoptr(TickerFundamentals) out = NULL;
	gdouble price;
	gdouble eps_ttm;
	gdouble count;
	gboolean any;
	guint i;

	out = ticker_fundamentals_new(symbol);
	any = FALSE;
	price = quote != NULL ? ticker_decimal_to_double(&quote->price) : NAN;
	if (!(price > 0))
		price = NAN;

	/* earnings */
	eps_ttm = ticker_metric_trailing_year(eps);
	if (isfinite(eps_ttm)) {
		ticker_fundamentals_set(out, TICKER_METRIC_EPS_TTM, eps_ttm);
		any = TRUE;
		if (isfinite(price) && eps_ttm > 0)
			ticker_fundamentals_set(out, TICKER_METRIC_PE_TTM, price / eps_ttm);
	}

	/* size */
	count = latest(shares);
	if (isfinite(count) && count > 0) {
		ticker_fundamentals_set(out, TICKER_METRIC_SHARES_OUTSTANDING, count);
		any = TRUE;
		if (isfinite(price))
			ticker_fundamentals_set(out, TICKER_METRIC_MARKET_CAP, price * count);
	}

	/* dividends */
	if (dividends != NULL && dividends->payments > 0) {
		gdouble rate = ticker_decimal_to_double(&dividends->forward);
		gdouble ttm = ticker_decimal_to_double(&dividends->ttm);

		ticker_fundamentals_set(out, TICKER_METRIC_DIVIDEND_RATE, rate);
		any = TRUE;
		if (isfinite(price))
			ticker_fundamentals_set(out, TICKER_METRIC_DIVIDEND_YIELD, rate / price);
		if (isfinite(eps_ttm) && eps_ttm > 0)
			ticker_fundamentals_set(out, TICKER_METRIC_PAYOUT_RATIO, ttm / eps_ttm);
	}

	/* the year's range */
	if (year_of_bars != NULL && ticker_bar_series_get_n_bars(year_of_bars) > 0) {
		gdouble high = -INFINITY;
		gdouble low = INFINITY;

		for (i = 0; i < ticker_bar_series_get_n_bars(year_of_bars); i++) {
			const TickerBar *bar = ticker_bar_series_get_bar(year_of_bars, i);

			if (bar->day < ticker_day_add_years(today, -1))
				continue;
			high = MAX(high, ticker_decimal_to_double(&bar->high));
			low = MIN(low, ticker_decimal_to_double(&bar->low));
		}
		if (isfinite(high) && isfinite(low)) {
			ticker_fundamentals_set(out, TICKER_METRIC_HIGH_52W, high);
			ticker_fundamentals_set(out, TICKER_METRIC_LOW_52W, low);
			any = TRUE;
		}
	}
	if (!any)
		return NULL;
	out->as_of = today;
	ticker_fundamentals_set_provider(out, "derived");
	return g_steal_pointer(&out);
}

/* ---------------------------------------------------------------------------
 * Gathering the inputs
 * ------------------------------------------------------------------------- */

typedef struct
{
	gchar               *symbol;
	TickerFetchPolicy    policy;
	TickerQuote         *quote;
	TickerBarSeries     *bars;
	TickerMetricSeries  *eps;
	TickerMetricSeries  *shares;
} Inputs;

static void
inputs_free(
	gpointer data
){
	Inputs *inputs = data;

	g_free(inputs->symbol);
	g_clear_pointer(&inputs->quote, ticker_quote_unref);
	g_clear_pointer(&inputs->bars, ticker_bar_series_unref);
	g_clear_pointer(&inputs->eps, ticker_metric_series_unref);
	g_clear_pointer(&inputs->shares, ticker_metric_series_unref);
	g_free(inputs);
}

/* FALSE (and the task completed) when the step was cancelled */
static gboolean
step_ok(
	GTask  *task,
	GError *error
){
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return FALSE;
	}
	g_clear_error(&error);
	return TRUE;
}

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Inputs *inputs = g_task_get_task_data(task);
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(TickerDividendStats) stats = NULL;
	g_autoptr(TickerFundamentals) out = NULL;
	GError *error = NULL;

	dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (!step_ok(task, error))
		return;
	if (dividends != NULL)
		stats = ticker_dividend_stats_compute(inputs->symbol, dividends, ticker_day_today(),
			inputs->quote != NULL ? &inputs->quote->price : NULL, NAN);
	out = ticker_fundamentals_derive(inputs->symbol, inputs->quote, inputs->bars, inputs->eps, inputs->shares,
		stats, ticker_day_today());
	if (out == NULL)
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"nothing is known about %s to work its fundamentals out from", inputs->symbol);
	else
		g_task_return_pointer(task, g_steal_pointer(&out), (GDestroyNotify)ticker_fundamentals_unref);
	g_object_unref(task);
}

static void
shares_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Inputs *inputs = g_task_get_task_data(task);
	GError *error = NULL;

	inputs->shares = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (!step_ok(task, error))
		return;
	ticker_market_service_dividends_async(TICKER_MARKET_SERVICE(source), inputs->symbol, TICKER_DAY_NONE,
		TICKER_DAY_NONE, inputs->policy, g_task_get_cancellable(task), dividends_done, task);
}

static void
eps_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Inputs *inputs = g_task_get_task_data(task);
	GError *error = NULL;

	inputs->eps = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (!step_ok(task, error))
		return;
	ticker_market_service_metric_async(TICKER_MARKET_SERVICE(source), inputs->symbol, "shares_outstanding",
		inputs->policy, g_task_get_cancellable(task), shares_done, task);
}

static void
history_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Inputs *inputs = g_task_get_task_data(task);
	GError *error = NULL;

	inputs->bars = ticker_market_service_history_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (!step_ok(task, error))
		return;
	ticker_market_service_metric_async(TICKER_MARKET_SERVICE(source), inputs->symbol, "eps_diluted",
		inputs->policy, g_task_get_cancellable(task), eps_done, task);
}

static void
quote_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Inputs *inputs = g_task_get_task_data(task);
	g_autoptr(GPtrArray) quotes = NULL;
	GError *error = NULL;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (!step_ok(task, error))
		return;
	if (quotes != NULL && quotes->len > 0)
		inputs->quote = ticker_quote_ref(g_ptr_array_index(quotes, 0));
	ticker_market_service_history_async(TICKER_MARKET_SERVICE(source), inputs->symbol,
		ticker_day_add_years(ticker_day_today(), -1), TICKER_DAY_NONE, inputs->policy,
		g_task_get_cancellable(task), history_done, task);
}

void
ticker_derived_fundamentals_async(
	TickerMarketService *market,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	Inputs *inputs;
	const gchar *symbols[2];

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_derived_fundamentals_async);
	inputs = g_new0(Inputs, 1);
	inputs->symbol = g_strdup(symbol);
	inputs->policy = policy;
	g_task_set_task_data(task, inputs, inputs_free);
	symbols[0] = symbol;
	symbols[1] = NULL;
	ticker_market_service_quotes_async(market, symbols, policy, cancellable, quote_done, task);
}

TickerFundamentals *
ticker_derived_fundamentals_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
