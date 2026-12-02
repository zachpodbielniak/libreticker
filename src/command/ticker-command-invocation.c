/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-invocation.c - one running command.
 *
 * The invocation wraps the GTask the registry handed to the caller; it
 * holds the task until the handler completes it, so a handler that runs
 * asynchronously keeps everything it needs alive by keeping the
 * invocation.
 */

#include <stdarg.h>

#include "ticker.h"

struct _TickerCommandInvocation
{
	GObject parent_instance;

	TickerContext        *context;
	TickerCommand        *command;
	TickerCommandRequest *request;
	GHashTable           *args;      /* name -> GValue*, validated, defaults filled */
	GHashTable           *given;     /* names the request set */
	GTask                *task;      /* NULL once completed */
};

G_DEFINE_FINAL_TYPE(TickerCommandInvocation, ticker_command_invocation, G_TYPE_OBJECT)

static void
ticker_command_invocation_dispose(
	GObject *object
){
	TickerCommandInvocation *self;

	self = TICKER_COMMAND_INVOCATION(object);
	/* an invocation dropped without completing would leave its caller
	 * waiting forever: report it as a bug in the handler */
	if (self->task != NULL) {
		g_critical("command '%s' was dropped without completing",
			ticker_command_get_name(self->command));
		g_task_return_new_error(self->task, TICKER_ERROR, TICKER_ERROR_FAILED,
			"the command '%s' did not complete", ticker_command_get_name(self->command));
		g_clear_object(&self->task);
	}
	g_clear_object(&self->context);
	g_clear_object(&self->command);
	g_clear_pointer(&self->request, ticker_command_request_unref);
	g_clear_pointer(&self->args, g_hash_table_unref);
	g_clear_pointer(&self->given, g_hash_table_unref);

	G_OBJECT_CLASS(ticker_command_invocation_parent_class)->dispose(object);
}

static void
ticker_command_invocation_class_init(
	TickerCommandInvocationClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_command_invocation_dispose;
}

static void
ticker_command_invocation_init(
	TickerCommandInvocation *self
){
	(void)self;
}

/**
 * ticker_command_invocation_new: (skip)
 * @context: the context
 * @command: the command
 * @request: the request
 * @args: (transfer none): validated arguments, name to GValue
 * @task: (transfer none): the task to complete
 *
 * Used by the registry. Arguments the request did not set are present
 * with their defaults; ticker_command_invocation_has_arg() tells them
 * apart.
 *
 * Returns: (transfer full): the invocation
 */
TickerCommandInvocation *
ticker_command_invocation_new(
	TickerContext        *context,
	TickerCommand        *command,
	TickerCommandRequest *request,
	GHashTable           *args,
	GTask                *task
){
	TickerCommandInvocation *self;
	g_auto(GStrv) names = NULL;
	guint i;

	self = g_object_new(TICKER_TYPE_COMMAND_INVOCATION, NULL);
	self->context = g_object_ref(context);
	self->command = g_object_ref(command);
	self->request = ticker_command_request_ref(request);
	self->args = g_hash_table_ref(args);
	self->task = g_object_ref(task);
	self->given = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	names = ticker_command_request_list_args(request);
	for (i = 0; names[i] != NULL; i++) {
		GParamSpec *pspec;

		pspec = ticker_command_find_param(command, names[i]);
		if (pspec != NULL)
			g_hash_table_add(self->given, g_strdup(g_param_spec_get_name(pspec)));
	}
	return self;
}

/**
 * ticker_command_invocation_get_context:
 * @self: an invocation
 *
 * Returns: (transfer none): the context to work in
 */
TickerContext *
ticker_command_invocation_get_context(
	TickerCommandInvocation *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), NULL);

	return self->context;
}

/**
 * ticker_command_invocation_get_command:
 * @self: an invocation
 *
 * Returns: (transfer none): the command
 */
TickerCommand *
ticker_command_invocation_get_command(
	TickerCommandInvocation *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), NULL);

	return self->command;
}

/**
 * ticker_command_invocation_get_request:
 * @self: an invocation
 *
 * Returns: (transfer none): the original request
 */
TickerCommandRequest *
ticker_command_invocation_get_request(
	TickerCommandInvocation *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), NULL);

	return self->request;
}

/**
 * ticker_command_invocation_get_cancellable:
 * @self: an invocation
 *
 * Returns: (transfer none) (nullable): the caller's cancellable
 */
GCancellable *
ticker_command_invocation_get_cancellable(
	TickerCommandInvocation *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), NULL);

	return self->task != NULL ? g_task_get_cancellable(self->task) : NULL;
}

/* the validated value of @name; a missing declaration is a bug */
static const GValue *
arg_value(
	TickerCommandInvocation *self,
	const gchar             *name
){
	GParamSpec *pspec;
	const GValue *value;

	pspec = ticker_command_find_param(self->command, name);
	if (pspec == NULL) {
		g_critical("command '%s' has no parameter '%s'", ticker_command_get_name(self->command), name);
		return NULL;
	}
	value = g_hash_table_lookup(self->args, g_param_spec_get_name(pspec));
	return value;
}

/**
 * ticker_command_invocation_has_arg:
 * @self: an invocation
 * @name: a parameter name
 *
 * Returns: %TRUE when the request gave @name (rather than its default)
 */
gboolean
ticker_command_invocation_has_arg(
	TickerCommandInvocation *self,
	const gchar             *name
){
	GParamSpec *pspec;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), FALSE);

	pspec = ticker_command_find_param(self->command, name);
	return pspec != NULL && g_hash_table_contains(self->given, g_param_spec_get_name(pspec));
}

/**
 * ticker_command_invocation_get_string:
 * @self: an invocation
 * @name: a string parameter
 *
 * Returns: (transfer none) (nullable): its value
 */
const gchar *
ticker_command_invocation_get_string(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const GValue *value;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), NULL);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL && G_VALUE_HOLDS_STRING(value), NULL);
	return g_value_get_string(value);
}

/**
 * ticker_command_invocation_get_strv:
 * @self: an invocation
 * @name: a list parameter
 *
 * Returns: (transfer none) (array zero-terminated=1): its value; never
 *   %NULL (an absent list is empty)
 */
const gchar * const *
ticker_command_invocation_get_strv(
	TickerCommandInvocation *self,
	const gchar             *name
){
	static const gchar *empty[] = { NULL };
	const GValue *value;
	const gchar * const *items;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), empty);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL && G_VALUE_HOLDS(value, G_TYPE_STRV), empty);
	items = g_value_get_boxed(value);
	return items != NULL ? items : empty;
}

/**
 * ticker_command_invocation_get_boolean:
 * @self: an invocation
 * @name: a boolean parameter
 *
 * Returns: its value
 */
gboolean
ticker_command_invocation_get_boolean(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const GValue *value;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), FALSE);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL && G_VALUE_HOLDS_BOOLEAN(value), FALSE);
	return g_value_get_boolean(value);
}

/**
 * ticker_command_invocation_get_int:
 * @self: an invocation
 * @name: an int or int64 parameter
 *
 * Returns: its value
 */
gint64
ticker_command_invocation_get_int(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const GValue *value;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), 0);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL, 0);
	if (G_VALUE_HOLDS_INT(value))
		return g_value_get_int(value);
	g_return_val_if_fail(G_VALUE_HOLDS_INT64(value), 0);
	return g_value_get_int64(value);
}

/**
 * ticker_command_invocation_get_double:
 * @self: an invocation
 * @name: a double parameter
 *
 * Returns: its value
 */
gdouble
ticker_command_invocation_get_double(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const GValue *value;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), 0.0);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL && G_VALUE_HOLDS_DOUBLE(value), 0.0);
	return g_value_get_double(value);
}

/**
 * ticker_command_invocation_get_enum:
 * @self: an invocation
 * @name: an enum parameter
 *
 * Returns: its value
 */
gint
ticker_command_invocation_get_enum(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const GValue *value;

	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), 0);

	value = arg_value(self, name);
	g_return_val_if_fail(value != NULL && G_VALUE_HOLDS_ENUM(value), 0);
	return g_value_get_enum(value);
}

/**
 * ticker_command_invocation_get_day:
 * @self: an invocation
 * @name: a %TICKER_PARAM_KIND_DAY parameter
 *
 * Returns: the day, or %TICKER_DAY_NONE when absent
 */
TickerDay
ticker_command_invocation_get_day(
	TickerCommandInvocation *self,
	const gchar             *name
){
	const gchar *text;

	text = ticker_command_invocation_get_string(self, name);
	if (text == NULL || *text == '\0')
		return TICKER_DAY_NONE;
	/* a given value arrives as ISO; a default may be relative ("-1y", "today") */
	return ticker_day_parse_relative(text, ticker_day_today(), NULL);
}

/**
 * ticker_command_invocation_get_decimal:
 * @self: an invocation
 * @name: a %TICKER_PARAM_KIND_DECIMAL parameter
 * @value: (out caller-allocates): the amount
 *
 * Returns: %FALSE when absent
 */
gboolean
ticker_command_invocation_get_decimal(
	TickerCommandInvocation *self,
	const gchar             *name,
	TickerDecimal           *value
){
	const gchar *text;

	g_return_val_if_fail(value != NULL, FALSE);

	text = ticker_command_invocation_get_string(self, name);
	if (text == NULL || *text == '\0')
		return FALSE;
	return ticker_decimal_parse(text, value, NULL);
}

/**
 * ticker_command_invocation_return_result:
 * @self: an invocation
 * @result: (transfer full): the result
 *
 * Completes the invocation successfully.
 */
void
ticker_command_invocation_return_result(
	TickerCommandInvocation *self,
	TickerCommandResult     *result
){
	GTask *task;

	g_return_if_fail(TICKER_IS_COMMAND_INVOCATION(self));
	g_return_if_fail(result != NULL);
	g_return_if_fail(self->task != NULL);

	task = g_steal_pointer(&self->task);
	g_task_return_pointer(task, result, (GDestroyNotify)ticker_command_result_unref);
	g_object_unref(task);
}

/**
 * ticker_command_invocation_return_error:
 * @self: an invocation
 * @error: (transfer full): the error
 *
 * Completes the invocation with an error.
 */
void
ticker_command_invocation_return_error(
	TickerCommandInvocation *self,
	GError                  *error
){
	GTask *task;

	g_return_if_fail(TICKER_IS_COMMAND_INVOCATION(self));
	g_return_if_fail(error != NULL);
	g_return_if_fail(self->task != NULL);

	task = g_steal_pointer(&self->task);
	g_task_return_error(task, error);
	g_object_unref(task);
}

/**
 * ticker_command_invocation_return_new_error:
 * @self: an invocation
 * @code: a #TickerError code
 * @format: a printf format for the message
 * @...: its arguments
 *
 * Completes the invocation with a new %TICKER_ERROR.
 */
void
ticker_command_invocation_return_new_error(
	TickerCommandInvocation *self,
	gint                     code,
	const gchar             *format,
	...
){
	va_list args;
	GError *error;

	va_start(args, format);
	error = g_error_new_valist(TICKER_ERROR, code, format, args);
	va_end(args);
	ticker_command_invocation_return_error(self, error);
}

/**
 * ticker_command_invocation_is_completed:
 * @self: an invocation
 *
 * Returns: whether a result or error was returned
 */
gboolean
ticker_command_invocation_is_completed(
	TickerCommandInvocation *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND_INVOCATION(self), TRUE);

	return self->task == NULL;
}
