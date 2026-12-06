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
 * @horizon: how many steps ahead (weeks for the price, years otherwise);
 *   0 for 52 weeks or 5 years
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
			"| summarize close = last(close), by: {week = start_of_week(date)}\n"
			"| forecast close, time: week, horizon: %u, method: \"%s\", transform: \"log\", season: \"none\"",
			quoted, horizon > 0 ? horizon : 52, method);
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

/* the field a metric's forecast is in, as ticker_forecast_query() names it */
static const gchar *
forecast_field(
	TickerForecastMetric metric
){
	switch (metric) {
	case TICKER_FORECAST_PRICE:
		return "close";
	case TICKER_FORECAST_DIVIDENDS:
		return "paid";
	case TICKER_FORECAST_EPS:
		return "eps";
	case TICKER_FORECAST_REVENUE:
		return "revenue";
	case TICKER_FORECAST_PE:
		return "pe";
	}
	return "value";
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
 * As ticker_forecast_query(), with the forecast rows' bounds covering
 * @interval percent instead of 95. The bounds are then renamed after
 * the coverage, as LQL names them when it forecasts several levels:
 * FIELD_lower_80 and FIELD_upper_80, FIELD_lower_68_27 for 68.27. The
 * columns say what they cover, and a chart labels the band with it (an
 * unsuffixed FIELD_lower is LQL's 95%). The default keeps FIELD_lower
 * and FIELD_upper.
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
	g_autofree gchar *suffix = NULL;
	gchar level[G_ASCII_DTOSTR_BUF_SIZE];
	const gchar *field;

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
	/* then the bounds take the coverage's name: 68.27 -> FIELD_lower_68_27 */
	suffix = g_strdelimit(g_strdup(level), ".", '_');
	field = forecast_field(metric);
	return g_strdup_printf("%s, level: %s\n| fields_rename %s_lower_%s = %s_lower, %s_upper_%s = %s_upper",
		query, level, field, suffix, field, field, suffix, field);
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
