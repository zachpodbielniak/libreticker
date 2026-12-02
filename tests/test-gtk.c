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

/* runs the CLI on @db with @args (NULL-terminated); its exit status */
static gint
cli_on(
	const gchar         *db,
	const gchar * const *args,
	const gchar         *answer
){
	const gchar *cli = g_getenv("TICKER_CLI");
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_auto(GStrv) env = g_environ_setenv(g_get_environ(), "LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	gint status = -1;
	guint i;

	g_ptr_array_add(argv, (gpointer)cli);
	g_ptr_array_add(argv, (gpointer)"--demo");
	g_ptr_array_add(argv, (gpointer)"--quiet");
	g_ptr_array_add(argv, (gpointer)"--database");
	g_ptr_array_add(argv, (gpointer)db);
	for (i = 0; args[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)args[i]);
	g_ptr_array_add(argv, NULL);
	if (answer != NULL)
		env = g_environ_setenv(env, "FAKE_CLAUDE_TEXT", answer, TRUE);
	g_assert_true(g_spawn_sync(NULL, (gchar **)argv->pdata, env, G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, NULL,
		&status, NULL));
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* checks a run drew a real picture, without warnings */
static void
assert_drawn(
	Run         *run,
	const gchar *png,
	gsize        at_least
){
	g_autofree gchar *bytes = NULL;
	gsize length = 0;

	if (run->status != 0)
		g_printerr("%s", run->err);
	g_assert_cmpint(run->status, ==, 0);
	g_assert_null(strstr(run->err, "WARNING"));
	g_assert_null(strstr(run->err, "CRITICAL"));
	g_assert_true(g_file_get_contents(png, &bytes, &length, NULL));
	g_assert_cmpuint(length, >, at_least);
}

/* the Instrument dashboard with its forecasts' interval chosen: a listed
 * choice (the bar's drop-down shows it) and one that is not listed (it
 * still applies); both draw without a warning */
static void
test_forecast_interval(
	void
){
	const gchar *intervals[] = { "68.27", "90", NULL };
	guint i;

	if (gtk_binary() == NULL || !have_display()) {
		g_test_skip("needs libreticker-gtk and a headless display (tools/headless.sh)");
		return;
	}
	for (i = 0; intervals[i] != NULL; i++) {
		g_autofree gchar *dir = g_dir_make_tmp("ticker-gtk-XXXXXX", NULL);
		g_autofree gchar *png = g_build_filename(dir, "page.png", NULL);
		g_autofree gchar *db = g_build_filename(dir, "ticker.db", NULL);
		g_autofree gchar *param = g_strdup_printf("interval=%s", intervals[i]);
		const gchar *args[] = { "--database", db, "--demo", "--page", "dashboard:instrument", "--param", param,
			"--size", "1200x900", "--screenshot", png, NULL };
		Run run;

		run = gtk_run(args);
		if (run.status != 0 && display_broken(run.err)) {
			g_test_skip("the display refuses clients right now");
			run_clear(&run);
			return;
		}
		assert_drawn(&run, png, 10000);
		g_assert_null(strstr(run.err, "did not finish loading"));
		run_clear(&run);
		g_unlink(png);
		g_unlink(db);
		g_rmdir(dir);
	}
}

/* the Chat page with a conversation (seeded through the CLI and the fake
 * agent: text, a table, an image), long and hostile text, many sessions,
 * and a turn caught answering */
static void
test_chat(void)
{
	g_autofree gchar *dir = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *image = NULL;
	g_autofree gchar *png = NULL;
	g_autofree gchar *long_text = NULL;
	const gchar *cli = g_getenv("TICKER_CLI");
	const gchar *claude = g_getenv("LIBRETICKER_CHAT_CLAUDE_CODE");
	static const guchar one_pixel[] = {
		0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 6,
		0, 0, 0, 0x1f, 0x15, 0xc4, 0x89, 0, 0, 0, 13, 'I', 'D', 'A', 'T', 0x78, 0xda, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
		0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x89, 0x99, 0x3d, 0x1d, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42,
		0x60, 0x82
	};
	guint i;
	Run run;

	if (gtk_binary() == NULL || !have_display() || cli == NULL || claude == NULL ||
	    g_strrstr(claude, "fake-claude") == NULL) {
		g_test_skip("needs libreticker-gtk, the CLI, the fake agent and a headless display (make tests)");
		return;
	}
	dir = g_dir_make_tmp("ticker-gtk-chat-XXXXXX", NULL);
	db = g_build_filename(dir, "ticker.db", NULL);
	image = g_build_filename(dir, "pixel.png", NULL);
	png = g_build_filename(dir, "chat.png", NULL);
	g_assert_true(g_file_set_contents(image, (const gchar *)one_pixel, sizeof(one_pixel), NULL));

	/* a conversation: markdown with a table, an image, an error; then many sessions */
	{
		const gchar *new_one[] = { "chat", "new", "--title", "Dividends <b>& \"quotes\"</b> — ünïcode", NULL };
		const gchar *send_one[] = { "chat", "send", "1", "What does KO yield?", NULL };
		const gchar *send_image[] = { "chat", "send", "1", "And this?", "--image", image, NULL };

		g_assert_cmpint(cli_on(db, new_one, NULL), ==, 0);
		g_assert_cmpint(cli_on(db, send_one, "**KO** yields 2.9%.\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n"
			"</span><span size='999999'> hostile & markup"), ==, 0);
		g_assert_cmpint(cli_on(db, send_image, "A single pixel."), ==, 0);
	}
	long_text = g_strnfill(6000, 'w');
	for (i = 0; i < 40; i++) {
		g_autofree gchar *title = g_strdup_printf("Session %u", i);
		const gchar *new_more[] = { "chat", "new", "--title", title, NULL };

		g_assert_cmpint(cli_on(db, new_more, NULL), ==, 0);
	}
	{
		const gchar *send_long[] = { "chat", "send", "41", long_text, NULL };

		g_assert_cmpint(cli_on(db, send_long, long_text), ==, 0);
	}

	/* the conversation */
	{
		const gchar *args[] = { "--database", db, "--demo", "--page", "chat:1", "--size", "1400x900",
			"--screenshot", png, NULL };

		run = gtk_run(args);
	}
	if (run.status != 0 && display_broken(run.err)) {
		g_test_skip("the display refuses clients right now");
		run_clear(&run);
		return;
	}
	assert_drawn(&run, png, 30000);
	run_clear(&run);

	/* very long text, in a narrow window */
	{
		const gchar *args[] = { "--database", db, "--demo", "--page", "chat:41", "--size", "900x700",
			"--screenshot", png, NULL };

		run = gtk_run(args);
	}
	assert_drawn(&run, png, 10000);
	run_clear(&run);

	/* a turn caught answering, sent with --param send= */
	g_setenv("FAKE_CLAUDE_MODE", "slow", TRUE);
	g_setenv("FAKE_CLAUDE_SLEEP", "15", TRUE);
	{
		const gchar *args[] = { "--database", db, "--demo", "--page", "chat:1", "--param",
			"send=How far has Bridge drifted?", "--size", "1400x900", "--screenshot", png, NULL };

		run = gtk_run(args);
	}
	g_unsetenv("FAKE_CLAUDE_MODE");
	g_unsetenv("FAKE_CLAUDE_SLEEP");
	assert_drawn(&run, png, 30000);
	run_clear(&run);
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
	g_test_add_data_func("/gtk/page/chat", "chat", test_page);
	g_test_add_func("/gtk/chat", test_chat);
	g_test_add_func("/gtk/forecast-interval", test_forecast_interval);
	g_test_add_func("/gtk/search", test_search);
	return g_test_run();
}
