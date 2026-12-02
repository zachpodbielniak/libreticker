/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-forecast.c - forecast queries (see ticker-forecast.h).
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerForecastMetric, ticker_forecast_metric,
	G_DEFINE_ENUM_VALUE(TICKER_FORECAST_PRICE, "price"),
	G_DEFINE_ENUM_VALUE(TICKER_FORECAST_DIVIDENDS, "dividends"),
	G_DEFINE_ENUM_VALUE(TICKER_FORECAST_EPS, "eps"),
	G_DEFINE_ENUM_VALUE(TICKER_FORECAST_REVENUE, "revenue"),
	G_DEFINE_ENUM_VALUE(TICKER_FORECAST_PE, "pe"))

static const gchar * const methods[] = {
	"auto", "ets", "arima", "holt_winters", "holt", "holt_damped", "ses", "linear", "drift", "naive", "mean", NULL
};

/**
 * ticker_forecast_query:
 * @metric: what to forecast
 * @symbol: the security
 * @horizon: how many steps ahead (months for the price, years otherwise);
 *   0 for 12 months or 5 years
 * @method: (nullable): the model (auto, ets, arima, holt_winters, holt,
 *   holt_damped, ses, linear, drift, naive, mean); %NULL for auto
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * The LQL that forecasts @metric: the actual rows, then the forecast ones
 * with the field's _lower and _upper 95% bounds, _method and _kind. The
 * price, dividends and P/E are forecast on a log scale, so neither they nor
 * their bounds go below zero; EPS and revenue can.
 *
 * Returns: (transfer full) (nullable): the query
 */
gchar *
ticker_forecast_query(
	TickerForecastMetric   metric,
	const gchar           *symbol,
	guint                  horizon,
	const gchar           *method,
	GError               **error
){
	g_autofree gchar *normal = NULL;
	g_autofree gchar *quoted = NULL;
	g_autoptr(LqlValue) value = NULL;

	if (symbol == NULL || !ticker_symbol_is_valid((normal = ticker_symbol_normalize(symbol)))) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s' is not a symbol",
			symbol != NULL ? symbol : "");
		return NULL;
	}
	if (method == NULL)
		method = "auto";
	if (!g_strv_contains(methods, method)) {
		g_autofree gchar *known = g_strjoinv(", ", (gchar **)methods);

		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s' is not a method: %s", method, known);
		return NULL;
	}
	if (horizon > 120) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a horizon is 120 steps at most");
		return NULL;
	}
	value = lql_value_new_string(normal);
	quoted = lql_value_to_json(value);

	switch (metric) {
	case TICKER_FORECAST_PRICE:
		return g_strdup_printf(
			"history %s, from: \"-5y\"\n"
			"| summarize close = last(close), by: {month = start_of_month(date)}\n"
			"| forecast close, time: month, horizon: %u, method: \"%s\", transform: \"log\", season: \"none\"",
			quoted, horizon > 0 ? horizon : 12, method);
	case TICKER_FORECAST_DIVIDENDS:
		return g_strdup_printf(
			"dividends %s\n"
			"| filter kind == \"regular\" and year(ex_date) < year(now())\n"
			"| summarize paid = sum(adjusted), by: {year = year(ex_date)}\n"
			"| forecast paid, time: year, horizon: %u, method: \"%s\", transform: \"log\", season: \"none\"",
			quoted, horizon > 0 ? horizon : 5, method);
	case TICKER_FORECAST_EPS:
	case TICKER_FORECAST_REVENUE:
		return g_strdup_printf(
			"metrics %s, metric: \"%s\"\n"
			"| filter period == \"FY\"\n"
			"| summarize %s = last(value), by: {year = fiscal_year}\n"
			"| forecast %s, time: year, horizon: %u, method: \"%s\", season: \"none\"",
			quoted, metric == TICKER_FORECAST_EPS ? "eps_diluted" : "revenue",
			metric == TICKER_FORECAST_EPS ? "eps" : "revenue", metric == TICKER_FORECAST_EPS ? "eps" : "revenue",
			horizon > 0 ? horizon : 5, method);
	case TICKER_FORECAST_PE:
		return g_strdup_printf(
			"history %s\n"
			"| summarize close = last(close), by: {year = year(date)}\n"
			"| lookup (metrics %s, metric: \"eps_diluted\" | filter period == \"FY\"\n"
			"         | fields year = fiscal_year, eps = value), on: year, prefix: \"\"\n"
			"| filter is_not_null(eps) and eps > 0\n"
			"| fields year, pe = close / eps\n"
			"| forecast pe, time: year, horizon: %u, method: \"%s\", transform: \"log\", season: \"none\"",
			quoted, quoted, horizon > 0 ? horizon : 5, method);
	}
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "not a forecast metric");
	return NULL;
}

static void
forecast_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	GError *error = NULL;
	LqlTable *table;

	table = ticker_lql_run_finish(TICKER_CONTEXT(source), result, &error);
	if (table == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, table, (GDestroyNotify)lql_table_unref);
}

/**
 * ticker_forecast_async:
 * @context: a context
 * @metric: what to forecast
 * @symbol: the security
 * @horizon: steps ahead, or 0 (see ticker_forecast_query())
 * @method: (nullable): the model, or %NULL for auto
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Runs the forecast query of @metric for @symbol.
 */
void
ticker_forecast_async(
	TickerContext        *context,
	TickerForecastMetric  metric,
	const gchar          *symbol,
	guint                 horizon,
	const gchar          *method,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
){
	g_autoptr(GTask) task = NULL;
	g_autofree gchar *query = NULL;
	GError *error = NULL;

	g_return_if_fail(TICKER_IS_CONTEXT(context));

	task = g_task_new(context, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_forecast_async);
	query = ticker_forecast_query(metric, symbol, horizon, method, &error);
	if (query == NULL) {
		g_task_return_error(task, error);
		return;
	}
	ticker_lql_run_async(context, query, NULL, cancellable, forecast_done, g_steal_pointer(&task));
}

/**
 * ticker_forecast_finish:
 * @context: a context
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the actual and forecast rows
 */
LqlTable *
ticker_forecast_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
){
	g_return_val_if_fail(g_task_is_valid(result, context), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
