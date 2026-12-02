/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libretickerd: the resident side of libreticker.
 *
 * It owns org.libreticker.Ticker1 on the session bus and offers every
 * command there (TickerDBusService), refreshes the quotes of what you follow
 * and checks your alerts on a schedule (TickerScheduler), running their
 * notify commands. --once does one round without the bus, for a cron job
 * or a systemd timer.
 */

#include <stdio.h>
#include <glib-unix.h>

#include <ticker.h>

#define EXIT_USAGE  2
#define EXIT_BUS    3
#define EXIT_CONFIG 6

#define LICENSE_TEXT \
	"libretickerd is part of libreticker.\n" \
	"\n" \
	"This program is free software: you can redistribute it and/or modify it under the\n" \
	"terms of the GNU Affero General Public License as published by the Free Software\n" \
	"Foundation, either version 3 of the License, or (at your option) any later version.\n" \
	"\n" \
	"This program is distributed in the hope that it will be useful, but WITHOUT ANY\n" \
	"WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A\n" \
	"PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.\n" \
	"\n" \
	"You should have received a copy of the GNU Affero General Public License along with this\n" \
	"program. If not, see <https://www.gnu.org/licenses/>.\n"

#define EXAMPLES \
	"Examples:\n" \
	"  libretickerd                               # serve on the session bus, refresh, alert\n" \
	"  libretickerd --refresh-interval 300        # refresh every 5 minutes\n" \
	"  libretickerd --alert-interval 0            # never check alerts\n" \
	"  libretickerd --once                        # one round (refresh, alerts), then exit\n" \
	"  systemctl --user enable --now libretickerd # as a user service\n" \
	"\n" \
	"Then, from anywhere:\n" \
	"  libreticker --remote quote get KO          # a command, run by the daemon\n" \
	"  gdbus call --session -d org.libreticker.Ticker1 -o /org/libreticker/Ticker1 \\\n" \
	"      -m org.libreticker.Ticker1.Run \"['alert', 'list']\" false json\n"

static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gboolean opt_demo = FALSE;
static gboolean opt_no_demo = FALSE;
static gboolean opt_once = FALSE;
static gboolean opt_replace = FALSE;
static gboolean opt_no_notify = FALSE;
static gint opt_refresh_interval = 15 * 60;
static gint opt_alert_interval = 5 * 60;
static gchar *opt_database = NULL;
static gchar *opt_config = NULL;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version, "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license, "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "database", 0, 0, G_OPTION_ARG_FILENAME, &opt_database, "Use this database", "FILE" },
	{ "config", 0, 0, G_OPTION_ARG_FILENAME, &opt_config, "Read this configuration file", "FILE" },
	{ "demo", 0, 0, G_OPTION_ARG_NONE, &opt_demo, "Serve the synthetic demo market first", NULL },
	{ "no-demo", 0, 0, G_OPTION_ARG_NONE, &opt_no_demo, "Do not serve the demo market", NULL },
	{ "refresh-interval", 0, 0, G_OPTION_ARG_INT, &opt_refresh_interval,
		"Seconds between quote refreshes (default 900; 0: never)", "SECONDS" },
	{ "alert-interval", 0, 0, G_OPTION_ARG_INT, &opt_alert_interval,
		"Seconds between alert checks (default 300; 0: never)", "SECONDS" },
	{ "no-notify", 0, 0, G_OPTION_ARG_NONE, &opt_no_notify, "Do not run the alerts' notify commands", NULL },
	{ "once", 0, 0, G_OPTION_ARG_NONE, &opt_once, "One round (refresh, then alerts), print what fired, exit",
		NULL },
	{ "replace", 0, 0, G_OPTION_ARG_NONE, &opt_replace, "Take over from a running libretickerd", NULL },
	{ NULL, 0, 0, 0, NULL, NULL, NULL }
};

typedef struct
{
	GMainLoop         *loop;
	TickerContext     *context;
	TickerScheduler   *scheduler;
	TickerDBusService *service;
	gboolean           owned;      /* the name was ours at some point */
	gint               status;
} Daemon;

/* ---------------------------------------------------------------------------
 * --once
 * ------------------------------------------------------------------------- */

static void
once_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Daemon *daemon = user_data;
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GError) error = NULL;
	guint i;

	fired = ticker_scheduler_run_once_finish(TICKER_SCHEDULER(source), result, &error);
	if (fired == NULL) {
		g_printerr("libretickerd: %s\n", error->message);
		daemon->status = 1;
	}
	for (i = 0; fired != NULL && i < fired->len; i++) {
		TickerAlert *alert = g_ptr_array_index(fired, i);

		g_print("%s: %s\n", alert->rule->name, alert->message);
	}
	g_main_loop_quit(daemon->loop);
}

/* ---------------------------------------------------------------------------
 * The bus
 * ------------------------------------------------------------------------- */

static void
on_bus_acquired(
	GDBusConnection *connection,
	const gchar     *name,
	gpointer         user_data
){
	Daemon *daemon = user_data;
	g_autoptr(GError) error = NULL;

	(void)name;
	if (!ticker_dbus_service_export(daemon->service, connection, &error)) {
		g_printerr("libretickerd: %s\n", error->message);
		daemon->status = EXIT_BUS;
		g_main_loop_quit(daemon->loop);
	}
}

/* "every 300s", or "never" for 0 */
static gchar *
describe_interval(
	guint seconds
){
	return seconds == 0 ? g_strdup("never") : g_strdup_printf("every %us", seconds);
}

static void
on_name_acquired(
	GDBusConnection *connection,
	const gchar     *name,
	gpointer         user_data
){
	Daemon *daemon = user_data;
	g_autofree gchar *refresh = describe_interval(ticker_scheduler_get_refresh_interval(daemon->scheduler));
	g_autofree gchar *alerts = describe_interval(ticker_scheduler_get_alert_interval(daemon->scheduler));

	(void)connection;
	daemon->owned = TRUE;
	g_message("libretickerd %s on %s: refreshes %s, checks alerts %s", ticker_version_string(), name, refresh,
		alerts);
	ticker_scheduler_start(daemon->scheduler);
}

/* never had it: another daemon runs; had it: replaced, or the bus went away */
static void
on_name_lost(
	GDBusConnection *connection,
	const gchar     *name,
	gpointer         user_data
){
	Daemon *daemon = user_data;

	if (connection == NULL)
		g_printerr("libretickerd: no session bus\n");
	else if (!daemon->owned)
		g_printerr("libretickerd: %s is taken: another libretickerd runs (--replace takes over)\n", name);
	else
		g_message("lost %s; exiting", name);
	daemon->status = daemon->owned ? 0 : EXIT_BUS;
	g_main_loop_quit(daemon->loop);
}

static gboolean
on_signal(
	gpointer user_data
){
	Daemon *daemon = user_data;

	g_message("exiting");
	g_main_loop_quit(daemon->loop);
	return G_SOURCE_CONTINUE;
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) options = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	Daemon daemon = { NULL, NULL, NULL, NULL, FALSE, 0 };
	guint owner = 0;

	options = g_option_context_new("- libreticker's daemon: commands on D-Bus, refreshes, alerts");
	g_option_context_add_main_entries(options, option_entries, NULL);
	g_option_context_set_description(options, EXAMPLES);
	if (!g_option_context_parse(options, &argc, &argv, &error)) {
		g_printerr("libretickerd: %s\n", error->message);
		return EXIT_USAGE;
	}
	if (opt_version) {
		g_print("libretickerd %s (%s)\n", ticker_version_string(), ticker_version_git_sha());
		return 0;
	}
	if (opt_license) {
		fputs(LICENSE_TEXT, stdout);
		return 0;
	}
	if (argc > 1) {
		g_printerr("libretickerd: unexpected argument '%s' (see --help)\n", argv[1]);
		return EXIT_USAGE;
	}
	if (opt_refresh_interval < 0 || opt_alert_interval < 0) {
		g_printerr("libretickerd: intervals are seconds, 0 or more\n");
		return EXIT_USAGE;
	}

	/* the context, as the other clients build it */
	config = opt_config != NULL ? ticker_config_load(opt_config, &error) : ticker_config_load_default(&error);
	if (config == NULL) {
		g_printerr("libretickerd: %s\n", error->message);
		return EXIT_CONFIG;
	}
	if (opt_database != NULL)
		ticker_config_set_database(config, opt_database);
	if (opt_demo)
		ticker_config_set_demo(config, TRUE);
	if (opt_no_demo)
		ticker_config_set_demo(config, FALSE);
	daemon.context = ticker_context_new(config, &error);
	if (daemon.context == NULL) {
		g_printerr("libretickerd: %s\n", error->message);
		return EXIT_CONFIG;
	}
	daemon.scheduler = ticker_scheduler_new(daemon.context);
	ticker_scheduler_set_refresh_interval(daemon.scheduler, (guint)opt_refresh_interval);
	ticker_scheduler_set_alert_interval(daemon.scheduler, (guint)opt_alert_interval);
	ticker_scheduler_set_notify(daemon.scheduler, !opt_no_notify);
	daemon.loop = g_main_loop_new(NULL, FALSE);

	if (opt_once) {
		ticker_scheduler_run_once_async(daemon.scheduler, NULL, once_done, &daemon);
	} else {
		daemon.service = ticker_dbus_service_new(daemon.context);
		owner = g_bus_own_name(G_BUS_TYPE_SESSION, TICKER_DBUS_NAME,
			G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | (opt_replace ? G_BUS_NAME_OWNER_FLAGS_REPLACE : 0),
			on_bus_acquired, on_name_acquired, on_name_lost, &daemon, NULL);
		g_unix_signal_add(SIGINT, on_signal, &daemon);
		g_unix_signal_add(SIGTERM, on_signal, &daemon);
	}
	g_main_loop_run(daemon.loop);

	/* teardown: stop the schedule and drop the name before the context */
	ticker_scheduler_stop(daemon.scheduler);
	if (owner != 0)
		g_bus_unown_name(owner);
	if (daemon.service != NULL)
		ticker_dbus_service_unexport(daemon.service);
	g_clear_object(&daemon.service);
	g_clear_object(&daemon.scheduler);
	g_clear_object(&daemon.context);
	g_main_loop_unref(daemon.loop);
	return daemon.status;
}
