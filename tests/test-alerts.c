/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-alerts.c - alert rules: storing and validating them, checking each
 * kind against the demo market, firing once a day, forcing, disabling,
 * notify commands, and the alert commands.
 *
 * Everything runs on the demo provider anchored to 2026-12-02 with an
 * in-memory store, so nothing touches the network.
 */

#include <math.h>
#include <string.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

#define ANCHOR "2026-12-02"

typedef struct
{
	TickerContext *context;
	TickerAlerts  *alerts;
	guint          changes;
	guint          events;
} Fixture;

static void
on_changed(
	TickerAlerts *alerts,
	gpointer      user_data
){
	(void)alerts;
	((Fixture *)user_data)->changes++;
}

static void
on_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	(void)context;
	if (event->kind == TICKER_EVENT_DATA_CHANGED && g_strcmp0(event->detail, "alerts") == 0)
		((Fixture *)user_data)->events++;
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
	fixture->alerts = ticker_context_get_alerts(fixture->context);
	g_signal_connect(fixture->alerts, "changed", G_CALLBACK(on_changed), fixture);
	g_signal_connect(fixture->context, "event", G_CALLBACK(on_event), fixture);
}

static void
fixture_teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&fixture->context);
}

static TickerDay
day(
	const gchar *iso
){
	TickerDay value = ticker_day_parse(iso, NULL);

	g_assert_cmpint(value, !=, TICKER_DAY_NONE);
	return value;
}

/* a command typed as on the command line; NULL and @error when it fails */
static TickerCommandResult *
run_line(
	Fixture      *fixture,
	const gchar  *line,
	gboolean      confirmed,
	GError      **error
){
	g_auto(GStrv) words = ticker_command_line_split(line, NULL);
	TickerCommandLine parse = { NULL, NULL, NULL };
	TickerCommandResult *result;

	g_assert_nonnull(words);
	if (!ticker_command_line_parse(ticker_context_get_commands(fixture->context), (const gchar * const *)words,
			"test", &parse, error))
		return NULL;
	g_assert_nonnull(parse.request);
	ticker_command_request_set_confirmed(parse.request, confirmed);
	result = ticker_context_invoke_sync(fixture->context, parse.request, NULL, error);
	ticker_command_line_clear(&parse);
	return result;
}

static void
ok(
	Fixture     *fixture,
	const gchar *line
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = run_line(fixture, line, TRUE, &error);

	g_assert_no_error(error);
	g_assert_nonnull(result);
}

static TickerAlertRule *
rule(
	const gchar     *name,
	TickerAlertKind  kind,
	const gchar     *symbol,
	gdouble          threshold
){
	TickerAlertRule *self = ticker_alert_rule_new(name, kind, threshold);

	self->symbol = g_strdup(symbol);
	return self;
}

static void
add(
	Fixture         *fixture,
	TickerAlertRule *owned
){
	g_autoptr(TickerAlertRule) self = owned;
	g_autoptr(GError) error = NULL;

	g_assert_true(ticker_alerts_add(fixture->alerts, self, &error));
	g_assert_no_error(error);
	g_assert_cmpint(self->id, >, 0);
}

/* the alerts that fire on @when */
static GPtrArray *
check(
	Fixture     *fixture,
	const gchar *when,
	gboolean     force
){
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	GPtrArray *fired;

	ticker_test_wait_init(&wait);
	ticker_alerts_check_async(fixture->alerts, ticker_context_get_market(fixture->context),
		ticker_context_get_collections(fixture->context), ticker_context_get_ledger(fixture->context), day(when),
		force, NULL, ticker_test_wait_callback, &wait);
	fired = ticker_alerts_check_finish(fixture->alerts, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_nonnull(fired);
	return fired;
}

static TickerAlert *
fired_named(
	GPtrArray   *fired,
	const gchar *name
){
	guint i;

	for (i = 0; i < fired->len; i++) {
		TickerAlert *alert = g_ptr_array_index(fired, i);

		if (g_strcmp0(alert->rule->name, name) == 0)
			return alert;
	}
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Rules
 * ------------------------------------------------------------------------- */

static void
test_rules(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) rules = NULL;
	g_autoptr(TickerAlertRule) found = NULL;
	g_autoptr(TickerAlertRule) twin = NULL;

	(void)data;
	/* stored, the symbol normalized, sorted by name */
	add(fixture, rule("zeta", TICKER_ALERT_PRICE_ABOVE, " ko ", 60));
	add(fixture, rule("Alpha", TICKER_ALERT_YIELD_ABOVE, "O", 0.04));
	g_assert_cmpuint(fixture->changes, ==, 2);
	g_assert_cmpuint(fixture->events, ==, 2);
	rules = ticker_alerts_list(fixture->alerts, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(rules->len, ==, 2);
	g_assert_cmpstr(((TickerAlertRule *)g_ptr_array_index(rules, 0))->name, ==, "Alpha");
	found = ticker_alerts_find(fixture->alerts, "ZETA", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(found->symbol, ==, "KO");
	g_assert_cmpint(found->kind, ==, TICKER_ALERT_PRICE_ABOVE);
	g_assert_cmpfloat(found->threshold, ==, 60);
	g_assert_true(found->enabled);
	g_assert_cmpint(found->last_fired, ==, TICKER_DAY_NONE);
	g_assert_null(found->notify);

	/* names are unique, in any case */
	twin = rule("ALPHA", TICKER_ALERT_PRICE_BELOW, "KO", 1);
	g_assert_false(ticker_alerts_add(fixture->alerts, twin, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);

	/* disabled, enabled, deleted; unknown names are not found */
	g_assert_true(ticker_alerts_set_enabled(fixture->alerts, "zeta", FALSE, &error));
	g_clear_pointer(&found, ticker_alert_rule_unref);
	found = ticker_alerts_find(fixture->alerts, "zeta", NULL);
	g_assert_false(found->enabled);
	g_assert_true(ticker_alerts_set_enabled(fixture->alerts, "zeta", TRUE, &error));
	g_assert_true(ticker_alerts_delete(fixture->alerts, "zeta", &error));
	g_assert_no_error(error);
	g_assert_null(ticker_alerts_find(fixture->alerts, "zeta", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(ticker_alerts_delete(fixture->alerts, "zeta", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(ticker_alerts_set_enabled(fixture->alerts, "nope", TRUE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_assert_cmpuint(fixture->changes, ==, 5);
}

/* each kind refuses what makes no sense for it */
static void
test_validation(
	Fixture       *fixture,
	gconstpointer  data
){
	struct
	{
		const gchar     *name;
		TickerAlertKind  kind;
		const gchar     *symbol;
		const gchar     *portfolio;
		gdouble          threshold;
		const gchar     *says;
	} bad[] = {
		{ "  ", TICKER_ALERT_PRICE_ABOVE, "KO", NULL, 1, "needs a name" },
		{ "a", TICKER_ALERT_PRICE_ABOVE, NULL, NULL, 1, "needs a symbol" },
		{ "a", TICKER_ALERT_PRICE_ABOVE, "not a symbol!", NULL, 1, "needs a symbol" },
		{ "a", TICKER_ALERT_PRICE_BELOW, "KO", NULL, 0, "above 0" },
		{ "a", TICKER_ALERT_CHANGE_BEYOND, "KO", NULL, -2, "above 0" },
		{ "a", TICKER_ALERT_EX_DIVIDEND_WITHIN, "KO", NULL, 0, "above 0" },
		{ "a", TICKER_ALERT_YIELD_ABOVE, "KO", NULL, 5, "fraction" },
		{ "a", TICKER_ALERT_YIELD_ABOVE, "KO", NULL, 0, "fraction" },
		{ "a", TICKER_ALERT_DRIFT_BEYOND, "KO", NULL, 5, "needs a portfolio" },
		{ "a", TICKER_ALERT_PRICE_ABOVE, "KO", NULL, NAN, "must be a number" },
		{ "a", TICKER_ALERT_PRICE_ABOVE, "KO", NULL, INFINITY, "must be a number" },
	};
	guint i;

	(void)data;
	for (i = 0; i < G_N_ELEMENTS(bad); i++) {
		g_autoptr(TickerAlertRule) self = rule(bad[i].name, bad[i].kind, bad[i].symbol, bad[i].threshold);
		g_autoptr(GError) error = NULL;

		self->portfolio = g_strdup(bad[i].portfolio);
		g_assert_false(ticker_alerts_add(fixture->alerts, self, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_assert_nonnull(strstr(error->message, bad[i].says));
	}
	g_assert_cmpuint(fixture->changes, ==, 0);
}

/* ---------------------------------------------------------------------------
 * Checking
 * ------------------------------------------------------------------------- */

static void
test_check(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(TickerAlertRule) stored = NULL;
	TickerAlert *alert;

	(void)data;
	/* the demo market on the anchor: KO 70.20, EPD down 2.67%, KO ex-dividend 2026-12-15 */
	add(fixture, rule("ko-high", TICKER_ALERT_PRICE_ABOVE, "KO", 60));
	add(fixture, rule("ko-low", TICKER_ALERT_PRICE_BELOW, "KO", 60));
	add(fixture, rule("ko-cheap", TICKER_ALERT_PRICE_BELOW, "KO", 80));
	add(fixture, rule("epd-move", TICKER_ALERT_CHANGE_BEYOND, "EPD", 2));
	add(fixture, rule("epd-calm", TICKER_ALERT_CHANGE_BEYOND, "EPD", 5));
	add(fixture, rule("ko-ex", TICKER_ALERT_EX_DIVIDEND_WITHIN, "KO", 30));
	add(fixture, rule("ko-ex-soon", TICKER_ALERT_EX_DIVIDEND_WITHIN, "KO", 3));
	add(fixture, rule("o-yield", TICKER_ALERT_YIELD_ABOVE, "O", 0.02));
	add(fixture, rule("o-rich", TICKER_ALERT_YIELD_ABOVE, "O", 0.5));
	add(fixture, rule("ghost", TICKER_ALERT_PRICE_ABOVE, "ZZZZQ", 1));

	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 5);
	alert = fired_named(fired, "ko-high");
	g_assert_nonnull(alert);
	g_assert_cmpfloat_with_epsilon(alert->value, 70.2, 1e-9);
	g_assert_cmpstr(alert->message, ==, "KO is at 70.2, above 60");
	g_assert_cmpint(alert->day, ==, day(ANCHOR));
	g_assert_nonnull(fired_named(fired, "ko-cheap"));
	alert = fired_named(fired, "epd-move");
	g_assert_nonnull(alert);
	g_assert_cmpfloat(alert->value, <, -2);
	g_assert_nonnull(strstr(alert->message, "EPD moved -2.67% today"));
	alert = fired_named(fired, "ko-ex");
	g_assert_nonnull(alert);
	g_assert_cmpfloat(alert->value, ==, 13);
	g_assert_nonnull(strstr(alert->message, "2026-12-15"));
	alert = fired_named(fired, "o-yield");
	g_assert_nonnull(alert);
	g_assert_cmpfloat(alert->value, >, 0.02);
	g_assert_cmpfloat(alert->value, <, 0.5);

	/* the day is stored */
	stored = ticker_alerts_find(fixture->alerts, "ko-high", NULL);
	g_assert_cmpint(stored->last_fired, ==, day(ANCHOR));
	g_clear_pointer(&stored, ticker_alert_rule_unref);
	stored = ticker_alerts_find(fixture->alerts, "ko-low", NULL);
	g_assert_cmpint(stored->last_fired, ==, TICKER_DAY_NONE);

	/* once a day; forced, again */
	g_clear_pointer(&fired, g_ptr_array_unref);
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 0);
	g_clear_pointer(&fired, g_ptr_array_unref);
	fired = check(fixture, ANCHOR, TRUE);
	g_assert_cmpuint(fired->len, ==, 5);

	/* disabled rules are skipped, forced or not */
	g_assert_true(ticker_alerts_set_enabled(fixture->alerts, "ko-high", FALSE, NULL));
	g_clear_pointer(&fired, g_ptr_array_unref);
	fired = check(fixture, ANCHOR, TRUE);
	g_assert_cmpuint(fired->len, ==, 4);
	g_assert_null(fired_named(fired, "ko-high"));
}

/* nothing to check, or nothing that fires */
static void
test_check_empty(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) fired = NULL;

	(void)data;
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 0);
	g_clear_pointer(&fired, g_ptr_array_unref);

	/* an ex-day further off than the threshold does not fire */
	add(fixture, rule("ko-ex", TICKER_ALERT_EX_DIVIDEND_WITHIN, "KO", 1));
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 0);
}

static void
test_drift(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(TickerAlertRule) drift = ticker_alert_rule_new("rebalance", TICKER_ALERT_DRIFT_BEYOND, 5);
	g_autoptr(TickerAlertRule) gone = ticker_alert_rule_new("gone", TICKER_ALERT_DRIFT_BEYOND, 5);
	TickerAlert *alert;

	(void)data;
	ok(fixture, "portfolio create Model --target A=50%:symbols:KO --target B=50%:rest");
	drift->portfolio = g_strdup("Model");
	gone->portfolio = g_strdup("Deleted");
	g_assert_true(ticker_alerts_add(fixture->alerts, drift, NULL));
	g_assert_true(ticker_alerts_add(fixture->alerts, gone, NULL));

	/* an empty portfolio has nothing to drift */
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 0);

	/* 7020 of KO against 590-odd of O: far from 50/50 */
	ok(fixture, "portfolio hold Model KO --quantity 100");
	ok(fixture, "portfolio hold Model O --quantity 10");
	g_clear_pointer(&fired, g_ptr_array_unref);
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 1);
	alert = g_ptr_array_index(fired, 0);
	g_assert_cmpstr(alert->rule->name, ==, "rebalance");
	g_assert_cmpfloat(fabs(alert->value), >, 30);
	g_assert_nonnull(strstr(alert->message, "Model: the "));

	/* balanced, it stays quiet */
	ok(fixture, "portfolio hold Model KO --quantity 0");
	ok(fixture, "portfolio hold Model PEP --quantity 1");
	g_clear_pointer(&fired, g_ptr_array_unref);
	fired = check(fixture, "2026-12-03", FALSE);
	g_assert_null(fired_named(fired, "gone"));
}

/* ---------------------------------------------------------------------------
 * Notify
 * ------------------------------------------------------------------------- */

static gchar *
wait_for_file(
	const gchar *path
){
	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	gchar *contents = NULL;

	while (g_get_monotonic_time() < deadline) {
		if (g_file_get_contents(path, &contents, NULL, NULL) && strchr(contents, '\n') != NULL)
			return contents;
		g_clear_pointer(&contents, g_free);
		g_usleep(20000);
	}
	return NULL;
}

static void
test_notify(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *dir = g_dir_make_tmp("ticker-alerts-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename(dir, "out", NULL);
	g_autofree gchar *quoted = g_shell_quote(path);
	g_autofree gchar *script = g_strdup_printf("printf '%%s|%%s|%%s|%%s\\n' \"$TICKER_ALERT_NAME\" "
		"\"$TICKER_ALERT_SYMBOL\" \"$TICKER_ALERT_VALUE\" \"$1\" > %s", quoted);
	g_autofree gchar *quoted_script = g_shell_quote(script);
	g_autoptr(TickerAlertRule) self = rule("ko-high", TICKER_ALERT_PRICE_ABOVE, "KO", 60);
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *written = NULL;
	TickerAlert *alert;

	(void)data;
	self->notify = g_strdup_printf("sh -c %s sh", quoted_script);
	g_assert_true(ticker_alerts_add(fixture->alerts, self, NULL));
	fired = check(fixture, ANCHOR, FALSE);
	g_assert_cmpuint(fired->len, ==, 1);
	alert = g_ptr_array_index(fired, 0);
	g_assert_cmpstr(alert->rule->notify, ==, self->notify);
	g_assert_true(ticker_alert_notify(alert, &error));
	g_assert_no_error(error);
	written = wait_for_file(path);
	g_assert_cmpstr(written, ==, "ko-high|KO|70.2|KO is at 70.2, above 60\n");

	/* a command that cannot be parsed, or run */
	g_free(alert->rule->notify);
	alert->rule->notify = g_strdup("sh -c 'unbalanced");
	g_assert_false(ticker_alert_notify(alert, &error));
	g_assert_nonnull(error);
	g_assert_true(g_str_has_prefix(error->message, "alert ko-high: notify: "));
	g_clear_error(&error);
	g_free(alert->rule->notify);
	alert->rule->notify = g_strdup("/nonexistent/libreticker-notify");
	g_assert_false(ticker_alert_notify(alert, &error));
	g_assert_nonnull(error);
	g_clear_error(&error);

	/* no command: nothing to do */
	g_clear_pointer(&alert->rule->notify, g_free);
	g_assert_true(ticker_alert_notify(alert, &error));
	g_assert_no_error(error);
	g_unlink(path);
	g_rmdir(dir);
}

/* ---------------------------------------------------------------------------
 * Commands
 * ------------------------------------------------------------------------- */

static void
test_commands(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	LqlTable *table;

	(void)data;
	ok(fixture, "alert add ko-high --kind price-above --symbol ko --threshold 60");
	ok(fixture, "alert add drift --kind drift-beyond --portfolio Bridge --threshold 5 --notify 'receipt-print'");

	/* refused: a missing threshold, a bad kind, a duplicate */
	result = run_line(fixture, "alert add x --kind price-above --symbol KO", TRUE, &error);
	g_assert_null(result);
	g_assert_nonnull(error);
	g_clear_error(&error);
	result = run_line(fixture, "alert add x --kind sideways --symbol KO --threshold 1", TRUE, &error);
	g_assert_null(result);
	g_assert_nonnull(error);
	g_clear_error(&error);
	result = run_line(fixture, "alert add KO-HIGH --kind price-above --symbol KO --threshold 1", TRUE, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);

	/* the list */
	result = run_line(fixture, "alert list", TRUE, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "alert")), ==, "drift");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "watches")), ==, "Bridge");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 1), "watches")), ==, "KO");
	g_assert_true(lql_value_is_null(lql_record_get(lql_table_get_row(table, 1), "last_fired")));
	g_clear_pointer(&result, ticker_command_result_unref);

	/* checking fires KO once (the Bridge portfolio does not exist) */
	result = run_line(fixture, "alert check --today " ANCHOR, TRUE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(ticker_command_result_get_table(result)), ==, 1);
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "alert check --today " ANCHOR, TRUE, &error);
	g_assert_cmpuint(lql_table_get_n_rows(ticker_command_result_get_table(result)), ==, 0);
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "alert check --force --today " ANCHOR, TRUE, &error);
	g_assert_cmpuint(lql_table_get_n_rows(ticker_command_result_get_table(result)), ==, 1);
	g_clear_pointer(&result, ticker_command_result_unref);

	/* disable, enable */
	ok(fixture, "alert disable ko-high");
	result = run_line(fixture, "alert check --force --today " ANCHOR, TRUE, &error);
	g_assert_cmpuint(lql_table_get_n_rows(ticker_command_result_get_table(result)), ==, 0);
	g_clear_pointer(&result, ticker_command_result_unref);
	ok(fixture, "alert enable ko-high");

	/* deleting asks for confirmation */
	result = run_line(fixture, "alert delete ko-high", FALSE, &error);
	g_assert_null(result);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIRMATION_REQUIRED);
	g_clear_error(&error);
	ok(fixture, "alert delete ko-high");
	result = run_line(fixture, "alert delete ko-high", TRUE, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/alerts/rules", test_rules);
	ADD("/alerts/validation", test_validation);
	ADD("/alerts/check", test_check);
	ADD("/alerts/check-empty", test_check_empty);
	ADD("/alerts/drift", test_drift);
	ADD("/alerts/notify", test_notify);
	ADD("/alerts/commands", test_commands);
#undef ADD
	return g_test_run();
}
