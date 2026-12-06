/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-strategy.c - strategies, backtests, projections,
 * comparisons and forecasts.
 *
 * What these commands show comes from the LQL sources (strategies,
 * backtest, strategy_compare, projection) and from forecast queries
 * (ticker-forecast.c), so a command and a query give the same columns;
 * --show-query prints the query a command runs, to copy into a widget.
 */

#include <math.h>
#include <string.h>

#include "ticker-commands-private.h"

/* ---------------------------------------------------------------------------
 * Running a query
 * ------------------------------------------------------------------------- */

static void
shown(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(LqlTable) table = NULL;
	GError *error = NULL;

	table = ticker_lql_run_finish(TICKER_CONTEXT(source), result, &error);
	if (table == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* answers with @query's table, or with the query itself (--show-query) */
static void
run_query(
	TickerCommandInvocation *invocation,
	const gchar             *query,
	LqlRecord               *params
){
	if (ticker_command_invocation_get_boolean(invocation, "show_query")) {
		g_autoptr(GString) text = g_string_new(query);
		guint i;

		/* the parameters as the query would be written with them */
		for (i = 0; params != NULL && i < lql_record_get_n_fields(params); i++) {
			g_autofree gchar *needle = g_strdup_printf("$%s", lql_record_get_field_name(params, i));
			g_autofree gchar *json = lql_value_to_json(lql_record_get_field_value(params, i));

			g_string_replace(text, needle, json, 0);
		}
		ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(text->str));
		return;
	}
	ticker_lql_run_async(ticker_command_invocation_get_context(invocation), query, params,
		ticker_command_invocation_get_cancellable(invocation), shown, g_object_ref(invocation));
}

/* the strategies named, as a list value */
static LqlValue *
names_value(
	const gchar * const *names
){
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	guint i;

	for (i = 0; names[i] != NULL; i++)
		g_ptr_array_add(items, lql_value_new_string(names[i]));
	/* the array value references the items; ours are let go with the array */
	return lql_value_new_array(items);
}

/* an optional number (a decimal-string parameter): NAN when not given */
static gdouble
number_arg(
	TickerCommandInvocation *invocation,
	const gchar             *name
){
	TickerDecimal value;

	if (!ticker_command_invocation_get_decimal(invocation, name, &value))
		return NAN;
	return ticker_decimal_to_double(&value);
}

/* ", name: $name" for each window and money option given */
static void
add_options(
	TickerCommandInvocation *invocation,
	GString                 *query,
	LqlRecord               *params,
	const gchar * const     *texts,
	const gchar * const     *numbers
){
	guint i;

	for (i = 0; texts != NULL && texts[i] != NULL; i++) {
		const gchar *value = ticker_command_invocation_get_string(invocation, texts[i]);

		if (value == NULL)
			continue;
		g_string_append_printf(query, ", %s: $%s", texts[i], texts[i]);
		lql_record_take(params, texts[i], lql_value_new_string(value));
	}
	for (i = 0; numbers != NULL && numbers[i] != NULL; i++) {
		gdouble value = number_arg(invocation, numbers[i]);

		if (isnan(value))
			continue;
		g_string_append_printf(query, ", %s: $%s", numbers[i], numbers[i]);
		lql_record_take(params, numbers[i], lql_value_new_double(value));
	}
}

/* ---------------------------------------------------------------------------
 * Strategies
 * ------------------------------------------------------------------------- */

static void
strategy_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	run_query(invocation, "strategies | fields strategy, label, sleeves, rebalance, drip, initial, monthly, builtin",
		NULL);
}

static void
strategy_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerStrategy) strategy = NULL;
	g_autofree gchar *yaml = NULL;
	GError *error = NULL;

	(void)user_data;
	strategy = ticker_context_find_strategy(ticker_command_invocation_get_context(invocation),
		ticker_command_invocation_get_string(invocation, "strategy"), &error);
	if (strategy == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	yaml = ticker_strategy_to_yaml(strategy);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(yaml));
}

static void
strategy_backtest_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	static const gchar * const texts[] = { "from", "to", NULL };
	static const gchar * const numbers[] = { "initial", "monthly", NULL };
	g_autoptr(GString) query = NULL;
	g_autoptr(LqlRecord) params = lql_record_new();
	gboolean months = ticker_command_invocation_get_boolean(invocation, "months");

	(void)user_data;
	query = g_string_new(months ? "backtest $strategies" : "strategy_compare $strategies");
	lql_record_take(params, "strategies", names_value(ticker_command_invocation_get_strv(invocation, "strategies")));
	add_options(invocation, query, params, texts, numbers);
	g_string_append(query, months ? " | fields strategy, date, value, invested, income, cash, return_pct" :
		" | fields strategy, from, to, final_value, invested, cagr, volatility, max_drawdown, income_total, "
		"income_last_year, income_yield, issues");
	run_query(invocation, query->str, params);
}

static void
strategy_compare_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	static const gchar * const texts[] = { "from", "to", NULL };
	static const gchar * const numbers[] = { "initial", "monthly", "target_income", "years", NULL };
	g_autoptr(GString) query = g_string_new("strategy_compare $strategies");
	g_autoptr(LqlRecord) params = lql_record_new();

	(void)user_data;
	lql_record_take(params, "strategies", names_value(ticker_command_invocation_get_strv(invocation, "strategies")));
	add_options(invocation, query, params, texts, numbers);
	g_string_append(query, " | sort cagr DESC");
	run_query(invocation, query->str, params);
}

static void
strategy_project_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	static const gchar * const texts[] = { "from", NULL };
	static const gchar * const numbers[] = { "years", "paths", "seed", "start", "monthly", NULL };
	g_autoptr(GString) query = g_string_new("projection $strategy");
	g_autoptr(LqlRecord) params = lql_record_new();

	(void)user_data;
	lql_record_take(params, "strategy", lql_value_new_string(ticker_command_invocation_get_string(invocation,
		"strategy")));
	add_options(invocation, query, params, texts, numbers);
	g_string_append(query, " | fields year, value_p10, value_p50, value_p90, income_p10, income_p50, income_p90, "
		"invested, depleted");
	run_query(invocation, query->str, params);
}

/* a --sleeve: "NAME=WEIGHT:SELECTOR" with "@HOLD,HOLD" after the selector
 * for what a backtest buys */
static gboolean
parse_sleeve(
	const gchar     *text,
	TickerStrategy  *strategy,
	GError         **error
){
	const gchar *equals = strchr(text, '=');
	const gchar *colon = equals != NULL ? strchr(equals, ':') : NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *weight_text = NULL;
	g_autofree gchar *selector = NULL;
	g_auto(GStrv) holds = NULL;
	gchar *at;
	gchar *end;
	gdouble weight;

	if (equals == NULL || colon == NULL || equals == text) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"--sleeve takes NAME=WEIGHT:SELECTOR[@HOLD,...], e.g. \"Funds=30%%:tag:etf@SCHD,VIG\", not '%s'", text);
		return FALSE;
	}
	name = g_strstrip(g_strndup(text, (gsize)(equals - text)));
	weight_text = g_strstrip(g_strndup(equals + 1, (gsize)(colon - equals - 1)));
	weight = g_ascii_strtod(weight_text, &end);
	if (end == weight_text || (*end != '\0' && g_strcmp0(end, "%") != 0) || !isfinite(weight) || weight < 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "--sleeve %s: '%s' is not a weight", name,
			weight_text);
		return FALSE;
	}
	if (*end == '%' || weight > 1)
		weight /= 100;
	selector = g_strdup(colon + 1);
	at = strchr(selector, '@');
	if (at != NULL) {
		*at = '\0';
		holds = g_strsplit(at + 1, ",", -1);
	}
	ticker_strategy_add_sleeve(strategy, name, weight, g_strstrip(selector), (const gchar * const *)holds);
	return TRUE;
}

static void
strategy_save_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	const gchar *name = ticker_command_invocation_get_string(invocation, "strategy");
	const gchar *from = ticker_command_invocation_get_string(invocation, "from");
	const gchar * const *sleeves = ticker_command_invocation_get_strv(invocation, "sleeve");
	const gchar *text;
	g_autoptr(TickerStrategy) base = NULL;
	g_autoptr(TickerStrategy) strategy = NULL;
	g_autofree gchar *yaml = NULL;
	gchar *path;
	gboolean replace;
	gdouble number;
	gint rebalance;
	GError *error = NULL;
	guint i;

	(void)user_data;
	/* the starting point: --from, else the strategy of that name, else nothing */
	base = ticker_context_find_strategy(context, from != NULL ? from : name, NULL);
	if (from != NULL && base == NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND, "there is no strategy '%s'",
			from);
		return;
	}
	replace = ticker_command_invocation_get_boolean(invocation, "replace") ||
		(from == NULL && base != NULL && !base->builtin);
	if (base != NULL) {
		yaml = ticker_strategy_to_yaml(base);
		strategy = ticker_strategy_new_from_yaml(yaml, base->origin, &error);
		if (strategy == NULL) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
		g_free(strategy->name);
		strategy->name = g_strdup(name);
		strategy->builtin = FALSE;
	} else {
		if (sleeves[0] == NULL) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"a new strategy needs its sleeves: --sleeve NAME=WEIGHT:SELECTOR (repeatable)");
			return;
		}
		strategy = ticker_strategy_new(name);
	}

	/* what the arguments change */
	if (sleeves[0] != NULL) {
		g_ptr_array_set_size(strategy->targets, 0);
		g_ptr_array_set_size(strategy->holds, 0);
		for (i = 0; sleeves[i] != NULL; i++)
			if (!parse_sleeve(sleeves[i], strategy, &error)) {
				ticker_command_invocation_return_error(invocation, error);
				return;
			}
	}
	if ((text = ticker_command_invocation_get_string(invocation, "label")) != NULL) {
		g_free(strategy->label);
		strategy->label = *text != '\0' ? g_strdup(text) : NULL;
	}
	if ((text = ticker_command_invocation_get_string(invocation, "rebalance")) != NULL) {
		if (!ticker_enum_from_nick(TICKER_TYPE_REBALANCE, text, &rebalance)) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--rebalance is never, monthly, quarterly, annual or band, not '%s'", text);
			return;
		}
		strategy->rebalance = rebalance;
	}
	if (!isnan(number = number_arg(invocation, "band")))
		strategy->band = number;
	if ((text = ticker_command_invocation_get_string(invocation, "drip")) != NULL)
		strategy->drip = g_ascii_strcasecmp(text, "yes") == 0 || g_ascii_strcasecmp(text, "true") == 0;
	if (!isnan(number = number_arg(invocation, "initial")))
		strategy->initial = number;
	if (!isnan(number = number_arg(invocation, "monthly")))
		strategy->monthly = number;
	if (!isnan(number = number_arg(invocation, "cash_yield")))
		strategy->cash_yield = number > 1 ? number / 100 : number;

	path = ticker_context_save_strategy(context, strategy, replace, &error);
	if (path == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(path));
	g_free(path);
}

static void
strategy_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "strategy");
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!ticker_context_delete_strategy(ticker_command_invocation_get_context(invocation), name, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("set the strategy '%s' aside (its file now ends in .deleted)", name);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* ---------------------------------------------------------------------------
 * Forecasts
 * ------------------------------------------------------------------------- */

/*
 * forecast_chart_stage:
 * The chart stage that ends a forecast's query: the time field on x, the
 * forecast field on y (the forecast stage's interval and its _kind field
 * are found by the chart stage itself). With it the result carries a
 * chart, so `--format png` and every client can draw it; its rows are
 * the same.
 */
static const gchar *
forecast_chart_stage(
	TickerForecastMetric metric
){
	switch (metric) {
	case TICKER_FORECAST_PRICE:
		return "\n| chart x: week, y: close, y_label: \"price\"";
	case TICKER_FORECAST_DIVIDENDS:
		return "\n| chart x: year, y: paid, y_label: \"dividends a year\"";
	case TICKER_FORECAST_EPS:
		return "\n| chart x: year, y: eps, y_label: \"EPS\"";
	case TICKER_FORECAST_REVENUE:
		return "\n| chart x: year, y: revenue, y_label: \"revenue\"";
	case TICKER_FORECAST_PE:
		return "\n| chart x: year, y: pe, y_label: \"P/E\"";
	}
	return "";
}

static void
forecast_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autofree gchar *query = NULL;
	g_autofree gchar *charted = NULL;
	TickerForecastMetric metric;
	const gchar *text;
	GError *error = NULL;
	gdouble interval;

	(void)user_data;
	metric = (TickerForecastMetric)ticker_command_invocation_get_enum(invocation, "metric");
	interval = 0;
	text = ticker_command_invocation_get_string(invocation, "interval");
	if (text != NULL && !ticker_forecast_parse_interval(text, &interval, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	query = ticker_forecast_query_with_interval(metric,
		ticker_command_invocation_get_string(invocation, "symbol"),
		(guint)ticker_command_invocation_get_int(invocation, "horizon"),
		ticker_command_invocation_get_string(invocation, "method"), interval, &error);
	if (query == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	charted = g_strconcat(query, forecast_chart_stage(metric), NULL);
	run_query(invocation, charted, NULL);
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

static void
add_show_query(
	TickerCommand *command
){
	ticker_command_add_boolean(command, "show_query", "Print the LQL query instead of running it", FALSE);
}

static void
add_window(
	TickerCommand *command
){
	ticker_command_add_string(command, "from", "The first day (default: when every sleeve can buy)",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "to", "The last day (default: the last price)", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
}

static void
add_money(
	TickerCommand *command
){
	ticker_command_add_string(command, "initial", "What goes in at the start (default: the strategy's)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "monthly", "What goes in every month, negative comes out (default: the "
		"strategy's)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
}

void
ticker_commands_register_strategy(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags reads = TICKER_COMMAND_FLAG_READ_ONLY;
	TickerCommandFlags runs = TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK |
		TICKER_COMMAND_FLAG_LONG_RUNNING;

	command = ticker_command_new("strategy.list", "List the strategies", reads, strategy_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every strategy -- data/strategies and ~/.config/libreticker/strategies -- with its sleeves, rebalancing, "
		"reinvestment and money in.");
	add_show_query(command);
	ticker_command_add_example(command, "libreticker strategy list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.show", "Show a strategy", reads, strategy_show_run, NULL, NULL);
	ticker_command_set_description(command, "Prints a strategy as its YAML file, to copy and change.");
	ticker_command_add_string(command, "strategy", "The strategy", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker strategy show 30-30-30-10");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.backtest", "Replay strategies over history", runs, strategy_backtest_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Replays strategies month by month over real prices, dividends and splits: shares bought at month-end "
		"closes, dividends reinvested or kept as cash, cash earning its yield, contributions, rebalancing. Shows "
		"each strategy's final value, growth a year (time-weighted), volatility, deepest drawdown and income; "
		"--months shows every month instead.");
	ticker_command_add_strv(command, "strategies", "The strategies", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	add_window(command);
	add_money(command);
	ticker_command_add_boolean(command, "months", "Every month instead of the summary", FALSE);
	add_show_query(command);
	ticker_command_add_example(command, "libreticker strategy backtest 30-30-30-10 sp500 --from -10y");
	ticker_command_add_example(command, "libreticker strategy backtest dividend-core --months --monthly 1000");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.compare", "Compare strategies", runs, strategy_compare_run, NULL, NULL);
	ticker_command_set_description(command,
		"Strategies side by side over the same window: growth, volatility, drawdown, income and its yield. With "
		"--target-income, how many years until a Monte Carlo projection's median income reaches it "
		"(years_to_target) and until nine paths in ten do (years_to_target_p10). A strategy that cannot run "
		"is shown with the reason.");
	ticker_command_add_strv(command, "strategies", "The strategies", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	add_window(command);
	add_money(command);
	ticker_command_add_string(command, "target_income", "A yearly income to reach", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "years", "How far to project (default 30)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	add_show_query(command);
	ticker_command_add_example(command, "libreticker strategy compare 30-30-30-10 dividend-core sp500 --from -15y");
	ticker_command_add_example(command,
		"libreticker strategy compare 30-30-30-10 sp500 --monthly 2000 --target-income 40000");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.project", "Project a strategy forward", runs, strategy_project_run, NULL,
		NULL);
	ticker_command_set_description(command,
		"A Monte Carlo projection: paths drawn from the strategy's own monthly returns over its backtest, with "
		"contributions; each year's 10th, 50th and 90th percentile of value and income, what was put in, and "
		"the share of paths that ran out. The same seed gives the same projection.");
	ticker_command_add_string(command, "strategy", "The strategy", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "from", "The backtest drawn from starts here", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "years", "How many years (default 30)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "paths", "How many paths (default 1000)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "seed", "The random seed (default 42)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "start", "What the paths start with (default: the strategy's initial)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "monthly", "What goes in every month (default: the strategy's)", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	add_show_query(command);
	ticker_command_add_example(command, "libreticker strategy project 30-30-30-10 --years 20 --monthly 1500");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.save", "Save a strategy of your own", TICKER_COMMAND_FLAG_MUTATES,
		strategy_save_run, NULL, NULL);
	ticker_command_set_description(command,
		"Saves a strategy in ~/.config/libreticker/strategies: a new one (--sleeve, repeatable), a copy of "
		"another (--from), or your own changed (what is not given stays). A sleeve is NAME=WEIGHT:SELECTOR, "
		"optionally @HOLD,HOLD for what a backtest buys. Saving over a built-in needs --replace.");
	ticker_command_add_string(command, "strategy", "Its name", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "from", "Start from this strategy", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_strv(command, "sleeve", "A sleeve (repeatable; replaces them)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_string(command, "label", "A one-line description", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "rebalance", "never, monthly, quarterly, annual or band",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "band", "Drift allowed before a band rebalance, percent points", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "drip", "Reinvest dividends: yes or no", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	add_money(command);
	ticker_command_add_string(command, "cash_yield", "What cash earns a year, percent", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_boolean(command, "replace", "Replace a strategy of that name", FALSE);
	ticker_command_add_example(command, "libreticker strategy save mine --sleeve \"Growers=60%:tag:dividend_grower"
		"@KO,PEP,JNJ\" --sleeve \"Funds=40%:symbols:SCHD,VIG\" --monthly 1000");
	ticker_command_add_example(command, "libreticker strategy save bridge --from 30-30-30-10 --monthly 2000");
	ticker_commands_add(registry, command);

	command = ticker_command_new("strategy.delete", "Delete a strategy of your own",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, strategy_delete_run, NULL, NULL);
	ticker_command_set_description(command,
		"Sets your strategy's file aside (renamed to .yaml.deleted). Built-in strategies cannot be deleted.");
	ticker_command_add_string(command, "strategy", "The strategy", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker --yes strategy delete mine");
	ticker_commands_add(registry, command);

	command = ticker_command_new("forecast.run", "Forecast a metric of a security", runs, forecast_run, NULL, NULL);
	ticker_command_set_description(command,
		"Continues a security's history with LQL's forecast command: the price (weekly, horizon in weeks), "
		"dividends per share, EPS, revenue or P/E (yearly, horizon in years). The model is chosen on held-out "
		"data unless --method names one; forecast rows carry an interval (_lower, _upper) of the coverage --interval asks for: 95% by default, or e.g. 80, 1sd (68.27%), 2sd (95.45%), 3sd (99.73%). The price, dividends and P/E are forecast on a log scale, so they and their intervals stay above zero. --show-query "
		"prints the query to put in a widget of your own.");
	ticker_command_add_string(command, "symbol", "The security", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_enum(command, "metric", "price, dividends, eps, revenue or pe", TICKER_PARAM_FLAG_NONE,
		TICKER_TYPE_FORECAST_METRIC, TICKER_FORECAST_PRICE);
	ticker_command_add_int(command, "horizon", "Steps ahead (0: 52 weeks, or 5 years)", TICKER_PARAM_FLAG_NONE, 0,
		120, 0);
	ticker_command_add_string(command, "method", "auto, ets, arima, holt_winters, holt, holt_damped, ses, linear, "
		"drift, naive or mean", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, "auto");
	ticker_command_add_string(command, "interval", "The interval's coverage: a percentage (80, 95.45), or 1sd, 2sd, 3sd",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, "95");
	add_show_query(command);
	ticker_command_add_example(command, "libreticker forecast run KO --metric dividends");
	ticker_command_add_example(command, "libreticker forecast run VICI --interval 1sd");
	ticker_command_add_example(command, "libreticker forecast run SCHD --horizon 104 --method ets");
	ticker_command_add_example(command, "libreticker forecast run KO --metric pe --show-query");
	ticker_commands_add(registry, command);
}
