/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-daemon.c - the scheduler (what is followed, refreshing, a round,
 * the timers), the D-Bus service in process (Run, ListCommands, errors
 * mapped back to TICKER_ERROR, events as signals), and the built
 * libretickerd and "libreticker --remote" on a private bus.
 *
 * Every bus here is a private one made by GTestDBus: nothing reaches the
 * user's session bus. Everything runs on the demo market, offline.
 */

#include <string.h>
#include <sys/wait.h>
#include <signal.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

#define ANCHOR "2026-12-02"

typedef struct
{
	TickerContext *context;
	GPtrArray     *events;   /* "kind symbol detail" */
} Fixture;

static void
on_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	Fixture *fixture = user_data;
	GEnumClass *kinds = g_type_class_ref(TICKER_TYPE_EVENT_KIND);

	(void)context;
	g_ptr_array_add(fixture->events, g_strdup_printf("%s %s %s", g_enum_get_value(kinds, event->kind)->value_nick,
		event->symbol != NULL ? event->symbol : "-", event->detail != NULL ? event->detail : "-"));
	g_type_class_unref(kinds);
}

static void
fixture_setup(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerConfig) config = ticker_config_new();

	(void)data;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", ANCHOR, TRUE);
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
	g_assert_nonnull(fixture->context);
	fixture->events = g_ptr_array_new_with_free_func(g_free);
	g_signal_connect(fixture->context, "event", G_CALLBACK(on_event), fixture);
}

static void
fixture_teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&fixture->context);
	g_ptr_array_unref(fixture->events);
}

static void
ok(
	Fixture     *fixture,
	const gchar *line
){
	g_auto(GStrv) words = ticker_command_line_split(line, NULL);
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	TickerCommandLine parse = { NULL, NULL, NULL };

	g_assert_true(ticker_command_line_parse(ticker_context_get_commands(fixture->context),
		(const gchar * const *)words, "test", &parse, &error));
	g_assert_no_error(error);
	ticker_command_request_set_confirmed(parse.request, TRUE);
	result = ticker_context_invoke_sync(fixture->context, parse.request, NULL, &error);
	ticker_command_line_clear(&parse);
	g_assert_no_error(error);
	g_assert_nonnull(result);
}

static gboolean
has_event(
	Fixture     *fixture,
	const gchar *prefix
){
	guint i;

	for (i = 0; i < fixture->events->len; i++)
		if (g_str_has_prefix(g_ptr_array_index(fixture->events, i), prefix))
			return TRUE;
	return FALSE;
}

/* ---------------------------------------------------------------------------
 * The scheduler
 * ------------------------------------------------------------------------- */

static void
test_followed(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScheduler) scheduler = ticker_scheduler_new(fixture->context);
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) none = NULL;
	g_auto(GStrv) symbols = NULL;
	g_autofree gchar *joined = NULL;

	(void)data;
	/* nothing followed yet */
	none = ticker_scheduler_dup_followed(scheduler, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_strv_length(none), ==, 0);

	/* watchlists, accounts and alerts, each symbol once, sorted */
	ok(fixture, "watchlist add Income O MAIN KO");
	ok(fixture, "watchlist add Growth KO MSFT");
	ok(fixture, "account add Roth --type roth-ira");
	ok(fixture, "transaction add --account Roth --kind buy --symbol SCHD --quantity 10 --price 27.40 "
		"--date 2026-01-05");
	ok(fixture, "transaction add --account Roth --kind deposit --amount 1000 --date 2026-01-02");
	ok(fixture, "alert add epd --kind change-beyond --symbol EPD --threshold 3");
	ok(fixture, "alert add drift --kind drift-beyond --portfolio Nope --threshold 3");
	symbols = ticker_scheduler_dup_followed(scheduler, &error);
	g_assert_no_error(error);
	joined = g_strjoinv(" ", symbols);
	g_assert_cmpstr(joined, ==, "EPD KO MAIN MSFT O SCHD");
}

static void
test_properties(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScheduler) scheduler = ticker_scheduler_new(fixture->context);
	guint refresh = 0;
	guint alerts = 0;
	gboolean notify = FALSE;

	(void)data;
	g_assert_true(ticker_scheduler_get_context(scheduler) == fixture->context);
	g_assert_cmpuint(ticker_scheduler_get_refresh_interval(scheduler), ==, 900);
	g_assert_cmpuint(ticker_scheduler_get_alert_interval(scheduler), ==, 300);
	g_assert_true(ticker_scheduler_get_notify(scheduler));
	g_assert_false(ticker_scheduler_is_running(scheduler));
	g_object_set(scheduler, "refresh-interval", 60, "alert-interval", 0, "notify", FALSE, NULL);
	g_object_get(scheduler, "refresh-interval", &refresh, "alert-interval", &alerts, "notify", &notify, NULL);
	g_assert_cmpuint(refresh, ==, 60);
	g_assert_cmpuint(alerts, ==, 0);
	g_assert_false(notify);

	/* stopping what never started is harmless, twice */
	ticker_scheduler_stop(scheduler);
	ticker_scheduler_stop(scheduler);
}

static void
test_refresh(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScheduler) scheduler = ticker_scheduler_new(fixture->context);
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	gint count;

	(void)data;
	/* nothing to refresh */
	ticker_test_wait_init(&wait);
	ticker_scheduler_refresh_async(scheduler, NULL, ticker_test_wait_callback, &wait);
	count = ticker_scheduler_refresh_finish(scheduler, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpint(count, ==, 0);

	/* the followed quotes, each announced */
	ok(fixture, "watchlist add Income O KO");
	ticker_test_wait_init(&wait);
	ticker_scheduler_refresh_async(scheduler, NULL, ticker_test_wait_callback, &wait);
	count = ticker_scheduler_refresh_finish(scheduler, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpint(count, ==, 2);
	g_assert_true(has_event(fixture, "market-updated KO"));
	g_assert_true(has_event(fixture, "market-updated O"));
}

static void
test_round(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScheduler) scheduler = ticker_scheduler_new(fixture->context);
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;

	(void)data;
	ok(fixture, "alert add hi --kind price-above --symbol KO --threshold 60");
	ok(fixture, "alert add lo --kind price-below --symbol KO --threshold 60");

	/* refresh, then the alerts: one fires and is announced */
	ticker_test_wait_init(&wait);
	ticker_scheduler_run_once_async(scheduler, NULL, ticker_test_wait_callback, &wait);
	fired = ticker_scheduler_run_once_finish(scheduler, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(fired->len, ==, 1);
	g_assert_cmpstr(((TickerAlert *)g_ptr_array_index(fired, 0))->rule->name, ==, "hi");
	g_assert_true(has_event(fixture, "market-updated KO"));
	g_assert_true(has_event(fixture, "alert-fired KO KO is at 70.2, above 60"));
	g_clear_pointer(&fired, g_ptr_array_unref);

	/* a second round the same day: refreshed, quiet */
	ticker_test_wait_init(&wait);
	ticker_scheduler_run_once_async(scheduler, NULL, ticker_test_wait_callback, &wait);
	fired = ticker_scheduler_run_once_finish(scheduler, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(fired->len, ==, 0);
}

static gboolean
on_timeout(
	gpointer user_data
){
	*(gboolean *)user_data = TRUE;
	return G_SOURCE_REMOVE;
}

/* iterates until @done says so or @seconds pass; whether it was done */
static gboolean
spin_until(
	gboolean (*done)(Fixture *),
	Fixture   *fixture,
	guint      seconds
){
	gboolean timed_out = FALSE;
	guint timer = g_timeout_add_seconds(seconds, on_timeout, &timed_out);

	while (!done(fixture) && !timed_out)
		g_main_context_iteration(NULL, TRUE);
	if (!timed_out)
		g_source_remove(timer);
	return done(fixture);
}

static gboolean
alert_fired(
	Fixture *fixture
){
	return has_event(fixture, "alert-fired ");
}

static gboolean
two_alerts_fired(
	Fixture *fixture
){
	guint i;
	guint n = 0;

	for (i = 0; i < fixture->events->len; i++)
		if (g_str_has_prefix(g_ptr_array_index(fixture->events, i), "alert-fired "))
			n++;
	return n >= 2;
}

static void
test_timers(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScheduler) scheduler = ticker_scheduler_new(fixture->context);

	(void)data;
	ok(fixture, "alert add hi --kind price-above --symbol KO --threshold 60");
	ticker_scheduler_set_refresh_interval(scheduler, 0);
	ticker_scheduler_set_alert_interval(scheduler, 1);
	ticker_scheduler_set_notify(scheduler, FALSE);

	/* the first round fires the alert at once */
	ticker_scheduler_start(scheduler);
	g_assert_true(ticker_scheduler_is_running(scheduler));
	ticker_scheduler_start(scheduler);
	g_assert_true(spin_until(alert_fired, fixture, 5));

	/* once a day: a second alert, added now, fires on the next tick */
	ok(fixture, "alert add ko-ex --kind ex-dividend-within --symbol KO --threshold 30");
	g_assert_true(spin_until(two_alerts_fired, fixture, 5));
	ticker_scheduler_stop(scheduler);
	g_assert_false(ticker_scheduler_is_running(scheduler));
}

/* disposing a started scheduler with a round in flight cancels it cleanly */
static void
test_stop_in_flight(
	Fixture       *fixture,
	gconstpointer  data
){
	TickerScheduler *scheduler = ticker_scheduler_new(fixture->context);

	(void)data;
	ok(fixture, "watchlist add Income O KO MAIN");
	ticker_scheduler_start(scheduler);
	g_object_unref(scheduler);
	while (g_main_context_iteration(NULL, FALSE))
		;
}

/* ---------------------------------------------------------------------------
 * The D-Bus service, in process
 * ------------------------------------------------------------------------- */

typedef struct
{
	GDBusConnection *connection;
	gchar          **words;
	gboolean         confirmed;
	gchar           *format;
	gchar           *output;
	GStrv            warnings;
	GError          *error;
	gboolean         done;
} RemoteCall;

/* ticker_dbus_run_sync() blocks: on a thread, while the service answers here */
static gpointer
remote_thread(
	gpointer data
){
	RemoteCall *call = data;

	call->output = ticker_dbus_run_sync(call->connection, (const gchar * const *)call->words, call->confirmed,
		call->format, &call->warnings, NULL, &call->error);
	g_atomic_int_set(&call->done, TRUE);
	g_main_context_wakeup(NULL);
	return NULL;
}

static void
remote(
	GDBusConnection *connection,
	RemoteCall      *call,
	const gchar     *line,
	gboolean         confirmed,
	const gchar     *format
){
	GThread *thread;

	memset(call, 0, sizeof(*call));
	call->connection = connection;
	call->words = ticker_command_line_split(line, NULL);
	call->confirmed = confirmed;
	call->format = g_strdup(format);
	thread = g_thread_new("remote", remote_thread, call);
	while (!g_atomic_int_get(&call->done))
		g_main_context_iteration(NULL, TRUE);
	g_thread_join(thread);
}

static void
remote_clear(
	RemoteCall *call
){
	g_strfreev(call->words);
	g_free(call->format);
	g_free(call->output);
	g_strfreev(call->warnings);
	g_clear_error(&call->error);
}

static void
on_dbus_event(
	GDBusConnection *connection,
	const gchar     *sender,
	const gchar     *path,
	const gchar     *interface,
	const gchar     *signal,
	GVariant        *parameters,
	gpointer         user_data
){
	const gchar *kind;
	const gchar *symbol;
	const gchar *detail;

	(void)connection;
	(void)sender;
	(void)path;
	(void)interface;
	(void)signal;
	g_variant_get(parameters, "(&s&s&s)", &kind, &symbol, &detail);
	g_ptr_array_add(user_data, g_strdup_printf("%s %s %s", kind, symbol, detail));
}

/* GTestDBus starts dbus-daemon for each private bus */
static gboolean
have_dbus_daemon(
	void
){
	g_autofree gchar *path = g_find_program_in_path("dbus-daemon");

	if (path == NULL)
		g_test_skip("dbus-daemon is not installed (package dbus-daemon)");
	return path != NULL;
}

static void
test_service(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GTestDBus) bus = g_test_dbus_new(G_TEST_DBUS_NONE);
	g_autoptr(GDBusConnection) server = NULL;
	g_autoptr(GDBusConnection) client = NULL;
	g_autoptr(TickerDBusService) service = NULL;
	g_autoptr(GPtrArray) signals = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GVariant) reply = NULL;
	g_autoptr(GError) error = NULL;
	RemoteCall call;
	guint subscription;
	guint owner;

	(void)data;
	if (!have_dbus_daemon())
		return;
	g_test_dbus_up(bus);
	server = g_dbus_connection_new_for_address_sync(g_test_dbus_get_bus_address(bus),
		G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL,
		&error);
	g_assert_no_error(error);
	client = g_dbus_connection_new_for_address_sync(g_test_dbus_get_bus_address(bus),
		G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL,
		&error);
	g_assert_no_error(error);

	service = ticker_dbus_service_new(fixture->context);
	g_assert_true(ticker_dbus_service_export(service, server, &error));
	g_assert_no_error(error);
	g_assert_false(ticker_dbus_service_export(service, server, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	owner = g_bus_own_name_on_connection(server, TICKER_DBUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL,
		NULL);
	subscription = g_dbus_connection_signal_subscribe(client, NULL, TICKER_DBUS_INTERFACE, "Event", TICKER_DBUS_PATH,
		NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_dbus_event, signals, NULL);
	g_assert_nonnull(strstr(ticker_dbus_introspection_xml(), "name='Run'"));

	/* a command, formatted as asked */
	remote(client, &call, "quote get KO", FALSE, "json");
	g_assert_no_error(call.error);
	g_assert_true(g_str_has_prefix(call.output, "[{\"symbol\":\"KO\",\"price\":70.2,"));
	g_assert_cmpuint(g_strv_length(call.warnings), ==, 0);
	remote_clear(&call);
	remote(client, &call, "quote get KO", FALSE, NULL);
	g_assert_no_error(call.error);
	g_assert_nonnull(strstr(call.output, "KO"));
	remote_clear(&call);

	/* help, for a command and overall */
	remote(client, &call, "help quote.get", FALSE, NULL);
	g_assert_no_error(call.error);
	g_assert_true(g_str_has_prefix(call.output, "Usage: libreticker quote get"));
	remote_clear(&call);
	remote(client, &call, "", FALSE, NULL);
	g_assert_no_error(call.error);
	g_assert_nonnull(strstr(call.output, "quote get"));
	remote_clear(&call);
	remote(client, &call, "dividends", FALSE, NULL);
	g_assert_no_error(call.error);
	g_assert_true(g_str_has_prefix(call.output, "Usage: libreticker dividends COMMAND"));
	remote_clear(&call);

	/* failures arrive in the TICKER_ERROR domain, with their codes and messages */
	remote(client, &call, "portfolio show Nope", FALSE, NULL);
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_assert_cmpstr(call.error->message, ==, "there is no portfolio named 'Nope'");
	remote_clear(&call);
	remote(client, &call, "quote fly KO", FALSE, NULL);
	g_assert_nonnull(call.error);
	g_assert_true(call.error->domain == TICKER_ERROR);
	remote_clear(&call);
	remote(client, &call, "quote get KO", FALSE, "xml");
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	remote_clear(&call);

	/* text fitted to the caller's terminal: "text:WIDTH" */
	remote(client, &call, "quote get KO O", FALSE, "text:40");
	g_assert_no_error(call.error);
	g_assert_true(g_str_has_prefix(call.output, "──"));
	g_assert_nonnull(strstr(call.output, "\nsymbol          KO\n"));
	remote_clear(&call);
	remote(client, &call, "quote get KO", FALSE, "text:wide");
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	remote_clear(&call);
	remote(client, &call, "quote get KO", FALSE, "json:80");
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	remote_clear(&call);
	remote(client, &call, "quote get KO", FALSE, "text:0");
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	remote_clear(&call);

	/* writes; the confirm gate holds; the events come out as signals */
	remote(client, &call, "watchlist add Mine KO", FALSE, NULL);
	g_assert_no_error(call.error);
	remote_clear(&call);
	remote(client, &call, "watchlist delete Mine", FALSE, NULL);
	g_assert_error(call.error, TICKER_ERROR, TICKER_ERROR_CONFIRMATION_REQUIRED);
	remote_clear(&call);
	remote(client, &call, "watchlist delete Mine", TRUE, NULL);
	g_assert_no_error(call.error);
	remote_clear(&call);
	remote(client, &call, "alert add hi --kind price-above --symbol KO --threshold 60", FALSE, NULL);
	remote_clear(&call);
	remote(client, &call, "alert check", FALSE, "csv");
	g_assert_no_error(call.error);
	g_assert_nonnull(strstr(call.output, "hi,price-above,70.2,"));
	remote_clear(&call);
	while (g_main_context_iteration(NULL, FALSE))
		;
	{
		gboolean watchlists = FALSE;
		gboolean alert = FALSE;
		guint i;

		for (i = 0; i < signals->len; i++) {
			watchlists |= g_str_has_prefix(g_ptr_array_index(signals, i), "data-changed  watchlists");
			alert |= g_strcmp0(g_ptr_array_index(signals, i), "alert-fired KO KO is at 70.2, above 60") == 0;
		}
		g_assert_true(watchlists);
		g_assert_true(alert);
	}

	/* ListCommands and the Version property, as any D-Bus client sees them */
	{
		g_autofree const gchar **names = NULL;
		g_autoptr(GVariant) version = NULL;
		TickerTestWait wait;

		ticker_test_wait_init(&wait);
		g_dbus_connection_call(client, TICKER_DBUS_NAME, TICKER_DBUS_PATH, TICKER_DBUS_INTERFACE, "ListCommands",
			NULL, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, ticker_test_wait_callback, &wait);
		reply = g_dbus_connection_call_finish(client, ticker_test_wait_run(&wait), &error);
		ticker_test_wait_clear(&wait);
		g_assert_no_error(error);
		g_variant_get(reply, "(^a&s)", &names);
		g_assert_true(g_strv_contains(names, "quote.get"));
		g_assert_true(g_strv_contains(names, "alert.check"));
		g_clear_pointer(&reply, g_variant_unref);

		ticker_test_wait_init(&wait);
		g_dbus_connection_call(client, TICKER_DBUS_NAME, TICKER_DBUS_PATH, "org.freedesktop.DBus.Properties", "Get",
			g_variant_new("(ss)", TICKER_DBUS_INTERFACE, "Version"), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE,
			-1, NULL, ticker_test_wait_callback, &wait);
		reply = g_dbus_connection_call_finish(client, ticker_test_wait_run(&wait), &error);
		ticker_test_wait_clear(&wait);
		g_assert_no_error(error);
		g_variant_get(reply, "(v)", &version);
		g_assert_cmpstr(g_variant_get_string(version, NULL), ==, TICKER_VERSION_STRING);
	}

	/* unexported: nobody answers, events stop */
	g_dbus_connection_signal_unsubscribe(client, subscription);
	ticker_dbus_service_unexport(service);
	ticker_dbus_service_unexport(service);
	g_bus_unown_name(owner);
	g_clear_object(&client);
	g_clear_object(&server);
	g_test_dbus_down(bus);
}

/* ---------------------------------------------------------------------------
 * libretickerd and libreticker --remote
 * ------------------------------------------------------------------------- */

static const gchar *
binary(
	const gchar *variable
){
	const gchar *path = g_getenv(variable);

	return path != NULL && g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) ? path : NULL;
}

/* runs @argv to the end; its exit status, standard output and error */
static gint
run(
	const gchar * const  *argv,
	gchar               **out,
	gchar               **err
){
	g_autoptr(GError) error = NULL;
	gint status = 0;

	g_assert_true(g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, out, err, &status, &error));
	g_assert_no_error(error);
	return g_spawn_check_wait_status(status, NULL) ? 0 : WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void
test_binaries(
	void
){
	const gchar *daemon = binary("TICKER_DAEMON");
	const gchar *cli = binary("TICKER_CLI");
	g_autoptr(GTestDBus) bus = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GDBusConnection) connection = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *database = NULL;
	gint i;

	if (daemon == NULL || cli == NULL) {
		g_test_skip("libretickerd or libreticker was not built (TICKER_DAEMON, TICKER_CLI)");
		return;
	}
	if (!have_dbus_daemon())
		return;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", ANCHOR, TRUE);
	dir = g_dir_make_tmp("ticker-daemon-XXXXXX", NULL);
	database = g_build_filename(dir, "d.db", NULL);

	/* --once: one round, no bus */
	{
		g_autofree gchar *out = NULL;
		g_autofree gchar *err = NULL;
		const gchar *add[] = { cli, "--demo", "--database", database, "alert", "add", "hi", "--kind", "price-above",
			"--symbol", "KO", "--threshold", "60", NULL };
		const gchar *once[] = { daemon, "--demo", "--database", database, "--once", "--no-notify", NULL };

		g_assert_cmpint(run(add, NULL, NULL), ==, 0);
		g_assert_cmpint(run(once, &out, &err), ==, 0);
		g_assert_cmpstr(out, ==, "hi: KO is at 70.2, above 60\n");
		g_clear_pointer(&out, g_free);
		g_clear_pointer(&err, g_free);
		g_assert_cmpint(run(once, &out, &err), ==, 0);
		g_assert_cmpstr(out, ==, "");
	}

	/* the options */
	{
		const gchar *help[] = { daemon, "--help", NULL };
		const gchar *version[] = { daemon, "--version", NULL };
		const gchar *extra[] = { daemon, "extra", NULL };
		const gchar *negative[] = { daemon, "--alert-interval", "-5", NULL };
		g_autofree gchar *out = NULL;

		g_assert_cmpint(run(help, &out, NULL), ==, 0);
		g_assert_nonnull(strstr(out, "libreticker --remote"));
		g_clear_pointer(&out, g_free);
		g_assert_cmpint(run(version, &out, NULL), ==, 0);
		g_assert_true(g_str_has_prefix(out, "libretickerd " TICKER_VERSION_STRING));
		g_assert_cmpint(run(extra, NULL, NULL), ==, 2);
		g_assert_cmpint(run(negative, NULL, NULL), ==, 2);
	}

	/* the daemon on a private bus */
	bus = g_test_dbus_new(G_TEST_DBUS_NONE);
	g_test_dbus_up(bus);
	process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, daemon, "--demo", "--database", database,
		"--refresh-interval", "0", "--alert-interval", "0", NULL);
	g_assert_no_error(error);
	connection = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
	g_assert_no_error(error);
	for (i = 0; i < 100; i++) {
		g_autoptr(GVariant) owner = g_dbus_connection_call_sync(connection, "org.freedesktop.DBus",
			"/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", TICKER_DBUS_NAME),
			G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL);
		gboolean has = FALSE;

		if (owner != NULL)
			g_variant_get(owner, "(b)", &has);
		if (has)
			break;
		g_usleep(50000);
	}
	g_assert_cmpint(i, <, 100);

	/* the client helper, straight */
	{
		const gchar *words[] = { "alert", "list", NULL };
		g_autofree gchar *out = ticker_dbus_run_sync(connection, words, FALSE, "csv", NULL, NULL, &error);

		g_assert_no_error(error);
		g_assert_true(g_str_has_prefix(out, "alert,kind,watches,threshold,enabled,last_fired,notify\nhi,"));
	}

	/* libreticker --remote, exit codes included */
	{
		const gchar *quote[] = { cli, "--remote", "--format", "csv", "quote", "get", "KO", NULL };
		const gchar *missing[] = { cli, "--remote", "portfolio", "show", "Nope", NULL };
		const gchar *unconfirmed[] = { cli, "--remote", "alert", "delete", "hi", NULL };
		const gchar *confirmed[] = { cli, "--remote", "--yes", "alert", "delete", "hi", NULL };
		const gchar *mixed[] = { cli, "--remote", "--database", database, "alert", "list", NULL };
		const gchar *second[] = { daemon, "--demo", "--database", database, NULL };
		g_autofree gchar *out = NULL;
		g_autofree gchar *err = NULL;

		g_assert_cmpint(run(quote, &out, NULL), ==, 0);
		g_assert_true(g_str_has_prefix(out, "symbol,price,"));
		g_assert_nonnull(strstr(out, "\nKO,70.2,"));
		g_assert_cmpint(run(missing, NULL, &err), ==, 3);
		g_assert_nonnull(strstr(err, "there is no portfolio named 'Nope'"));
		g_clear_pointer(&err, g_free);
		g_assert_cmpint(run(unconfirmed, NULL, NULL), ==, 5);
		g_assert_cmpint(run(confirmed, NULL, NULL), ==, 0);
		g_assert_cmpint(run(mixed, NULL, NULL), ==, 2);

		/* one daemon to a bus */
		g_assert_cmpint(run(second, NULL, &err), ==, 3);
		g_assert_nonnull(strstr(err, "is taken"));
	}

	/* SIGTERM: a clean exit */
	g_subprocess_send_signal(process, SIGTERM);
	g_assert_true(g_subprocess_wait(process, NULL, &error));
	g_assert_true(g_subprocess_get_if_exited(process));
	g_assert_cmpint(g_subprocess_get_exit_status(process), ==, 0);

	/* no daemon: the CLI says what to check */
	{
		const gchar *orphan[] = { cli, "--remote", "quote", "get", "KO", NULL };
		g_autofree gchar *err = NULL;

		g_assert_cmpint(run(orphan, NULL, &err), !=, 0);
		g_assert_nonnull(strstr(err, "is libretickerd running?"));
	}

	g_clear_object(&connection);
	g_test_dbus_down(bus);
	g_unlink(database);
	g_rmdir(dir);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/scheduler/followed", test_followed);
	ADD("/scheduler/properties", test_properties);
	ADD("/scheduler/refresh", test_refresh);
	ADD("/scheduler/round", test_round);
	ADD("/scheduler/timers", test_timers);
	ADD("/scheduler/stop-in-flight", test_stop_in_flight);
	ADD("/dbus/service", test_service);
#undef ADD
	g_test_add_func("/daemon/binaries", test_binaries);
	return g_test_run();
}
