/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-dashboards.c - libreticker's LQL sources, themes, widgets and
 * dashboards: every built-in widget runs, parameters bind in the right
 * order, user files override built-ins and broken ones are reported.
 */

#include <stdlib.h>
#include <string.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

typedef struct
{
	gchar         *dir;      /* holds config.yaml, widgets/, themes/ */
	TickerContext *context;
} Fixture;

static void
write_file(
	const gchar *dir,
	const gchar *name,
	const gchar *text
){
	g_autofree gchar *path = g_build_filename(dir, name, NULL);
	g_autofree gchar *parent = g_path_get_dirname(path);

	g_mkdir_with_parents(parent, 0700);
	g_assert_true(g_file_set_contents(path, text, -1, NULL));
}

static void
setup(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerConfig) config = NULL;
	g_autofree gchar *path = NULL;

	(void)data;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	fixture->dir = g_dir_make_tmp("ticker-dash-XXXXXX", NULL);
	path = g_build_filename(fixture->dir, "config.yaml", NULL);
	config = ticker_config_load(path, NULL);
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
	g_assert_nonnull(fixture->context);
}

static void
teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *command = NULL;

	(void)data;
	g_clear_object(&fixture->context);
	/* a private temporary tree: remove it with its contents */
	command = g_strdup_printf("rm -rf '%s'", fixture->dir);
	g_assert_cmpint(system(command), ==, 0);
	g_free(fixture->dir);
}

static LqlTable *
query(
	Fixture      *fixture,
	const gchar  *text,
	LqlRecord    *params,
	GError      **error
){
	TickerTestWait wait;
	LqlTable *table;

	ticker_test_wait_init(&wait);
	ticker_lql_run_async(fixture->context, text, params, NULL, ticker_test_wait_callback, &wait);
	table = ticker_lql_run_finish(fixture->context, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return table;
}


/* gives the context what the account, portfolio, watchlist and tag
 * widgets read: the Fidelity fixture's accounts, a portfolio over them with
 * the 30/30/30/10 targets, a watchlist with a target price, and tags */
static void
seed(
	Fixture *fixture
){
	TickerCollections *collections = ticker_context_get_collections(fixture->context);
	TickerLedger *ledger = ticker_context_get_ledger(fixture->context);
	g_autofree gchar *path = ticker_test_fixture_path("import", "fidelity-history.csv", NULL);
	g_autoptr(TickerFidelityHistoryImporter) importer = ticker_fidelity_history_importer_new();
	g_autoptr(GBytes) bytes = NULL;
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(TickerImportReport) report = NULL;
	g_autoptr(TickerAccount) account = NULL;
	g_autoptr(TickerPortfolio) portfolio = ticker_portfolio_new("Bridge");
	g_autoptr(GError) error = NULL;
	TickerDecimal target;
	gchar *contents;
	gsize length;
	gint64 id;
	const gchar *reit[] = { "reit", "monthly_dividend", "dividend_payer", NULL };
	const gchar *aristocrat[] = { "dividend_aristocrat", "dividend_grower", "dividend_payer", NULL };
	const gchar *etf[] = { "etf", "dividend_payer", NULL };
	const gchar *bdc[] = { "bdc", "monthly_dividend", NULL };

	g_assert_true(g_file_get_contents(path, &contents, &length, NULL));
	bytes = g_bytes_new_take(contents, length);
	batch = ticker_importer_parse(TICKER_IMPORTER(importer), bytes, &error);
	report = ticker_ledger_import(ledger, batch, NULL, path, FALSE, &error);
	g_assert_no_error(error);

	account = ticker_ledger_find_account(ledger, "Individual", &error);
	g_assert_no_error(error);
	id = account->id;
	g_array_append_val(portfolio->accounts, id);
	ticker_portfolio_add_target(portfolio, "Dividend growers", 0.3, "tag:dividend_aristocrat,dividend_king");
	ticker_portfolio_add_target(portfolio, "Real assets", 0.3, "tag:reit,mlp,bdc");
	ticker_portfolio_add_target(portfolio, "Funds", 0.3, "tag:etf");
	ticker_portfolio_add_target(portfolio, "Cash", 0.1, "cash");
	g_assert_true(ticker_collections_save_portfolio(collections, portfolio, &error));
	g_assert_no_error(error);

	g_assert_true(ticker_decimal_parse("50", &target, NULL));
	g_assert_true(ticker_collections_watch(collections, "Income", "O", "add below 50", &target, &error));
	g_assert_true(ticker_collections_watch(collections, "Income", "MAIN", NULL, NULL, &error));
	g_assert_true(ticker_collections_watch(collections, "Income", "KO", NULL, NULL, &error));
	g_assert_no_error(error);

	g_assert_true(ticker_collections_set_computed_tags(collections, "O", reit, &error));
	g_assert_true(ticker_collections_set_computed_tags(collections, "KO", aristocrat, &error));
	g_assert_true(ticker_collections_set_computed_tags(collections, "SCHD", etf, &error));
	g_assert_true(ticker_collections_set_computed_tags(collections, "MAIN", bdc, &error));
	g_assert_no_error(error);
}

/* ---------------------------------------------------------------------------
 * LQL sources
 * ------------------------------------------------------------------------- */

static void
test_sources(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(LqlRecord) params = NULL;
	g_autoptr(GPtrArray) symbols = NULL;
	LqlRecord *row;

	(void)data;
	/* several symbols, a date range, a summary */
	table = query(fixture, "dividends \"O\", \"main\", from: \"2026-01-01\", to: \"2026-06-30\""
		" | filter kind == \"regular\" | summarize n = count(), by: symbol | sort symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	row = lql_table_get_row(table, 0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "symbol")), ==, "MAIN");
	g_assert_cmpint(lql_value_get_int(lql_record_get(row, "n")), ==, 6);
	g_clear_pointer(&table, lql_table_unref);

	/* a list parameter as the symbols */
	params = lql_record_new();
	symbols = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	g_ptr_array_add(symbols, lql_value_new_string("KO"));
	g_ptr_array_add(symbols, lql_value_new_string("PEP"));
	lql_record_take(params, "s", lql_value_new_array(symbols));
	table = query(fixture, "quotes $s | fields symbol, price", params, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_clear_pointer(&table, lql_table_unref);

	/* the symbol from a following filter */
	table = query(fixture, "profiles | filter symbol == \"VICI\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "industry")), ==,
		"REIT - Diversified");
	g_clear_pointer(&table, lql_table_unref);

	/* an unknown symbol in a list is skipped, not fatal */
	table = query(fixture, "fundamentals \"KO\", \"NOPE\" | fields symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);

	/* the universe lists the demo market */
	table = query(fixture, "universe | filter kind == \"cash-equivalent\" | fields symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);

	/* a metric history keeps the periods ending inside from..to */
	table = query(fixture, "metrics \"KO\", metric: \"eps_diluted\" | summarize n = count()", NULL, &error);
	g_assert_no_error(error);
	{
		gint64 all = lql_value_get_int(lql_record_get(lql_table_get_row(table, 0), "n"));
		guint i;

		g_clear_pointer(&table, lql_table_unref);
		table = query(fixture, "metrics \"KO\", metric: \"eps_diluted\", from: \"2020-01-01\", to: \"2022-12-31\"",
			NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpuint(lql_table_get_n_rows(table), >, 0);
		g_assert_cmpint((gint64)lql_table_get_n_rows(table), <, all);
		for (i = 0; i < lql_table_get_n_rows(table); i++) {
			TickerDay day = ticker_day_from_unix_usec(lql_value_get_timestamp(
				lql_record_get(lql_table_get_row(table, i), "period_end")));

			g_assert_cmpint(day, >=, ticker_day_parse("2020-01-01", NULL));
			g_assert_cmpint(day, <=, ticker_day_parse("2022-12-31", NULL));
		}
	}
	g_clear_pointer(&table, lql_table_unref);

	/* dividend statistics: one row per symbol, unknown ones left out */
	table = query(fixture, "dividend_stats \"KO\", \"ET\", \"NOPE\" | sort symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	row = lql_table_get_row(table, 0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "symbol")), ==, "ET");
	/* the demo's ET cut its distribution in 2020 */
	g_assert_cmpint(lql_value_get_int(lql_record_get(row, "last_cut_year")), >=, 2020);
	g_assert_true(lql_table_has_column(table, "growth_5y"));
	g_clear_pointer(&table, lql_table_unref);

	/* the calendar: a window, statuses, ex-date order */
	table = query(fixture, "dividend_calendar \"O\", \"KO\", from: \"2026-12-01\", to: \"2027-03-01\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), >=, 4);
	g_assert_true(lql_table_has_column(table, "status"));
	{
		gint64 last = G_MININT64;
		guint i;

		for (i = 0; i < lql_table_get_n_rows(table); i++) {
			gint64 ex = lql_value_get_timestamp(lql_record_get(lql_table_get_row(table, i), "ex_date"));

			g_assert_cmpint(ex, >=, last);
			last = ex;
		}
	}
	g_clear_pointer(&table, lql_table_unref);

	/* a query with no rows still has its columns */
	table = query(fixture, "dividends \"^GSPC\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 0);
	g_assert_true(lql_table_has_column(table, "ex_date"));
}

static void
test_source_errors(
	Fixture       *fixture,
	gconstpointer  data
){
	static const struct {
		const gchar *query;
		const gchar *expect;
	} cases[] = {
		{ "quotes", "needs symbols" },
		{ "history 42", "symbols as strings" },
		{ "history \"KO\", from: \"someday\"", "from" },
		{ "metrics \"KO\"", "metric:" },
		{ "dividends \"BAD;SYM\"", "not a valid symbol" },
		{ "histroy \"KO\"", "did you mean 'history'" },
		{ "quotes $missing", "missing" }
	};
	guint i;

	(void)data;
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(GError) error = NULL;
		g_autoptr(LqlTable) table = NULL;

		table = query(fixture, cases[i].query, NULL, &error);
		g_assert_null(table);
		g_assert_nonnull(error);
		if (strstr(error->message, cases[i].expect) == NULL)
			g_error("'%s': '%s' lacks '%s'", cases[i].query, error->message, cases[i].expect);
	}
}

static void
test_value_from_text(
	void
){
	static const struct {
		const gchar *text;
		LqlValueType type;
	} cases[] = {
		{ "42", LQL_VALUE_TYPE_INT }, { "-1.5", LQL_VALUE_TYPE_DOUBLE },
		{ "TRUE", LQL_VALUE_TYPE_BOOLEAN }, { "2026-01-02", LQL_VALUE_TYPE_TIMESTAMP },
		{ "SCHD", LQL_VALUE_TYPE_STRING }, { "O,MAIN", LQL_VALUE_TYPE_ARRAY },
		{ "2026-13-45", LQL_VALUE_TYPE_STRING }, { "", LQL_VALUE_TYPE_STRING },
		{ "[O]", LQL_VALUE_TYPE_ARRAY }, { "[]", LQL_VALUE_TYPE_ARRAY },
		{ "\"42\"", LQL_VALUE_TYPE_STRING }, { "'O,MAIN'", LQL_VALUE_TYPE_STRING },
		{ "\"", LQL_VALUE_TYPE_STRING }, { "[", LQL_VALUE_TYPE_STRING }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(LqlValue) value = ticker_lql_value_from_text(cases[i].text);

		g_assert_cmpint(lql_value_get_value_type(value), ==, cases[i].type);
	}

	/* a pasted LQL/YAML list: brackets and quotes go, the items keep their types */
	{
		g_autoptr(LqlValue) list = ticker_lql_value_from_text("[\"O\", 'MAIN' , 3, ]");
		GPtrArray *items = lql_value_get_array(list);

		g_assert_cmpuint(items->len, ==, 3);
		g_assert_cmpstr(lql_value_get_string(g_ptr_array_index(items, 0)), ==, "O");
		g_assert_cmpstr(lql_value_get_string(g_ptr_array_index(items, 1)), ==, "MAIN");
		g_assert_cmpint(lql_value_get_value_type(g_ptr_array_index(items, 2)), ==, LQL_VALUE_TYPE_INT);
	}
	{
		g_autoptr(LqlValue) empty = ticker_lql_value_from_text("[ ]");
		g_autoptr(LqlValue) quoted = ticker_lql_value_from_text("\"42\"");

		g_assert_cmpuint(lql_value_get_array(empty)->len, ==, 0);
		g_assert_cmpstr(lql_value_get_string(quoted), ==, "42");
	}
}

/* ---------------------------------------------------------------------------
 * Themes
 * ------------------------------------------------------------------------- */

static void
test_themes(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) themes = NULL;
	g_autoptr(TickerTheme) mocha = NULL;
	g_autoptr(TickerTheme) mine = NULL;
	g_autoptr(TickerTheme) current = NULL;
	g_autoptr(LqlChartTheme) chart = NULL;
	GPtrArray *problems;
	guint i;

	(void)data;
	write_file(fixture->dir, "themes/mine.yaml",
		"name: mine\ndark: false\ncolors: {background: '#fff', foreground: '#111111', muted: '#777',"
		" grid: '#ddd', accent: '#00f', gain: '#0a0', loss: '#a00', warning: '#aa0'}\n"
		"series: ['#100', '#200', '#300', '#400', '#500', '#600', '#700', '#800']\n");
	write_file(fixture->dir, "themes/broken.yaml", "name: broken\ncolors: {background: blue}\n");
	write_file(fixture->dir, "themes/short.yaml",
		"name: short\ncolors: {background: '#000', foreground: '#fff', muted: '#888', grid: '#333',"
		" accent: '#f0f', gain: '#0f0', loss: '#f00', warning: '#ff0'}\nseries: ['#111']\n");
	ticker_context_reload_catalogs(fixture->context);

	themes = ticker_context_list_themes(fixture->context);
	g_assert_cmpuint(themes->len, ==, 12);
	for (i = 0; i < themes->len; i++)
		g_assert_cmpstr(((TickerTheme *)g_ptr_array_index(themes, i))->name, !=, "broken");

	mocha = ticker_context_lookup_theme(fixture->context, "catppuccin-mocha");
	g_assert_true(mocha->dark && mocha->builtin);
	g_assert_cmpuint(mocha->series[0], ==, 0x89b4fa);
	chart = ticker_theme_to_chart_theme(mocha);
	g_assert_cmpuint(lql_chart_theme_get_series(chart, 0), ==, 0x89b4fa);

	mine = ticker_context_lookup_theme(fixture->context, "mine");
	g_assert_false(mine->builtin);
	g_assert_cmpuint(mine->background, ==, 0xffffff);   /* #fff expanded */
	g_assert_cmpuint(mine->panel, ==, 0xffffff);        /* defaults to the background */

	/* the configured theme, falling back when unknown */
	current = ticker_context_get_theme(fixture->context);
	g_assert_cmpstr(current->name, ==, "catppuccin-mocha");

	problems = ticker_context_get_catalog_problems(fixture->context);
	g_assert_cmpuint(problems->len, ==, 2);

	/* the list commands carry every broken file as a warning */
	{
		g_autoptr(TickerCommandRequest) request = ticker_command_request_new("theme.list");
		g_autoptr(TickerCommandResult) result = NULL;
		g_autoptr(GError) error = NULL;
		const gchar * const *warnings;
		gboolean named;

		result = ticker_context_invoke_sync(fixture->context, request, NULL, &error);
		g_assert_no_error(error);
		warnings = ticker_command_result_get_warnings(result);
		g_assert_cmpuint(g_strv_length((gchar **)warnings), ==, 2);
		named = FALSE;
		for (i = 0; warnings[i] != NULL; i++)
			if (strstr(warnings[i], "broken") != NULL)
				named = TRUE;
		g_assert_true(named);
	}
}

/* ---------------------------------------------------------------------------
 * Widgets and dashboards
 * ------------------------------------------------------------------------- */

static void
test_builtin_widgets_run(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) widgets = NULL;
	guint i;

	(void)data;
	/* the account, portfolio and watchlist widgets need data of their own */
	seed(fixture);
	widgets = ticker_context_list_widgets(fixture->context);
	g_assert_cmpuint(widgets->len, >=, 19);
	for (i = 0; i < widgets->len; i++) {
		TickerWidget *widget = g_ptr_array_index(widgets, i);
		g_autoptr(LqlTable) table = NULL;
		g_autoptr(GError) error = NULL;
		TickerTestWait wait;

		ticker_test_wait_init(&wait);
		ticker_widget_run_async(fixture->context, widget, NULL, NULL, ticker_test_wait_callback, &wait);
		table = ticker_widget_run_finish(fixture->context, ticker_test_wait_run(&wait), &error);
		ticker_test_wait_clear(&wait);
		if (table == NULL)
			g_error("widget %s failed: %s", widget->id, error->message);
		g_assert_cmpuint(lql_table_get_n_rows(table), >, 0);
		/* a chart widget's query must end in a chart */
		if (widget->kind == TICKER_WIDGET_KIND_CHART && lql_table_get_chart(table) == NULL)
			g_error("chart widget %s has no chart stage", widget->id);
		g_assert_true(widget->builtin);
		g_assert_nonnull(widget->description);
	}
}

/* the forecast widgets: the interval chosen names its band, and the
 * dividend forecast never goes below zero */
static void
test_forecast_intervals(
	Fixture       *fixture,
	gconstpointer  data
){
	static const struct {
		const gchar *widget;
		const gchar *field;
		gboolean     positive;
	} forecasts[] = {
		{ "instrument.dividends_forecast", "paid", TRUE },
		{ "instrument.forecast", "close", TRUE },
		{ "instrument.pe_forecast", "pe", TRUE },
		{ "instrument.eps_forecast", "eps", FALSE },
	};
	static const struct {
		const gchar *value;
		const gchar *suffix;
	} levels[] = {
		{ "68.27", "68_27" }, { "80", "80" }, { "95.45", "95_45" }, { "99.73", "99_73" },
	};
	guint w;
	guint l;

	(void)data;
	for (w = 0; w < G_N_ELEMENTS(forecasts); w++) {
		g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(fixture->context, forecasts[w].widget);
		LqlValue *choices;

		g_assert_nonnull(widget);
		/* the four intervals are offered, two standard deviations by default */
		choices = lql_record_get(widget->param_choices, "interval");
		g_assert_nonnull(choices);
		g_assert_cmpuint(lql_value_get_array(choices)->len, ==, 4);
		g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_value_get_record(
			g_ptr_array_index(lql_value_get_array(choices), 0)), "label")), ==, "1 std dev (68%)");
		g_assert_cmpfloat(lql_value_get_double(lql_record_get(widget->params, "interval")), ==, 95.45);

		for (l = 0; l < G_N_ELEMENTS(levels); l++) {
			g_autoptr(LqlRecord) overrides = lql_record_new();
			g_autoptr(LqlRecord) params = NULL;
			g_autoptr(LqlTable) table = NULL;
			g_autoptr(GError) error = NULL;
			g_autofree gchar *lower = g_strdup_printf("%s_lower_%s", forecasts[w].field, levels[l].suffix);
			g_autofree gchar *upper = g_strdup_printf("%s_upper_%s", forecasts[w].field, levels[l].suffix);
			TickerTestWait wait;
			guint forecast_rows;
			guint r;

			lql_record_take(overrides, "interval", ticker_lql_value_from_text(levels[l].value));
			params = ticker_widget_bind_params(widget, NULL, NULL, overrides);
			ticker_test_wait_init(&wait);
			ticker_widget_run_async(fixture->context, widget, params, NULL, ticker_test_wait_callback, &wait);
			table = ticker_widget_run_finish(fixture->context, ticker_test_wait_run(&wait), &error);
			ticker_test_wait_clear(&wait);
			if (table == NULL)
				g_error("%s at %s: %s", forecasts[w].widget, levels[l].value, error->message);
			g_assert_nonnull(lql_table_find_column(table, lower));
			g_assert_nonnull(lql_table_find_column(table, upper));

			/* every forecast row has its band, around the forecast, above
			 * zero where the widget forecasts on a log scale */
			forecast_rows = 0;
			for (r = 0; r < lql_table_get_n_rows(table); r++) {
				LqlRecord *row = lql_table_get_row(table, r);
				LqlValue *lo = lql_record_get(row, lower);
				gdouble value;

				if (lo == NULL || lql_value_is_null(lo))
					continue;
				forecast_rows++;
				value = lql_value_get_double(lql_record_get(row, forecasts[w].field));
				g_assert_cmpfloat(lql_value_get_double(lo), <=, value);
				g_assert_cmpfloat(lql_value_get_double(lql_record_get(row, upper)), >=, value);
				if (forecasts[w].positive)
					g_assert_cmpfloat(lql_value_get_double(lo), >, 0.0);
			}
			g_assert_cmpuint(forecast_rows, >, 0);
		}
	}
}

/* a parameter's choices: values or {value, label}, written back as read;
 * a bad list is an error naming the parameter */
static void
test_param_choices(
	void
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerWidget) again = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *yaml = NULL;
	GPtrArray *items;
	LqlRecord *choice;

	widget = ticker_widget_new_from_yaml(
		"id: test.choices\n"
		"kind: table\n"
		"params:\n"
		"  level:\n"
		"    default: 80\n"
		"    description: \"How sure\"\n"
		"    choices:\n"
		"      - { value: 68.27, label: \"1 std dev\" }\n"
		"      - 80\n"
		"  name:\n"
		"    default: \"a\"\n"
		"    choices: [a, \"b c\"]\n"
		"  plain: 3\n"
		"query: \"universe\"\n", "test", &error);
	g_assert_no_error(error);
	items = lql_value_get_array(lql_record_get(widget->param_choices, "level"));
	g_assert_cmpuint(items->len, ==, 2);
	choice = lql_value_get_record(g_ptr_array_index(items, 0));
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(choice, "value")), ==, 68.27);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(choice, "label")), ==, "1 std dev");
	/* a bare value is its own label */
	choice = lql_value_get_record(g_ptr_array_index(items, 1));
	g_assert_cmpstr(lql_value_get_string(lql_record_get(choice, "label")), ==, "80");
	g_assert_cmpuint(lql_value_get_array(lql_record_get(widget->param_choices, "name"))->len, ==, 2);
	g_assert_null(lql_record_get(widget->param_choices, "plain"));

	/* written out and read back: the same choices */
	yaml = ticker_widget_to_yaml(widget);
	g_assert_nonnull(strstr(yaml, "    choices:\n      - { value: 68.27, label: \"1 std dev\" }\n"));
	g_assert_nonnull(strstr(yaml, "      - { value: 80, label: \"80\" }\n"));
	g_assert_nonnull(strstr(yaml, "    default: 80\n"));
	again = ticker_widget_new_from_yaml(yaml, "again", &error);
	g_assert_no_error(error);
	choice = lql_value_get_record(g_ptr_array_index(lql_value_get_array(lql_record_get(again->param_choices,
		"name")), 1));
	g_assert_cmpstr(lql_value_get_string(lql_record_get(choice, "value")), ==, "b c");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(again->param_docs, "level")), ==, "How sure");

	/* an empty list, a list that is not one, a choice without a value */
	g_assert_null(ticker_widget_new_from_yaml("id: test.bad\nkind: table\nquery: q\nparams:\n  p:\n    default: 1\n"
		"    choices: []\n", "bad", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_assert_nonnull(strstr(error->message, "'p'"));
	g_clear_error(&error);
	g_assert_null(ticker_widget_new_from_yaml("id: test.bad\nkind: table\nquery: q\nparams:\n  p:\n    default: 1\n"
		"    choices: 4\n", "bad", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
	g_assert_null(ticker_widget_new_from_yaml("id: test.bad\nkind: table\nquery: q\nparams:\n  p:\n    default: 1\n"
		"    choices:\n      - { label: \"no value\" }\n", "bad", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_assert_nonnull(strstr(error->message, "no 'value'"));
	g_clear_error(&error);
}

static void
test_builtin_dashboards(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) dashboards = NULL;
	guint i;
	guint j;

	(void)data;
	dashboards = ticker_context_list_dashboards(fixture->context);
	g_assert_cmpuint(dashboards->len, ==, 7);   /* + strategy-lab */
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);

		/* every item names a widget that exists, and binds every parameter */
		for (j = 0; j < ticker_dashboard_get_n_items(dashboard); j++) {
			TickerDashboardItem *item = ticker_dashboard_get_item(dashboard, j);
			g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(fixture->context, item->widget);
			g_autoptr(LqlRecord) bound = NULL;

			if (widget == NULL)
				g_error("dashboard %s names a missing widget %s", dashboard->id, item->widget);
			bound = ticker_widget_bind_params(widget, dashboard, item, NULL);
			g_assert_cmpuint(lql_record_get_n_fields(bound), ==, lql_record_get_n_fields(widget->params));
		}
	}
	g_assert_cmpuint(ticker_context_get_catalog_problems(fixture->context)->len, ==, 0);
}

static void
test_binding_order(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autoptr(LqlRecord) bound = NULL;
	g_autoptr(LqlRecord) overrides = NULL;
	TickerDashboardItem *quote_item;

	(void)data;
	write_file(fixture->dir, "dashboards/focus.yaml",
		"id: focus\nparams:\n  symbol: KO\n  other: PEP\nitems:\n"
		"  - instrument.quote\n"
		"  - { widget: instrument.quote, params: { symbol: JNJ } }\n"
		"  - { widget: instrument.quote, params: { symbol: $other } }\n");
	ticker_context_reload_catalogs(fixture->context);
	widget = ticker_context_lookup_widget(fixture->context, "instrument.quote");
	dashboard = ticker_context_lookup_dashboard(fixture->context, "focus");
	g_assert_nonnull(dashboard);

	/* widget default */
	bound = ticker_widget_bind_params(widget, NULL, NULL, NULL);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(bound, "symbol")), ==, "O");
	g_clear_pointer(&bound, lql_record_unref);
	/* the dashboard's */
	bound = ticker_widget_bind_params(widget, dashboard, ticker_dashboard_get_item(dashboard, 0), NULL);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(bound, "symbol")), ==, "KO");
	g_clear_pointer(&bound, lql_record_unref);
	/* the item's */
	quote_item = ticker_dashboard_get_item(dashboard, 1);
	bound = ticker_widget_bind_params(widget, dashboard, quote_item, NULL);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(bound, "symbol")), ==, "JNJ");
	g_clear_pointer(&bound, lql_record_unref);
	/* an item's "$other" is the dashboard's other */
	bound = ticker_widget_bind_params(widget, dashboard, ticker_dashboard_get_item(dashboard, 2), NULL);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(bound, "symbol")), ==, "PEP");
	g_clear_pointer(&bound, lql_record_unref);
	/* the caller wins; undeclared names are not bound */
	overrides = lql_record_new();
	lql_record_take(overrides, "symbol", lql_value_new_string("VICI"));
	lql_record_take(overrides, "stray", lql_value_new_int(1));
	bound = ticker_widget_bind_params(widget, dashboard, quote_item, overrides);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(bound, "symbol")), ==, "VICI");
	g_assert_null(lql_record_get(bound, "stray"));
}

static void
test_user_widgets(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerWidget) replaced = NULL;
	g_autoptr(TickerWidget) mine = NULL;
	GPtrArray *problems;
	guint i;
	gboolean found_broken;

	(void)data;
	/* a user widget with a built-in's id replaces it */
	write_file(fixture->dir, "widgets/market.pulse.yaml",
		"id: market.pulse\ntitle: My pulse\nkind: stat\nquery: |\n  quotes \"KO\" | fields price\n");
	write_file(fixture->dir, "widgets/mine.yaml",
		"id: my.yield\nkind: table\nsize: [3, 2]\nparams:\n  symbol: { default: O, description: Which }\n"
		"formats: {yield: ratio}\nquery: |\n  fundamentals $symbol | fields yield = dividend_yield\n");
	write_file(fixture->dir, "widgets/bad-kind.yaml", "id: bad.kind\nkind: pie\nquery: x\n");
	write_file(fixture->dir, "widgets/bad-size.yaml", "id: bad.size\nsize: [9, 1]\nquery: x\n");
	write_file(fixture->dir, "widgets/no-query.yaml", "id: no.query\n");
	write_file(fixture->dir, "widgets/bad-id.yaml", "id: NotDotted\nquery: x\n");
	write_file(fixture->dir, "widgets/broken.yaml", "id: [unclosed\n");
	write_file(fixture->dir, "widgets/readme.txt", "not a widget\n");
	ticker_context_reload_catalogs(fixture->context);

	replaced = ticker_context_lookup_widget(fixture->context, "market.pulse");
	g_assert_cmpstr(replaced->title, ==, "My pulse");
	g_assert_false(replaced->builtin);
	mine = ticker_context_lookup_widget(fixture->context, "my.yield");
	g_assert_cmpuint(mine->width, ==, 3);
	g_assert_cmpint(ticker_widget_get_format(mine, "yield"), ==, TICKER_VALUE_FORMAT_RATIO);
	g_assert_cmpint(ticker_widget_get_format(mine, "other"), ==, TICKER_VALUE_FORMAT_AUTO);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(mine->param_docs, "symbol")), ==, "Which");

	problems = ticker_context_get_catalog_problems(fixture->context);
	g_assert_cmpuint(problems->len, ==, 5);
	found_broken = FALSE;
	for (i = 0; i < problems->len; i++)
		if (strstr(g_ptr_array_index(problems, i), "broken.yaml") != NULL)
			found_broken = TRUE;
	g_assert_true(found_broken);
}

static void
test_copy_command(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(TickerWidget) copy = NULL;
	g_autoptr(TickerWidget) original = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	request = ticker_command_request_new("widget.copy");
	ticker_command_request_set_text(request, "widget", "income.monthly");
	ticker_command_request_set_text(request, "as", "my.income");
	result = ticker_context_invoke_sync(fixture->context, request, NULL, &error);
	g_assert_no_error(error);
	g_assert_true(g_str_has_suffix(ticker_command_result_get_text(result), "widgets/my.income.yaml"));

	/* the copy loads, differs only in id, and keeps the query */
	copy = ticker_context_lookup_widget(fixture->context, "my.income");
	original = ticker_context_lookup_widget(fixture->context, "income.monthly");
	g_assert_nonnull(copy);
	g_assert_false(copy->builtin);
	g_assert_cmpstr(copy->query, ==, original->query);
	g_assert_cmpstr(copy->title, ==, original->title);
	g_assert_cmpuint(copy->width, ==, original->width);
	g_assert_true(lql_record_equal(copy->params, original->params));
	g_clear_pointer(&result, ticker_command_result_unref);

	/* copying onto an existing id needs --replace */
	g_assert_null(ticker_context_invoke_sync(fixture->context, request, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
}

static void
test_value_formats(
	void
){
	static const struct {
		gdouble           value;
		TickerValueFormat format;
		const gchar      *expect;
	} cases[] = {
		{ 1234.5, TICKER_VALUE_FORMAT_MONEY, "$1,234.50" },
		{ -0.5, TICKER_VALUE_FORMAT_MONEY, "-$0.50" },
		{ 1.255, TICKER_VALUE_FORMAT_PERCENT, "1.25%" },
		{ 0.0375, TICKER_VALUE_FORMAT_RATIO, "3.75%" },
		{ 2500000, TICKER_VALUE_FORMAT_NUMBER, "2,500,000" },
		{ 3.2e9, TICKER_VALUE_FORMAT_COMPACT, "3.20B" },
		{ -1500, TICKER_VALUE_FORMAT_COMPACT, "-1.50K" },
		{ 999, TICKER_VALUE_FORMAT_COMPACT, "999.00" }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(LqlValue) value = lql_value_new_double(cases[i].value);
		g_autofree gchar *text = ticker_value_format(value, cases[i].format);

		g_assert_cmpstr(text, ==, cases[i].expect);
	}
	{
		g_autoptr(LqlValue) name = lql_value_new_string("SCHD");
		g_autofree gchar *text = ticker_value_format(name, TICKER_VALUE_FORMAT_MONEY);

		g_assert_cmpstr(text, ==, "SCHD");
	}
}


/* the collection sources, has_tag() and the symbol selection parameters */
static void
test_collection_sources(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LqlTable) table = NULL;
	LqlRecord *row;

	(void)data;
	/* before anything is made: empty answers, not errors */
	table = query(fixture, "portfolio_drift \"\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 0);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "quotes tag: \"reit\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 0);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "watchlists", NULL, &error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 0);
	g_clear_pointer(&table, lql_table_unref);

	seed(fixture);

	/* a portfolio by name, any case; "" is the first */
	table = query(fixture, "portfolio_drift \"bridge\" | sort sleeve", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 4);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "portfolio_holdings \"\" | filter symbol == \"O\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	row = lql_table_get_row(table, 0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "sleeve")), ==, "Real assets");
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "portfolio_drift", NULL, &error);
	g_assert_null(table);
	g_assert_nonnull(strstr(error->message, "needs a portfolio"));
	g_clear_error(&error);
	table = query(fixture, "portfolio_holdings \"Nope\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "no portfolio named 'Nope'"));
	g_clear_error(&error);

	/* the watchlist with its target */
	table = query(fixture, "watchlists \"income\" | filter symbol == \"O\"", NULL, &error);
	g_assert_no_error(error);
	row = lql_table_get_row(table, 0);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(row, "target_price")), ==, 50);
	g_assert_false(lql_value_is_null(lql_record_get(row, "to_target_pct")));
	g_clear_pointer(&table, lql_table_unref);

	/* market sources choose symbols by tag, watchlist, portfolio, held */
	table = query(fixture, "quotes tag: [\"reit\", \"bdc\"] | sort symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "symbol")), ==, "MAIN");
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "quotes watchlist: \"Income\"", NULL, &error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 3);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "quotes watchlist: \"\"", NULL, &error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 3);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "quotes held: TRUE | filter symbol == \"KO\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "dividend_stats portfolio: \"Bridge\" | filter symbol == \"O\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "quotes watchlist: \"Nope\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "no watchlist named 'Nope'"));
	g_clear_error(&error);
	table = query(fixture, "quotes tag: 3", NULL, &error);
	g_assert_nonnull(strstr(error->message, "tag: takes a tag"));
	g_clear_error(&error);

	/* has_tag() over any rows */
	table = query(fixture, "universe | filter has_tag(symbol, \"reit\") | fields symbol", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "universe | filter has_tag(symbol)", NULL, &error);
	g_assert_null(table);
	g_assert_nonnull(error);
	g_clear_error(&error);

	/* tags and screens */
	table = query(fixture, "tags tag: \"etf\"", NULL, &error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);
	table = query(fixture, "screens | filter builtin", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), >=, 5);
}

/* every built-in screen runs */
static void
test_builtin_screens(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) screens = NULL;
	g_autoptr(GError) error = NULL;
	guint i;

	(void)data;
	seed(fixture);
	screens = ticker_context_list_screens(fixture->context, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(screens->len, >=, 5);
	for (i = 0; i < screens->len; i++) {
		TickerScreen *screen = g_ptr_array_index(screens, i);
		g_autoptr(LqlTable) table = query(fixture, screen->query, NULL, &error);

		if (table == NULL)
			g_error("screen %s failed: %s", screen->name, error->message);
		g_assert_true(screen->builtin);
	}
	/* a saved screen of the same name replaces the built-in */
	g_assert_true(ticker_collections_save_screen(ticker_context_get_collections(fixture->context), "Monthly-Payers",
		"mine", "universe", &error));
	g_clear_pointer(&screens, g_ptr_array_unref);
	screens = ticker_context_list_screens(fixture->context, &error);
	for (i = 0; i < screens->len; i++) {
		TickerScreen *screen = g_ptr_array_index(screens, i);

		if (g_ascii_strcasecmp(screen->name, "monthly-payers") == 0) {
			g_assert_false(screen->builtin);
			g_assert_cmpstr(screen->query, ==, "universe");
		}
	}
	/* the presets load and are valid */
	{
		g_autoptr(GPtrArray) presets = ticker_context_list_presets(fixture->context);

		g_assert_cmpuint(presets->len, >=, 3);
		g_assert_cmpuint(ticker_context_get_catalog_problems(fixture->context)->len, ==, 0);
	}
}

/* saving and deleting widgets and dashboards of one's own */
static void
test_save_widgets(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerWidget) parsed = NULL;
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *aside = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *again = NULL;

	(void)data;
	/* a widget round-trips through YAML, odd characters and all */
	widget = ticker_widget_new("my.odd", TICKER_WIDGET_KIND_TABLE, "universe\n| fields symbol\n");
	g_free(widget->title);
	widget->title = g_strdup("Quotes: \"the\" \\ title");
	lql_record_take(widget->params, "symbols", ticker_lql_value_from_text("[O]"));
	lql_record_take(widget->formats, "price", lql_value_new_string("money"));
	yaml = ticker_widget_to_yaml(widget);
	g_test_message("%s", yaml);
	parsed = ticker_widget_new_from_yaml(yaml, "test", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(parsed->title, ==, widget->title);
	g_assert_cmpstr(parsed->query, ==, "universe\n| fields symbol\n");
	g_assert_cmpint(lql_value_get_value_type(lql_record_get(parsed->params, "symbols")), ==, LQL_VALUE_TYPE_ARRAY);
	g_assert_cmpstr(ticker_widget_get_format(parsed, "price") == TICKER_VALUE_FORMAT_MONEY ? "money" : "?", ==,
		"money");

	path = ticker_context_save_widget(fixture->context, yaml, FALSE, &error);
	g_assert_no_error(error);
	g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
	g_clear_pointer(&widget, ticker_widget_unref);
	widget = ticker_context_lookup_widget(fixture->context, "my.odd");
	g_assert_nonnull(widget);
	g_assert_false(widget->builtin);

	/* saving again needs replace; a bad query, a chart without a chart, bad YAML fail */
	g_assert_null(ticker_context_save_widget(fixture->context, yaml, FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	g_assert_null(ticker_context_save_widget(fixture->context, "id: my.bad\nquery: \"universe |\"\n", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_QUERY);
	g_clear_error(&error);
	g_assert_null(ticker_context_save_widget(fixture->context, "id: my.bad\nkind: chart\nquery: universe\n", FALSE,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_context_save_widget(fixture->context, "id: Not Valid\nquery: universe\n", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
	g_assert_null(ticker_context_save_widget(fixture->context, "[1, 2", FALSE, &error));
	g_assert_nonnull(error);
	g_clear_error(&error);
	/* over a built-in: only when replacing */
	again = g_strdup("id: income.monthly\nquery: universe\n");
	g_assert_null(ticker_context_save_widget(fixture->context, again, FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);

	/* a dashboard of one's own: every widget must exist */
	g_assert_null(ticker_context_save_dashboard(fixture->context, "id: mine\nitems: [my.odd, nope.x]\n", FALSE,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_free(path);
	path = ticker_context_save_dashboard(fixture->context,
		"id: mine\ntitle: \"Mine\"\nparams:\n  symbols:\n    default: [O]\nitems:\n  - my.odd\n  - widget: income.monthly\n"
		"    size: [2, 1]\n", FALSE, &error);
	g_assert_no_error(error);
	dashboard = ticker_context_lookup_dashboard(fixture->context, "mine");
	g_assert_nonnull(dashboard);
	g_assert_cmpuint(dashboard->items->len, ==, 2);
	/* and its YAML reads back the same */
	{
		g_autofree gchar *text = ticker_dashboard_to_yaml(dashboard);
		g_autoptr(TickerDashboard) back = ticker_dashboard_new_from_yaml(text, "test", &error);

		g_assert_no_error(error);
		g_assert_cmpuint(back->items->len, ==, 2);
		g_assert_cmpuint(((TickerDashboardItem *)g_ptr_array_index(back->items, 1))->width, ==, 2);
		g_assert_cmpstr(back->title, ==, "Mine");
	}

	/* built-ins cannot be deleted; one's own are set aside, recoverably */
	g_assert_false(ticker_context_delete_widget(fixture->context, "income.monthly", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_context_delete_dashboard(fixture->context, "income", &error));
	g_clear_error(&error);
	g_assert_false(ticker_context_delete_widget(fixture->context, "nope.x", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_true(ticker_context_delete_dashboard(fixture->context, "mine", &error));
	g_assert_true(ticker_context_delete_widget(fixture->context, "my.odd", &error));
	g_assert_no_error(error);
	g_assert_null(ticker_context_lookup_widget(fixture->context, "my.odd"));
	aside = g_build_filename(fixture->dir, "widgets", "my.odd.yaml.deleted", NULL);
	g_assert_true(g_file_test(aside, G_FILE_TEST_EXISTS));
}


/* the strategy sources over the demo market */
static void
test_strategy_sources(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(GPtrArray) strategies = NULL;
	g_autoptr(GPtrArray) presets = NULL;
	LqlRecord *row;
	guint i;

	(void)data;
	strategies = ticker_context_list_strategies(fixture->context);
	g_assert_cmpuint(strategies->len, ==, 4);
	presets = ticker_context_list_presets(fixture->context);
	g_assert_cmpuint(presets->len, ==, 4);
	g_assert_cmpuint(ticker_context_get_catalog_problems(fixture->context)->len, ==, 0);

	table = query(fixture, "strategies | filter strategy == \"sp500\"", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_clear_pointer(&table, lql_table_unref);

	/* month by month: the first point is the money put in */
	table = query(fixture, "backtest \"sp500\", from: \"2020-01-01\", to: \"2020-12-31\", initial: 5000", NULL,
		&error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 13);
	row = lql_table_get_row(table, 0);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(row, "value")), ==, 5000);
	g_clear_pointer(&table, lql_table_unref);

	/* a comparison keeps a strategy that cannot run, with the reason */
	table = query(fixture, "strategy_compare [\"30-30-30-10\", \"three-fund\"], from: \"-5y\", target_income: 1000",
		NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	for (i = 0; i < 2; i++) {
		row = lql_table_get_row(table, i);
		if (g_strcmp0(lql_value_get_string(lql_record_get(row, "strategy")), "three-fund") == 0) {
			g_assert_true(lql_value_is_null(lql_record_get(row, "cagr")));
			g_assert_nonnull(strstr(lql_value_get_string(lql_record_get(row, "issues")), "no prices"));
		} else {
			g_assert_false(lql_value_is_null(lql_record_get(row, "cagr")));
			g_assert_cmpint(lql_value_get_int(lql_record_get(row, "years_to_target")), >=, 1);
		}
	}
	g_clear_pointer(&table, lql_table_unref);

	/* a projection: deterministic by seed */
	table = query(fixture, "projection \"30-30-30-10\", years: 3, paths: 50, seed: 3", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 3);
	{
		g_autoptr(LqlTable) again = query(fixture, "projection \"30-30-30-10\", years: 3, paths: 50, seed: 3", NULL,
			&error);

		g_assert_cmpfloat(lql_value_get_double(lql_record_get(lql_table_get_row(table, 2), "value_p50")), ==,
			lql_value_get_double(lql_record_get(lql_table_get_row(again, 2), "value_p50")));
	}
	g_clear_pointer(&table, lql_table_unref);

	/* errors name themselves */
	table = query(fixture, "backtest", NULL, &error);
	g_assert_nonnull(strstr(error->message, "needs a strategy"));
	g_clear_error(&error);
	table = query(fixture, "backtest \"nope\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "no strategy named 'nope'"));
	g_clear_error(&error);
	table = query(fixture, "projection \"sp500\", \"30-30-30-10\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "one strategy"));
	g_clear_error(&error);
	table = query(fixture, "projection \"sp500\", paths: 2", NULL, &error);
	g_assert_nonnull(strstr(error->message, "paths"));
	g_clear_error(&error);
	table = query(fixture, "backtest \"sp500\", initial: \"lots\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "initial"));
	g_clear_error(&error);
	table = query(fixture, "backtest \"three-fund\"", NULL, &error);
	g_assert_nonnull(strstr(error->message, "no prices"));
	g_clear_error(&error);
}

/* saving and deleting strategies of one's own */
static void
test_save_strategies(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerStrategy) strategy = ticker_strategy_new("mine");
	g_autoptr(TickerStrategy) found = NULL;
	g_autoptr(TickerStrategy) copy = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *aside = NULL;

	(void)data;
	ticker_strategy_add_sleeve(strategy, "All", 0.5, "symbols:SCHD", NULL);
	g_assert_null(ticker_context_save_strategy(fixture->context, strategy, FALSE, &error));
	g_assert_nonnull(strstr(error->message, "50%"));
	g_clear_error(&error);
	ticker_strategy_add_sleeve(strategy, "Cash", 0.5, "cash", NULL);
	path = ticker_context_save_strategy(fixture->context, strategy, FALSE, &error);
	g_assert_no_error(error);
	found = ticker_context_find_strategy(fixture->context, "MINE", &error);
	g_assert_nonnull(found);
	g_assert_false(found->builtin);
	/* a built-in is only replaced when asked */
	copy = ticker_strategy_new("sp500");
	ticker_strategy_add_sleeve(copy, "All", 1, "cash", NULL);
	g_assert_null(ticker_context_save_strategy(fixture->context, copy, FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	g_assert_false(ticker_context_delete_strategy(fixture->context, "sp500", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_true(ticker_context_delete_strategy(fixture->context, "mine", &error));
	g_assert_null(ticker_context_find_strategy(fixture->context, "mine", NULL));
	aside = g_strconcat(path, ".deleted", NULL);
	g_assert_true(g_file_test(aside, G_FILE_TEST_EXISTS));
}

/* dashboard.run attaches every widget, run, as a panel: sized, with its
 * rows or why it has none, a missing widget included */
static void
test_run_panels(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;
	TickerDashboardPanel *panel;
	GPtrArray *panels;

	(void)data;
	write_file(fixture->dir, "widgets/my.broken.yaml",
		"id: my.broken\ntitle: Broken\nkind: table\nquery: no_such_source 1\n");
	write_file(fixture->dir, "dashboards/panels.yaml",
		"id: panels\ntitle: Panels <&>\nparams:\n  symbol: KO\nitems:\n"
		"  - { widget: instrument.quote, size: [3, 3] }\n"
		"  - no.such.widget\n"
		"  - my.broken\n"
		"  - instrument.dividends\n");
	ticker_context_reload_catalogs(fixture->context);
	request = ticker_command_request_new("dashboard.run");
	ticker_command_request_set_text(request, "dashboard", "panels");
	result = ticker_context_invoke_sync(fixture->context, request, NULL, &error);
	g_assert_no_error(error);

	/* the text is unchanged: title first, each widget under its own rule */
	g_assert_true(g_str_has_prefix(ticker_command_result_get_text(result), "Panels <&>\n"));
	g_assert_cmpstr(ticker_command_result_get_title(result), ==, "Panels <&>");
	panels = ticker_command_result_get_panels(result);
	g_assert_nonnull(panels);
	g_assert_cmpuint(panels->len, ==, 4);

	/* the item's size wins over the widget's */
	panel = g_ptr_array_index(panels, 0);
	g_assert_cmpstr(panel->widget_id, ==, "instrument.quote");
	g_assert_nonnull(panel->widget);
	g_assert_cmpuint(panel->width, ==, 3);
	g_assert_cmpuint(panel->height, ==, 3);
	g_assert_nonnull(panel->table);
	g_assert_cmpuint(lql_table_get_n_rows(panel->table), ==, 1);
	g_assert_null(panel->error);

	/* a missing widget is a 1x1 panel that says so */
	panel = g_ptr_array_index(panels, 1);
	g_assert_null(panel->widget);
	g_assert_null(panel->table);
	g_assert_cmpuint(panel->width, ==, 1);
	g_assert_cmpstr(panel->error, ==, "no widget 'no.such.widget'");

	/* a failing widget keeps its error; the rest still run */
	panel = g_ptr_array_index(panels, 2);
	g_assert_nonnull(panel->widget);
	g_assert_null(panel->table);
	g_assert_nonnull(panel->error);

	/* a chart widget's whole table, chart attached */
	panel = g_ptr_array_index(panels, 3);
	g_assert_nonnull(panel->table);
	g_assert_nonnull(lql_table_get_chart(panel->table));

	/* other results carry none */
	g_clear_pointer(&result, ticker_command_result_unref);
	g_clear_pointer(&request, ticker_command_request_unref);
	request = ticker_command_request_new("dashboard.show");
	ticker_command_request_set_text(request, "dashboard", "panels");
	result = ticker_context_invoke_sync(fixture->context, request, NULL, &error);
	g_assert_no_error(error);
	g_assert_null(ticker_command_result_get_panels(result));
}

/* a panel holds its own references; its size fits the grid */
static void
test_panel_refs(
	void
){
	g_autoptr(LqlTable) table = lql_table_new();
	g_autoptr(TickerDashboardPanel) panel = NULL;
	g_autoptr(TickerDashboardPanel) wide = NULL;
	TickerDashboardItem item = { NULL, NULL, 0, 0 };
	TickerDashboardItem huge = { NULL, NULL, 9, 7 };

	wide = ticker_dashboard_panel_new("y", NULL, &huge, NULL, "e");
	g_assert_cmpuint(wide->width, ==, 4);
	g_assert_cmpuint(wide->height, ==, 4);
	panel = ticker_dashboard_panel_new("x", NULL, &item, table, NULL);
	g_assert_true(panel->table == table);
	g_assert_cmpuint(panel->width, ==, 1);
	g_assert_cmpuint(panel->height, ==, 1);
	g_clear_pointer(&table, lql_table_unref);
	g_assert_cmpuint(lql_table_get_n_rows(panel->table), ==, 0);
	g_assert_true(G_TYPE_IS_BOXED(TICKER_TYPE_DASHBOARD_PANEL));
}

#define ADD(path, func) g_test_add(path, Fixture, NULL, setup, func, teardown)

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	ADD("/lql/sources", test_sources);
	ADD("/lql/source-errors", test_source_errors);
	g_test_add_func("/lql/value-from-text", test_value_from_text);
	ADD("/theme/catalog", test_themes);
	ADD("/widget/builtins-run", test_builtin_widgets_run);
	ADD("/dashboard/builtins", test_builtin_dashboards);
	ADD("/dashboard/binding", test_binding_order);
	ADD("/dashboard/run-panels", test_run_panels);
	g_test_add_func("/dashboard/panel-refs", test_panel_refs);
	ADD("/widget/user-files", test_user_widgets);
	ADD("/widget/copy", test_copy_command);
	ADD("/widget/save", test_save_widgets);
	ADD("/lql/collections", test_collection_sources);
	ADD("/screen/builtins", test_builtin_screens);
	ADD("/lql/strategies", test_strategy_sources);
	ADD("/strategy/save", test_save_strategies);
	g_test_add_func("/widget/value-formats", test_value_formats);
	g_test_add_func("/widget/param-choices", test_param_choices);
	ADD("/widget/forecast-intervals", test_forecast_intervals);

	return g_test_run();
}
