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
	g_assert_nonnull(strstr(run.out, "added,16"));
	g_assert_nonnull(strstr(run.err, "options are not supported"));
	run_clear(&run);
	run = cli("--format", "csv", "account", "list", NULL);
	g_assert_cmpstr(run.out, ==, "account,id,broker,number,type,cost_method,currency,opened,closed\n");
	run_clear(&run);

	run = cli("--quiet", "--format", "csv", "import", "file", history, NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "added,16"));
	g_assert_cmpstr(run.err, ==, "");
	run_clear(&run);
	run = cli("--quiet", "--format", "csv", "import", "file", history, NULL);
	g_assert_nonnull(strstr(run.out, "added,0"));
	g_assert_nonnull(strstr(run.out, "duplicates,16"));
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
	g_assert_null(strstr(run.out, "differs"));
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

	return g_test_run();
}
