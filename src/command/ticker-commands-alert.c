/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-alert.c - alert rules: list, add, delete, enable,
 * disable, check.
 *
 * Rules are stored by TickerAlerts; checking runs every enabled rule that
 * has not fired today (all of them with --force) and lists what fired;
 * --notify also runs each fired rule's notify command, as the daemon does
 * on its schedule.
 */

#include <math.h>
#include <string.h>

#include "ticker-commands-private.h"

static TickerAlerts *
alerts_of(
	TickerCommandInvocation *invocation
){
	return ticker_context_get_alerts(ticker_command_invocation_get_context(invocation));
}

static void
add_rule_columns(
	LqlTable *table
){
	lql_table_add_column(table, "alert", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "watches", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "threshold", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "enabled", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "last_fired", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "notify", LQL_VALUE_TYPE_STRING);
}

static LqlRecord *
rule_row(
	TickerAlertRule *rule
){
	LqlRecord *row = lql_record_new();

	lql_record_take(row, "alert", lql_value_new_string(rule->name));
	lql_record_take(row, "kind", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_ALERT_KIND, rule->kind)));
	lql_record_take(row, "watches", lql_value_new_string(rule->symbol != NULL ? rule->symbol :
		rule->portfolio != NULL ? rule->portfolio : ""));
	lql_record_take(row, "threshold", lql_value_new_double(rule->threshold));
	lql_record_take(row, "enabled", lql_value_new_boolean(rule->enabled));
	lql_record_take(row, "last_fired", ticker_day_is_valid(rule->last_fired) ?
		lql_value_new_timestamp(ticker_day_to_unix_usec(rule->last_fired)) : lql_value_new_null());
	lql_record_take(row, "notify", rule->notify != NULL ? lql_value_new_string(rule->notify) : lql_value_new_null());
	return row;
}

static void
alert_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) rules = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	GError *error = NULL;
	guint i;

	(void)user_data;
	rules = ticker_alerts_list(alerts_of(invocation), &error);
	if (rules == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	add_rule_columns(table);
	for (i = 0; i < rules->len; i++)
		lql_table_take_row(table, rule_row(g_ptr_array_index(rules, i)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
alert_add_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerAlertRule) rule = NULL;
	g_autofree gchar *message = NULL;
	TickerDecimal threshold;
	GError *error = NULL;

	(void)user_data;
	if (!ticker_command_invocation_get_decimal(invocation, "threshold", &threshold)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT, "--threshold is needed");
		return;
	}
	rule = ticker_alert_rule_new(ticker_command_invocation_get_string(invocation, "alert"),
		(TickerAlertKind)ticker_command_invocation_get_enum(invocation, "kind"), ticker_decimal_to_double(&threshold));
	rule->symbol = g_strdup(ticker_command_invocation_get_string(invocation, "symbol"));
	rule->portfolio = g_strdup(ticker_command_invocation_get_string(invocation, "portfolio"));
	rule->notify = g_strdup(ticker_command_invocation_get_string(invocation, "notify"));
	if (!ticker_alerts_add(alerts_of(invocation), rule, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("added the alert '%s'", rule->name);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

static void
alert_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "alert");
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!ticker_alerts_delete(alerts_of(invocation), name, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("deleted the alert '%s'", name);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* enable or disable, as user_data says */
static void
alert_enable_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "alert");
	gboolean enabled = GPOINTER_TO_INT(user_data);
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	if (!ticker_alerts_set_enabled(alerts_of(invocation), name, enabled, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("%s the alert '%s'", enabled ? "enabled" : "disabled", name);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

static void
checked(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	g_auto(GStrv) failures = NULL;
	TickerCommandResult *answer;
	GError *error = NULL;
	guint i;

	fired = ticker_context_check_alerts_finish(TICKER_CONTEXT(source), result, &failures, &error);
	if (fired == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	lql_table_add_column(table, "alert", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "message", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < fired->len; i++) {
		TickerAlert *alert = g_ptr_array_index(fired, i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "alert", lql_value_new_string(alert->rule->name));
		lql_record_take(row, "kind", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_ALERT_KIND,
			alert->rule->kind)));
		lql_record_take(row, "value", lql_value_new_double(alert->value));
		lql_record_take(row, "message", lql_value_new_string(alert->message));
		lql_table_take_row(table, row);
	}
	answer = ticker_command_result_new_table(table);
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
alert_check_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_context_check_alerts_async(ticker_command_invocation_get_context(invocation),
		ticker_command_invocation_get_day(invocation, "today"), ticker_command_invocation_get_boolean(invocation, "force"),
		ticker_command_invocation_get_boolean(invocation, "notify"), ticker_command_invocation_get_cancellable(invocation),
		checked, g_object_ref(invocation));
}

static void
add_name(
	TickerCommand *command
){
	ticker_command_add_string(command, "alert", "The alert's name", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
}

void
ticker_commands_register_alert(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("alert.list", "List the alerts", TICKER_COMMAND_FLAG_READ_ONLY, alert_list_run, NULL,
		NULL);
	ticker_command_set_description(command,
		"Every alert rule: what it watches, its threshold, whether it is enabled, when it last fired and the "
		"command it runs.");
	ticker_command_add_example(command, "libreticker alert list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("alert.add", "Add an alert", TICKER_COMMAND_FLAG_MUTATES, alert_add_run, NULL, NULL);
	ticker_command_set_description(command,
		"Adds an alert rule. price-above, price-below: a price; change-beyond: a day's move in percent, either "
		"way; yield-above: a forward yield as a fraction (0.05); ex-dividend-within: days to the next ex-day; "
		"drift-beyond: a portfolio's sleeve drift in percent points. --notify names a command run when it "
		"fires, with the message as its last argument (the daemon runs it; so does alert check --notify).");
	add_name(command);
	ticker_command_add_enum(command, "kind", "price-above, price-below, change-beyond, yield-above, "
		"ex-dividend-within or drift-beyond", TICKER_PARAM_FLAG_REQUIRED, TICKER_TYPE_ALERT_KIND,
		TICKER_ALERT_PRICE_ABOVE);
	ticker_command_add_string(command, "threshold", "The threshold", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_REQUIRED, NULL);
	ticker_command_add_string(command, "symbol", "The symbol watched", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "portfolio", "The portfolio watched (drift-beyond)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "notify", "A command to run when it fires", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker alert add o-cheap --kind price-below --symbol O --threshold 52");
	ticker_command_add_example(command, "libreticker alert add ko-ex --kind ex-dividend-within --symbol KO "
		"--threshold 7 --notify receipt-print");
	ticker_command_add_example(command, "libreticker alert add rebalance --kind drift-beyond --portfolio Bridge "
		"--threshold 5 --notify 'notify-send libreticker'");
	ticker_commands_add(registry, command);

	command = ticker_command_new("alert.delete", "Delete an alert",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, alert_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes an alert rule.");
	add_name(command);
	ticker_command_add_example(command, "libreticker --yes alert delete o-cheap");
	ticker_commands_add(registry, command);

	command = ticker_command_new("alert.enable", "Enable an alert", TICKER_COMMAND_FLAG_MUTATES, alert_enable_run,
		GINT_TO_POINTER(TRUE), NULL);
	ticker_command_set_description(command, "Checks an alert again after it was disabled.");
	add_name(command);
	ticker_command_add_example(command, "libreticker alert enable o-cheap");
	ticker_commands_add(registry, command);

	command = ticker_command_new("alert.disable", "Disable an alert", TICKER_COMMAND_FLAG_MUTATES, alert_enable_run,
		GINT_TO_POINTER(FALSE), NULL);
	ticker_command_set_description(command, "Stops checking an alert, keeping it.");
	add_name(command);
	ticker_command_add_example(command, "libreticker alert disable o-cheap");
	ticker_commands_add(registry, command);

	command = ticker_command_new("alert.check", "Check the alerts now",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_NETWORK, alert_check_run, NULL, NULL);
	ticker_command_set_description(command,
		"Checks every enabled alert that has not fired today (all of them with --force) and lists those that "
		"fire; each fires at most once a day. --notify runs their notify commands too.");
	ticker_command_add_boolean(command, "force", "Check alerts that fired today again", FALSE);
	ticker_command_add_boolean(command, "notify", "Run the notify commands of those that fire", FALSE);
	ticker_command_add_string(command, "today", "Check as of this day", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_example(command, "libreticker alert check");
	ticker_command_add_example(command, "libreticker alert check --force --notify");
	ticker_commands_add(registry, command);
}
