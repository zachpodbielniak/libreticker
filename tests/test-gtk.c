/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-gtk.c - libreticker-gtk end to end: every page opens, loads and
 * renders through --screenshot to a valid PNG, and the options behave.
 *
 * It runs the binary `make tests` built (TICKER_GTK). The rendering cases
 * open windows, so they run only inside a private headless compositor
 * (tools/headless.sh sets LIBRETICKER_HEADLESS=1; `make tests` uses it
 * when gowl is installed) -- or on the desktop when TICKER_TEST_DESKTOP=1
 * asks for it -- and skip otherwise; the option cases never need one.
 */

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

/* the built client, or NULL when GTK was not built */
static const gchar *
gtk_binary(void)
{
	const gchar *binary = g_getenv("TICKER_GTK");

	if (binary == NULL || !g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE))
		return NULL;
	return binary;
}

/* a display the tests may open windows on: a private headless one, or
 * the desktop when explicitly allowed; never the desktop by accident */
static gboolean
have_display(void)
{
	if (g_getenv("WAYLAND_DISPLAY") == NULL && g_getenv("DISPLAY") == NULL)
		return FALSE;
	return g_strcmp0(g_getenv("LIBRETICKER_HEADLESS"), "1") == 0 ||
	       g_strcmp0(g_getenv("TICKER_TEST_DESKTOP"), "1") == 0;
}

/* whether a run failed because the display itself is unusable (a
 * compositor refusing clients, a locked or ended session): a matter of
 * the machine, not of libreticker; the test skips then */
static gboolean
display_broken(
	const gchar *err
){
	return err != NULL && (strstr(err, "Wayland display") != NULL ||
	                       strstr(err, "Wayland compositor") != NULL ||
	                       strstr(err, "Error reading events from display") != NULL ||
	                       strstr(err, "cannot open display") != NULL ||
	                       strstr(err, "Failed to open display") != NULL);
}

/* runs libreticker-gtk with @args (NULL-terminated vector) */
static Run
gtk_run(
	const gchar * const *args
){
	g_autoptr(GPtrArray) argv = NULL;
	g_auto(GStrv) env = NULL;
	g_autoptr(GError) error = NULL;
	Run run = { NULL, NULL, -1 };
	gint wait_status;
	guint i;

	argv = g_ptr_array_new();
	g_ptr_array_add(argv, (gpointer)gtk_binary());
	for (i = 0; args[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)args[i]);
	g_ptr_array_add(argv, NULL);
	env = g_get_environ();
	env = g_environ_setenv(env, "LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	if (!g_spawn_sync(NULL, (gchar **)argv->pdata, env, G_SPAWN_DEFAULT, NULL, NULL,
			&run.out, &run.err, &wait_status, &error))
		g_error("cannot run %s: %s", gtk_binary(), error->message);
	run.status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : -1;
	return run;
}

static void
test_options(void)
{
	const gchar *version[] = { "--version", NULL };
	const gchar *license[] = { "--license", NULL };
	const gchar *help[] = { "--help", NULL };
	const gchar *bad[] = { "--no-such-option", NULL };
	Run run;

	if (gtk_binary() == NULL) {
		g_test_skip("libreticker-gtk was not built");
		return;
	}
	run = gtk_run(version);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_true(g_str_has_prefix(run.out, "libreticker-gtk "));
	run_clear(&run);
	run = gtk_run(license);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "GNU Affero General Public License"));
	run_clear(&run);
	run = gtk_run(help);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "--screenshot"));
	g_assert_nonnull(strstr(run.out, "Examples:"));
	run_clear(&run);
	run = gtk_run(bad);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
}

/* renders @page and checks the PNG; data is the page name */
static void
test_page(
	gconstpointer data
){
	const gchar *page = data;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *png = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *bytes = NULL;
	gsize length;
	Run run;

	if (gtk_binary() == NULL || !have_display()) {
		g_test_skip("needs libreticker-gtk and a headless display (tools/headless.sh)");
		return;
	}
	dir = g_dir_make_tmp("ticker-gtk-XXXXXX", NULL);
	png = g_build_filename(dir, "page.png", NULL);
	db = g_build_filename(dir, "ticker.db", NULL);
	{
		const gchar *args[] = { "--database", db, "--demo", "--page", page, "--size", "1200x900",
			"--screenshot", png, NULL };

		run = gtk_run(args);
	}
	if (run.status != 0 && display_broken(run.err)) {
		g_test_skip("the display refuses clients right now");
		run_clear(&run);
		g_unlink(db);
		g_rmdir(dir);
		return;
	}
	if (run.status != 0)
		g_printerr("%s", run.err);
	g_assert_cmpint(run.status, ==, 0);
	/* no GTK or GLib warnings on any page */
	g_assert_null(strstr(run.err, "WARNING"));
	g_assert_null(strstr(run.err, "CRITICAL"));
	g_assert_null(strstr(run.err, "did not finish loading"));
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	g_assert_cmpuint(length, >, 10000);
	g_assert_cmpmem(bytes, 8, "\211PNG\r\n\032\n", 8);
	run_clear(&run);
	g_unlink(png);
	g_unlink(db);
	g_rmdir(dir);
}

/* an unknown page is reported, and the window still renders */
static void
test_unknown_page(void)
{
	g_autofree gchar *dir = NULL;
	g_autofree gchar *png = NULL;
	Run run;

	if (gtk_binary() == NULL || !have_display()) {
		g_test_skip("needs libreticker-gtk and a headless display (tools/headless.sh)");
		return;
	}
	dir = g_dir_make_tmp("ticker-gtk-XXXXXX", NULL);
	png = g_build_filename(dir, "page.png", NULL);
	{
		const gchar *args[] = { "--database", ":memory:", "--demo", "--page", "dashboard:nope",
			"--screenshot", png, NULL };

		run = gtk_run(args);
	}
	if (run.status != 0 && display_broken(run.err)) {
		g_test_skip("the display refuses clients right now");
		run_clear(&run);
		g_rmdir(dir);
		return;
	}
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.err, "there is no page 'dashboard:nope'"));
	g_assert_true(g_file_test(png, G_FILE_TEST_EXISTS));
	run_clear(&run);
	g_unlink(png);
	g_rmdir(dir);
}

/* --search opens Lookup with results: a picture of real content */
static void
test_search(void)
{
	g_autofree gchar *dir = NULL;
	g_autofree gchar *png = NULL;
	gsize length;
	g_autofree gchar *bytes = NULL;
	Run run;

	if (gtk_binary() == NULL || !have_display()) {
		g_test_skip("needs libreticker-gtk and a headless display (tools/headless.sh)");
		return;
	}
	dir = g_dir_make_tmp("ticker-gtk-XXXXXX", NULL);
	png = g_build_filename(dir, "lookup.png", NULL);
	{
		const gchar *args[] = { "--database", ":memory:", "--demo", "--search", "dividend", "--size", "1200x800",
			"--screenshot", png, NULL };

		run = gtk_run(args);
	}
	if (run.status != 0 && display_broken(run.err)) {
		g_test_skip("the display refuses clients right now");
		run_clear(&run);
		g_rmdir(dir);
		return;
	}
	g_assert_cmpint(run.status, ==, 0);
	g_assert_null(strstr(run.err, "WARNING"));
	/* an empty frame is a few kilobytes of one colour */
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	g_assert_cmpuint(length, >, 30000);
	run_clear(&run);
	g_unlink(png);
	g_rmdir(dir);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gtk/options", test_options);
	g_test_add_data_func("/gtk/page/overview", "dashboard:overview", test_page);
	g_test_add_data_func("/gtk/page/income", "dashboard:income", test_page);
	g_test_add_data_func("/gtk/page/instrument", "dashboard:instrument", test_page);
	g_test_add_data_func("/gtk/page/widgets", "widgets", test_page);
	g_test_add_data_func("/gtk/page/query", "query", test_page);
	g_test_add_data_func("/gtk/page/lookup", "lookup", test_page);
	g_test_add_data_func("/gtk/page/import", "import", test_page);
	g_test_add_data_func("/gtk/page/accounts", "dashboard:accounts", test_page);
	g_test_add_data_func("/gtk/page/portfolio", "dashboard:portfolio", test_page);
	g_test_add_data_func("/gtk/page/watchlist", "dashboard:watchlist", test_page);
	g_test_add_data_func("/gtk/page/strategy-lab", "dashboard:strategy-lab", test_page);
	g_test_add_data_func("/gtk/page/screens", "screens:dividend-growers", test_page);
	g_test_add_data_func("/gtk/page/new-widget", "new-widget", test_page);
	g_test_add_data_func("/gtk/page/edit-widget", "edit-widget:income.monthly", test_page);
	g_test_add_data_func("/gtk/page/new-dashboard", "new-dashboard", test_page);
	g_test_add_data_func("/gtk/page/edit-dashboard", "edit-dashboard:income", test_page);
	g_test_add_data_func("/gtk/page/appearance", "appearance", test_page);
	g_test_add_func("/gtk/page/unknown", test_unknown_page);
	g_test_add_func("/gtk/search", test_search);
	return g_test_run();
}
