/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-cli.c - the libreticker program end to end: arguments in, exit
 * status and stdout/stderr out. It runs the binary `make tests` built
 * (TICKER_CLI) against an in-memory database and the demo market at a
 * fixed anchor.
 */

#include <stdarg.h>
#include <string.h>
#include <sys/wait.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

typedef struct
{
	gchar *out;
	gchar *err;
	gint   status;
} Run;

static void
run_clear(
	Run *run
){
	g_free(run->out);
	g_free(run->err);
}

/* the database every run uses: a fresh one each time unless a test
 * points it at a file */
static const gchar *cli_database = ":memory:";

/* runs libreticker with @args (NULL-terminated) and collects its output */
static Run
cli(
	const gchar *first,
	...
){
	g_autoptr(GPtrArray) argv = NULL;
	g_auto(GStrv) env = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *binary;
	const gchar *arg;
	va_list args;
	Run run = { NULL, NULL, -1 };
	gint wait_status;

	binary = g_getenv("TICKER_CLI");
	if (binary == NULL)
		binary = TICKER_TEST_BUILDDIR "/libreticker";
	argv = g_ptr_array_new();
	g_ptr_array_add(argv, (gpointer)binary);
	g_ptr_array_add(argv, (gpointer)"--database");
	g_ptr_array_add(argv, (gpointer)cli_database);
	g_ptr_array_add(argv, (gpointer)"--demo");
	va_start(args, first);
	for (arg = first; arg != NULL; arg = va_arg(args, const gchar *))
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(args);
	g_ptr_array_add(argv, NULL);

	env = g_get_environ();
	env = g_environ_setenv(env, "LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	env = g_environ_unsetenv(env, "LIBRETICKER_CONFIG");
	g_assert_true(g_spawn_sync(NULL, (gchar **)argv->pdata, env, G_SPAWN_DEFAULT, NULL, NULL,
		&run.out, &run.err, &wait_status, &error));
	g_assert_no_error(error);
	g_assert_true(WIFEXITED(wait_status));
	run.status = WEXITSTATUS(wait_status);
	return run;
}

static void
test_version_and_license(
	void
){
	Run run;

	run = cli("--version", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "libreticker " TICKER_VERSION_STRING));
	run_clear(&run);

	run = cli("--license", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "GNU Affero General Public License"));
	run_clear(&run);
}

static void
test_help(
	void
){
	Run run;

	run = cli("--help", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "dividends list"));
	g_assert_nonnull(strstr(run.out, "Examples:"));
	run_clear(&run);

	run = cli(NULL, NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "quote get"));
	run_clear(&run);

	run = cli("dividends", "list", "--help", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "Usage: libreticker dividends list"));
	run_clear(&run);

	run = cli("help", "quote", "get", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "--refresh"));
	run_clear(&run);
}

static void
test_quote_yaml_on_a_pipe(
	void
){
	Run run;

	/* stdout is a pipe here: YAML by default; the unknown symbol is a
	 * warning on stderr, never mixed into the data */
	run = cli("quote", "get", "schd", "ghost", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "- symbol: SCHD\n  price: 27.25\n"));
	g_assert_null(strstr(run.out, "GHOST"));
	g_assert_nonnull(strstr(run.err, "warning:"));
	g_assert_nonnull(strstr(run.err, "GHOST"));
	run_clear(&run);

	run = cli("--quiet", "quote", "get", "schd", "ghost", NULL);
	g_assert_cmpstr(run.err, ==, "");
	run_clear(&run);
}

/* a text result (a widget's query) is piped as it is, so it can be fed
 * to `query run`; an explicit --format still wraps it */
static void
test_text_on_a_pipe(
	void
){
	Run run;

	run = cli("widget", "show", "income.monthly", "--query", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "dividends $symbols"));
	run_clear(&run);

	run = cli("--format", "yaml", "widget", "show", "income.monthly", "--query", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "text: |"));
	run_clear(&run);

	/* a pasted list parameter, brackets and quotes included */
	run = cli("--format", "csv", "widget", "run", "income.growth_rate", "--param", "symbols=[\"O\", \"KO\"]", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "\nKO,"));
	g_assert_nonnull(strstr(run.out, "\nO,"));
	g_assert_null(strstr(run.out, "MAIN"));
	run_clear(&run);
}

static void
test_formats(
	void
){
	Run run;

	run = cli("--format", "csv", "dividends", "list", "SCHD", "--from", "2026-01-01", "--to", "2026-06-30", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "ex_date,pay_date,amount,adjusted,kind"));
	{
		g_auto(GStrv) lines = g_strsplit(run.out, "\n", -1);

		g_assert_cmpuint(g_strv_length(lines), ==, 4);   /* header, 2 rows, "" */
	}
	run_clear(&run);

	run = cli("-f", "json", "profile", "get", "o", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "{\"symbol\":\"O\""));
	run_clear(&run);

	run = cli("--format", "xml", "version", "show", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "--format"));
	run_clear(&run);
}

static void
test_failures(
	void
){
	Run run;

	run = cli("quote", "get", "ghost", NULL);
	g_assert_cmpint(run.status, ==, 3);
	g_assert_cmpstr(run.out, ==, "");
	g_assert_nonnull(strstr(run.err, "libreticker: "));
	run_clear(&run);

	run = cli("nonsense", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	run = cli("history", "get", "KO", "--from", "next tuesday", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "from"));
	run_clear(&run);

	run = cli("--bogus", "version", "show", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	/* a broken configuration file is reported, not ignored */
	{
		g_autofree gchar *dir = g_dir_make_tmp("ticker-cli-XXXXXX", NULL);
		g_autofree gchar *path = g_build_filename(dir, "config.yaml", NULL);

		g_assert_true(g_file_set_contents(path, "colour: blue\n", -1, NULL));
		run = cli("--config", path, "version", "show", NULL);
		g_assert_cmpint(run.status, ==, 6);
		g_assert_nonnull(strstr(run.err, "colour"));
		run_clear(&run);
	}
}


/* importing a Fidelity export: a dry run, the import, the same file again
 * (nothing added), holdings, income, and the delete gate */
static void
test_import(
	void
){
	g_autofree gchar *dir = g_dir_make_tmp("ticker-cli-XXXXXX", NULL);
	g_autofree gchar *db = g_build_filename(dir, "ledger.db", NULL);
	g_autofree gchar *history = ticker_test_fixture_path("import", "fidelity-history.csv", NULL);
	g_autofree gchar *positions = ticker_test_fixture_path("import", "fidelity-positions.csv", NULL);
	Run run;

	cli_database = db;
	run = cli("--format", "csv", "import", "file", history, "--dry-run", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "dry_run,true"));
	g_assert_nonnull(strstr(run.out, "added,20"));
	g_assert_nonnull(strstr(run.err, "short positions are not tracked"));
	run_clear(&run);
	run = cli("--format", "csv", "account", "list", NULL);
	g_assert_cmpstr(run.out, ==, "account,id,broker,number,type,cost_method,currency,opened,closed\n");
	run_clear(&run);

	run = cli("--quiet", "--format", "csv", "import", "file", history, NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "added,20"));
	g_assert_cmpstr(run.err, ==, "");
	run_clear(&run);
	run = cli("--quiet", "--format", "csv", "import", "file", history, NULL);
	g_assert_nonnull(strstr(run.out, "added,0"));
	g_assert_nonnull(strstr(run.out, "duplicates,20"));
	run_clear(&run);

	/* account numbers are never shown whole */
	run = cli("--format", "csv", "account", "list", NULL);
	g_assert_nonnull(strstr(run.out, "****5678"));
	g_assert_null(strstr(run.out, "X12345678"));
	run_clear(&run);

	run = cli("--format", "csv", "holdings", "list", "--account", "5678", "--offline", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "Individual,KO,15,"));
	g_assert_nonnull(strstr(run.out, "Individual,ACME,20,"));
	run_clear(&run);
	run = cli("--format", "csv", "income", "received", "--by", "symbol", "--from", "2026-01-01", NULL);
	g_assert_nonnull(strstr(run.out, "KO,21.2"));
	run_clear(&run);

	/* the broker agrees once its positions are imported */
	run = cli("--quiet", "import", "file", positions, NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--format", "csv", "account", "reconcile", "Individual", NULL);
	/* only the put the broker holds and this history never traded differs */
	{
		g_auto(GStrv) lines = g_strsplit(run.out, "\n", -1);
		guint line;

		for (line = 0; lines[line] != NULL; line++)
			g_assert_true((strstr(lines[line], "differs") != NULL) ==
				(strstr(lines[line], "O270115P00050000") != NULL));
		g_assert_nonnull(strstr(run.out, "O270115P00050000"));
	}
	run_clear(&run);

	/* a purchase by hand: its cost is quantity times price, fees added */
	run = cli("--format", "csv", "transaction", "add", "--account", "ROTH IRA", "--kind", "buy", "--symbol", "vym",
		"--quantity", "2", "--price", "120.50", "--fees", "1", "--date", "2026-06-01", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "amount,-242"));
	g_assert_nonnull(strstr(run.out, "symbol,VYM"));
	run_clear(&run);
	run = cli("transaction", "add", "--account", "ROTH IRA", "--kind", "purchase", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	/* deleting needs --yes; an unknown account is not found */
	run = cli("account", "delete", "Individual", NULL);
	g_assert_cmpint(run.status, ==, 5);
	run_clear(&run);
	run = cli("--yes", "account", "delete", "Nope", NULL);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);
	run = cli("--yes", "account", "delete", "Individual", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	/* a file nobody reads */
	run = cli("import", "file", db, NULL);
	g_assert_cmpint(run.status, !=, 0);
	run_clear(&run);

	cli_database = ":memory:";
	g_unlink(db);
	g_rmdir(dir);
}


/* watchlists, portfolios, tags, screens and one's own widgets and
 * dashboards, across invocations on one database */
static void
test_collections(
	void
){
	g_autofree gchar *dir = g_dir_make_tmp("ticker-cli-XXXXXX", NULL);
	g_autofree gchar *db = g_build_filename(dir, "collections.db", NULL);
	g_autofree gchar *history = ticker_test_fixture_path("import", "fidelity-history.csv", NULL);
	Run run;

	cli_database = db;
	run = cli("--quiet", "import", "file", history, NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	/* a watchlist: created by adding; a target is one symbol's */
	run = cli("watchlist", "add", "Income", "o", "main", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("watchlist", "add", "Income", "O", "KO", "--target", "50", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("watchlist", "add", "Income", "O", "--target", "50", "--note", "below 50", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--format", "csv", "watchlist", "show", "income", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "1,O,"));
	g_assert_nonnull(strstr(run.out, ",50,"));
	g_assert_nonnull(strstr(run.out, "below 50"));
	run_clear(&run);
	run = cli("watchlist", "show", "Nope", NULL);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);
	run = cli("watchlist", "remove", "Income", "KO", NULL);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);

	/* tags: one's own; classify on the demo market */
	run = cli("tag", "add", "O", "core", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("tag", "add", "O", "two words", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("--format", "csv", "tag", "classify", "O", "KO", "SCHD", "MAIN", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "O,\""));
	g_assert_nonnull(strstr(run.out, "reit"));
	g_assert_nonnull(strstr(run.out, "SCHD,\"dividend_payer, etf\""));
	run_clear(&run);
	run = cli("--format", "csv", "tag", "list", "O", NULL);
	g_assert_nonnull(strstr(run.out, "O,core,user"));
	g_assert_nonnull(strstr(run.out, "O,reit,computed"));
	run_clear(&run);
	run = cli("tag", "remove", "O", "reit", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	/* a portfolio from a preset; its drift; a model portfolio */
	run = cli("portfolio", "create", "Bridge", "--account", "Individual", "--preset", "30-30-30-10", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("portfolio", "create", "Bad", "--target", "A=50%:tag:reit", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "50%"));
	run_clear(&run);
	run = cli("portfolio", "create", "Bad", "--preset", "nope", NULL);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);
	run = cli("--format", "csv", "portfolio", "drift", "bridge", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "sleeve,target,actual,drift,value,difference,action,symbols"));
	g_assert_nonnull(strstr(run.out, "Real assets,30,"));
	run_clear(&run);
	run = cli("portfolio", "create", "Model", "--target", "Stocks=80%:symbols:KO", "--target", "Rest=0.2:rest", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("portfolio", "hold", "Model", "ko", "--quantity", "10", "--cost", "600", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("portfolio", "hold", "Bridge", "KO", "--quantity", "1", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("--format", "csv", "portfolio", "show", "Model", NULL);
	g_assert_nonnull(strstr(run.out, "KO,Stocks,10,600,"));
	run_clear(&run);
	run = cli("--format", "csv", "portfolio", "list", NULL);
	g_assert_nonnull(strstr(run.out, "Bridge,accounts,Individual"));
	g_assert_nonnull(strstr(run.out, "Model,model,"));
	run_clear(&run);
	run = cli("portfolio", "delete", "Model", NULL);
	g_assert_cmpint(run.status, ==, 5);
	run_clear(&run);

	/* screens: built in, run, saved, deleted */
	run = cli("--format", "csv", "screen", "list", NULL);
	g_assert_nonnull(strstr(run.out, "monthly-payers,"));
	run_clear(&run);
	run = cli("screen", "run", "monthly-payers", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("screen", "save", "mine", "quotes tag: \"core\" | fields symbol, price", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--format", "csv", "screen", "run", "MINE", NULL);
	g_assert_nonnull(strstr(run.out, "O,"));
	run_clear(&run);
	run = cli("--yes", "screen", "delete", "monthly-payers", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("--yes", "screen", "delete", "mine", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	/* one's own widget and dashboard */
	run = cli("widget", "save", "my.reits", "--kind", "table", "--query", "dividend_stats tag: \"reit\"",
		"--format", "yield=ratio", "--size", "2x1", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("widget", "save", "my.bad", "--size", "9x9", "--query", "universe", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("dashboard", "save", "mine", "--widget", "my.reits", "--widget", "portfolio.drift", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--format", "csv", "dashboard", "run", "mine", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--yes", "widget", "delete", "my.reits", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	cli_database = ":memory:";
	{
		g_autofree gchar *command = g_strdup_printf("rm -rf '%s'", dir);

		g_assert_cmpint(system(command), ==, 0);
	}
}


/* strategies and forecasts on the demo market */
static void
test_strategies(
	void
){
	Run run;

	run = cli("--format", "csv", "strategy", "list", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "30-30-30-10,"));
	run_clear(&run);
	run = cli("--format", "csv", "strategy", "compare", "30-30-30-10", "sp500", "--from", "-5y", "--monthly", "500",
		"--target-income", "5000", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "years_to_target"));
	g_assert_nonnull(strstr(run.out, "\nsp500,"));
	run_clear(&run);
	run = cli("--format", "csv", "strategy", "backtest", "sp500", "--from", "2020-01-01", "--to", "2020-03-31",
		"--months", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "sp500,2020-03-31,"));
	run_clear(&run);
	run = cli("strategy", "backtest", "sp500", "--from", "2020-01-01", "--show-query", NULL);
	g_assert_cmpstr(run.out, ==,
		"strategy_compare [\"sp500\"], from: \"2020-01-01\" | fields strategy, from, to, final_value, invested, cagr, "
		"volatility, max_drawdown, income_total, income_last_year, income_yield, issues\n");
	run_clear(&run);
	run = cli("--format", "csv", "strategy", "project", "30-30-30-10", "--years", "3", "--paths", "50", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "\n3,"));
	run_clear(&run);
	run = cli("strategy", "project", "nope", NULL);
	g_assert_cmpint(run.status, !=, 0);
	run_clear(&run);
	run = cli("strategy", "show", "sp500", NULL);
	g_assert_nonnull(strstr(run.out, "selector: \"symbols:VOO\""));
	run_clear(&run);
	run = cli("strategy", "save", "bad", "--sleeve", "A=50%", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	run = cli("--format", "csv", "forecast", "run", "KO", "--metric", "dividends", "--horizon", "2", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, ",forecast\n"));
	run_clear(&run);
	run = cli("forecast", "run", "KO", "--metric", "nonsense", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("forecast", "run", "KO", "--method", "magic", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
}

/* the IHDR chunk's size of a PNG file's bytes: width and height, big-endian */
static void
png_size(
	const guint8 *data,
	gsize         length,
	guint        *width,
	guint        *height
){
	g_assert_cmpuint(length, >, 24);
	g_assert_cmpmem(data, 8, "\x89PNG\r\n\x1a\n", 8);
	g_assert_cmpmem(data + 12, 4, "IHDR", 4);
	*width = ((guint)data[16] << 24) | ((guint)data[17] << 16) | ((guint)data[18] << 8) | data[19];
	*height = ((guint)data[20] << 24) | ((guint)data[21] << 16) | ((guint)data[22] << 8) | data[23];
}

/* charts as images: --format svg|png, --output, --size, --theme */
static void
test_charts(
	void
){
	g_autofree gchar *dir = g_dir_make_tmp("ticker-cli-chart-XXXXXX", NULL);
	g_autofree gchar *png = g_build_filename(dir, "ko.png", NULL);
	g_autofree gchar *yaml = g_build_filename(dir, "ko.yaml", NULL);
	g_autofree gchar *bytes = NULL;
	gsize length;
	guint width;
	guint height;
	Run run;

	/* a forecast drawn into a file, at the size asked for */
	run = cli("--format", "png", "--output", png, "--size", "640x360", "forecast", "run", "KO", "--interval", "80", NULL);
	if (run.status != 0 && strstr(run.err, "built without charts") != NULL) {
		run_clear(&run);
		g_test_skip("built with CHARTS=no");
		return;
	}
	g_assert_cmpint(run.status, ==, 0);
	g_assert_cmpstr(run.out, ==, "");
	run_clear(&run);
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	png_size((const guint8 *)bytes, length, &width, &height);
	g_assert_cmpuint(width, ==, 640);
	g_assert_cmpuint(height, ==, 360);

	/* SVG on standard output; the band is named after the interval asked for */
	run = cli("-f", "svg", "--theme", "catppuccin-latte", "forecast", "run", "KO", "--interval", "80", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "<svg"));
	g_assert_nonnull(strstr(run.out, "80% interval"));
	g_assert_null(strstr(run.out, "95% interval"));
	run_clear(&run);

	/* a chart widget, as PNG onto a pipe (the default size) */
	run = cli("-f", "png", "widget", "run", "instrument.dividends", "--param", "symbol=KO", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "\x89PNG\r\n\x1a\n"));
	run_clear(&run);

	/* a query with a chart stage */
	run = cli("-f", "svg", "query", "run", "history \"O\", from: \"-90d\" | chart x: date, y: close", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "<svg"));
	run_clear(&run);

	/* a dashboard, whole: 1600 wide by default, its height from its rows */
	run = cli("-f", "png", "-o", png, "dashboard", "run", "instrument", "--param", "symbol=KO", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	g_clear_pointer(&bytes, g_free);
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	png_size((const guint8 *)bytes, length, &width, &height);
	g_assert_cmpuint(width, ==, 1600);
	g_assert_cmpuint(height, >, 1000);
	/* --size: the rows share the height */
	run = cli("-f", "png", "-o", png, "--size", "1200x2400", "dashboard", "run", "income", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	g_clear_pointer(&bytes, g_free);
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	png_size((const guint8 *)bytes, length, &width, &height);
	g_assert_cmpuint(width, ==, 1200);
	g_assert_cmpuint(height, ==, 2400);
	/* too short for its rows: at least 120 px a row, so it grows */
	run = cli("-f", "png", "-o", png, "--size", "800x200", "dashboard", "run", "income", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	g_clear_pointer(&bytes, g_free);
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	png_size((const guint8 *)bytes, length, &width, &height);
	g_assert_cmpuint(width, ==, 800);
	g_assert_cmpuint(height, >, 200);
	/* SVG: the title, the cards (a stat, a table, a chart) in the theme */
	run = cli("-f", "svg", "--theme", "catppuccin-latte", "dashboard", "run", "instrument", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "<?xml"));
	g_assert_nonnull(strstr(run.out, ">Instrument</text>"));
	g_assert_nonnull(strstr(run.out, ">Quote</text>"));
	g_assert_nonnull(strstr(run.out, ">Payment history</text>"));
	g_assert_nonnull(strstr(run.out, ">P/E (TTM)</text>"));
	g_assert_nonnull(strstr(run.out, "class=\"lql-chart\""));
	g_assert_nonnull(strstr(run.out, "#eff1f5"));   /* latte's background */
	run_clear(&run);
	/* a widget that fails, and one missing, are cards that say so */
	run = cli("widget", "save", "my.failing", "--kind", "table", "--query", "no_such_source 1", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("dashboard", "save", "broken", "--title", "Fish & <Chips>", "--widget", "my.failing", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("-f", "svg", "dashboard", "run", "broken", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "Fish &amp; &lt;Chips&gt;"));
	g_assert_nonnull(strstr(run.out, "no_such_source"));
	run_clear(&run);
	run = cli("--yes", "dashboard", "delete", "broken", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);
	run = cli("--yes", "widget", "delete", "my.failing", NULL);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	/* --output takes the text formats too */
	run = cli("-f", "yaml", "-o", yaml, "quote", "get", "KO", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_cmpstr(run.out, ==, "");
	run_clear(&run);
	g_clear_pointer(&bytes, g_free);
	g_assert_true(g_file_get_contents(yaml, &bytes, NULL, NULL));
	g_assert_nonnull(strstr(bytes, "symbol: KO"));

	/* what cannot be drawn says why */
	run = cli("-f", "png", "-o", png, "account", "list", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "no chart"));
	run_clear(&run);
	run = cli("-f", "png", "-o", png, "--size", "50x50", "forecast", "run", "KO", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "--size"));
	run_clear(&run);
	run = cli("-f", "png", "-o", png, "--size", "wide", "forecast", "run", "KO", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = cli("--size", "800x600", "quote", "get", "KO", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "are for charts"));
	run_clear(&run);
	run = cli("--remote", "-f", "svg", "forecast", "run", "KO", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "--remote"));
	run_clear(&run);
	run = cli("-f", "png", "-o", png, "--theme", "no-such-theme", "forecast", "run", "KO", NULL);
	g_assert_cmpint(run.status, ==, 3);
	g_assert_nonnull(strstr(run.err, "no-such-theme"));
	run_clear(&run);

	g_assert_cmpint(g_remove(png), ==, 0);
	g_assert_cmpint(g_remove(yaml), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/cli/version-and-license", test_version_and_license);
	g_test_add_func("/cli/help", test_help);
	g_test_add_func("/cli/quote-yaml", test_quote_yaml_on_a_pipe);
	g_test_add_func("/cli/text-on-a-pipe", test_text_on_a_pipe);
	g_test_add_func("/cli/formats", test_formats);
	g_test_add_func("/cli/failures", test_failures);
	g_test_add_func("/cli/import", test_import);
	g_test_add_func("/cli/collections", test_collections);
	g_test_add_func("/cli/strategies", test_strategies);
	g_test_add_func("/cli/charts", test_charts);

	return g_test_run();
}
