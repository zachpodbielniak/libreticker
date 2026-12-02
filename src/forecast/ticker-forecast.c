/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-forecast.c - forecast queries (see ticker-forecast.h).
 */

#include <math.h>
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
 * ticker_forecast_parse_interval:
 * @text: a coverage: a percentage ("80", "95.45", "95%"), a fraction
 *   ("0.8"), or a number of standard deviations ("1sd", "2sd", "3sd")
 * @interval: (out): the coverage in percent (68.27 for "1sd")
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Reads the interval a forecast should carry. One, two and three standard
 * deviations of a normal distribution cover 68.27%, 95.45% and 99.73%.
 *
 * Returns: %TRUE when @text is a coverage between 0 and 100 (exclusive)
 */
gboolean
ticker_forecast_parse_interval(
	const gchar  *text,
	gdouble      *interval,
	GError      **error
){
	static const struct {
		const gchar *name;
		gdouble      percent;
	} deviations[] = {
		{ "1sd", 68.27 }, { "2sd", 95.45 }, { "3sd", 99.73 },
	};
	g_autofree gchar *trimmed = NULL;
	gchar *end;
	gdouble value;
	guint i;

	g_return_val_if_fail(interval != NULL, FALSE);

	trimmed = g_ascii_strdown(text != NULL ? text : "", -1);
	g_strstrip(trimmed);
	for (i = 0; i < G_N_ELEMENTS(deviations); i++)
		if (strcmp(trimmed, deviations[i].name) == 0) {
			*interval = deviations[i].percent;
			return TRUE;
		}
	if (g_str_has_suffix(trimmed, "%"))
		trimmed[strlen(trimmed) - 1] = '\0';
	value = g_ascii_strtod(trimmed, &end);
	if (*trimmed == '\0' || *end != '\0' || !isfinite(value) || value <= 0 || value >= 100 || value == 1) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not an interval: a coverage such as 80 or 95.45 (percent), 0.8, or 1sd, 2sd, 3sd",
			text != NULL ? text : "");
		return FALSE;
	}
	/* a fraction is a coverage too: 0.8 is 80% */
	*interval = value < 1 ? value * 100 : value;
	return TRUE;
}

/**
 * ticker_forecast_query_with_interval:
 * @metric: what to forecast
 * @symbol: the security
 * @horizon: steps ahead, or 0 (see ticker_forecast_query())
 * @method: (nullable): the model, or %NULL for auto
 * @interval: the interval's coverage in percent (between 0 and 100); 0 or 95
 *   for LQL's default, 95
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * As ticker_forecast_query(), with the forecast rows' _lower and _upper
 * bounds covering @interval percent instead of 95.
 *
 * Returns: (transfer full) (nullable): the query
 */
gchar *
ticker_forecast_query_with_interval(
	TickerForecastMetric   metric,
	const gchar           *symbol,
	guint                  horizon,
	const gchar           *method,
	gdouble                interval,
	GError               **error
){
	g_autofree gchar *query = NULL;
	gchar level[G_ASCII_DTOSTR_BUF_SIZE];

	if (interval != 0 && (!isfinite(interval) || interval <= 0 || interval >= 100)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"an interval is a coverage between 0 and 100 percent, not %g", interval);
		return NULL;
	}
	query = ticker_forecast_query(metric, symbol, horizon, method, error);
	/* 95 is LQL's own default: the query stays as ticker_forecast_query() writes it */
	if (query == NULL || interval == 0 || interval == 95)
		return g_steal_pointer(&query);
	/* the forecast stage ends every query: the level goes on its end */
	g_ascii_formatd(level, sizeof level, "%.10g", interval);
	return g_strdup_printf("%s, level: %s", query, level);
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
