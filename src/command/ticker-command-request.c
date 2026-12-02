/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-request.c - a request to run a command.
 */

#include <string.h>

#include "ticker.h"

typedef struct
{
	gchar    *name;
	GValue    value;
	gboolean  is_text;   /* text to convert to the parameter's type */
} RequestArg;

/**
 * TickerCommandRequest:
 *
 * A reference-counted request: a command name, arguments in the order
 * they were given, whether a destructive command is confirmed, and where
 * the request came from ("cli", "gtk", "mcp").
 */
struct _TickerCommandRequest
{
	gatomicrefcount ref_count;
	gchar          *command;
	GPtrArray      *args;       /* RequestArg */
	gboolean        confirmed;
	gchar          *origin;
};

G_DEFINE_BOXED_TYPE(TickerCommandRequest, ticker_command_request, ticker_command_request_ref,
	ticker_command_request_unref)

static void
request_arg_free(
	gpointer data
){
	RequestArg *arg;

	arg = data;
	g_free(arg->name);
	if (G_IS_VALUE(&arg->value))
		g_value_unset(&arg->value);
	g_free(arg);
}

/* the argument named @name, or NULL; names compare with '-' as '_' */
static RequestArg *
find_arg(
	TickerCommandRequest *self,
	const gchar          *name
){
	g_autofree gchar *canonical = NULL;
	guint i;

	canonical = g_strdelimit(g_strdup(name), "-", '_');
	for (i = 0; i < self->args->len; i++) {
		RequestArg *arg;

		arg = g_ptr_array_index(self->args, i);
		if (strcmp(arg->name, canonical) == 0)
			return arg;
	}
	return NULL;
}

/* removes the argument named @name, if any */
static void
remove_arg(
	TickerCommandRequest *self,
	const gchar          *name
){
	RequestArg *arg;

	arg = find_arg(self, name);
	if (arg != NULL)
		g_ptr_array_remove(self->args, arg);
}

/* the argument named @name, emptied for a new value, created if needed */
static RequestArg *
reset_arg(
	TickerCommandRequest *self,
	const gchar          *name
){
	RequestArg *arg;

	arg = find_arg(self, name);
	if (arg != NULL) {
		g_value_unset(&arg->value);
		return arg;
	}
	arg = g_new0(RequestArg, 1);
	arg->name = g_strdelimit(g_strdup(name), "-", '_');
	g_ptr_array_add(self->args, arg);
	return arg;
}

/**
 * ticker_command_request_new:
 * @command: the command name ("quote.get")
 *
 * Returns: (transfer full): an empty request
 */
TickerCommandRequest *
ticker_command_request_new(
	const gchar *command
){
	TickerCommandRequest *self;

	g_return_val_if_fail(command != NULL, NULL);

	self = g_new0(TickerCommandRequest, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->command = g_strdup(command);
	self->args = g_ptr_array_new_with_free_func(request_arg_free);
	self->origin = g_strdup("api");
	return self;
}

/**
 * ticker_command_request_ref:
 * @self: a request
 *
 * Returns: (transfer full): @self
 */
TickerCommandRequest *
ticker_command_request_ref(
	TickerCommandRequest *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_command_request_unref:
 * @self: (transfer full) (nullable): a request
 *
 * Drops a reference.
 */
void
ticker_command_request_unref(
	TickerCommandRequest *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->command);
	g_ptr_array_unref(self->args);
	g_free(self->origin);
	g_free(self);
}

/**
 * ticker_command_request_get_command:
 * @self: a request
 *
 * Returns: (transfer none): the command name
 */
const gchar *
ticker_command_request_get_command(
	TickerCommandRequest *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->command;
}

/**
 * ticker_command_request_set_text:
 * @self: a request
 * @name: the parameter name
 * @text: its value as text, converted to the parameter's type on invoke
 *
 * Sets an argument from text, as a command line or form gives it.
 */
void
ticker_command_request_set_text(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar          *text
){
	RequestArg *arg;

	g_return_if_fail(self != NULL && name != NULL && text != NULL);

	arg = reset_arg(self, name);
	g_value_init(&arg->value, G_TYPE_STRING);
	g_value_set_string(&arg->value, text);
	arg->is_text = TRUE;
}

/**
 * ticker_command_request_append_text:
 * @self: a request
 * @name: a list parameter's name
 * @text: one more element
 *
 * Adds an element to a list argument (a repeated --symbol, or a
 * positional list), keeping earlier ones.
 */
void
ticker_command_request_append_text(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar          *text
){
	g_autoptr(GStrvBuilder) builder = NULL;
	g_auto(GStrv) items = NULL;
	RequestArg *arg;

	g_return_if_fail(self != NULL && name != NULL && text != NULL);

	builder = g_strv_builder_new();
	arg = find_arg(self, name);
	if (arg != NULL && G_VALUE_HOLDS(&arg->value, G_TYPE_STRV))
		g_strv_builder_addv(builder, (const gchar **)g_value_get_boxed(&arg->value));
	else if (arg != NULL && G_VALUE_HOLDS_STRING(&arg->value))
		g_strv_builder_add(builder, g_value_get_string(&arg->value));
	g_strv_builder_add(builder, text);
	items = g_strv_builder_end(builder);

	arg = reset_arg(self, name);
	g_value_init(&arg->value, G_TYPE_STRV);
	g_value_set_boxed(&arg->value, items);
	arg->is_text = TRUE;
}

/**
 * ticker_command_request_set_value:
 * @self: a request
 * @name: the parameter name
 * @value: a typed value (copied)
 *
 * Sets an argument from a typed value; it must convert to the
 * parameter's type.
 */
void
ticker_command_request_set_value(
	TickerCommandRequest *self,
	const gchar          *name,
	const GValue         *value
){
	RequestArg *arg;

	g_return_if_fail(self != NULL && name != NULL && G_IS_VALUE(value));

	arg = reset_arg(self, name);
	g_value_init(&arg->value, G_VALUE_TYPE(value));
	g_value_copy(value, &arg->value);
	arg->is_text = FALSE;
}

/**
 * ticker_command_request_set_boolean:
 * @self: a request
 * @name: the parameter name
 * @value: the value
 *
 * Sets a boolean argument.
 */
void
ticker_command_request_set_boolean(
	TickerCommandRequest *self,
	const gchar          *name,
	gboolean              value
){
	GValue v = G_VALUE_INIT;

	g_value_init(&v, G_TYPE_BOOLEAN);
	g_value_set_boolean(&v, value);
	ticker_command_request_set_value(self, name, &v);
	g_value_unset(&v);
}

/**
 * ticker_command_request_set_int:
 * @self: a request
 * @name: the parameter name
 * @value: the value
 *
 * Sets a whole-number argument.
 */
void
ticker_command_request_set_int(
	TickerCommandRequest *self,
	const gchar          *name,
	gint64                value
){
	GValue v = G_VALUE_INIT;

	g_value_init(&v, G_TYPE_INT64);
	g_value_set_int64(&v, value);
	ticker_command_request_set_value(self, name, &v);
	g_value_unset(&v);
}

/**
 * ticker_command_request_set_strv:
 * @self: a request
 * @name: the parameter name
 * @value: (array zero-terminated=1): the list
 *
 * Sets a list argument.
 */
void
ticker_command_request_set_strv(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar * const  *value
){
	GValue v = G_VALUE_INIT;

	g_value_init(&v, G_TYPE_STRV);
	g_value_set_boxed(&v, value);
	ticker_command_request_set_value(self, name, &v);
	g_value_unset(&v);
}

/**
 * ticker_command_request_set_from_record:
 * @self: a request
 * @record: arguments by name, as LQL values (from a JSON tool call, a
 *   widget's parameters)
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Sets one argument per field. Strings, numbers and booleans map to their
 * types (numbers as text, so an amount stays exact), arrays of scalars to
 * lists; null fields are skipped; records are refused.
 *
 * Returns: %TRUE when every field could be set
 */
gboolean
ticker_command_request_set_from_record(
	TickerCommandRequest  *self,
	LqlRecord             *record,
	GError               **error
){
	guint i;

	g_return_val_if_fail(self != NULL && record != NULL, FALSE);

	for (i = 0; i < lql_record_get_n_fields(record); i++) {
		const gchar *name;
		LqlValue *value;

		name = lql_record_get_field_name(record, i);
		value = lql_record_get_field_value(record, i);
		switch (lql_value_get_value_type(value)) {
		case LQL_VALUE_TYPE_NULL:
			break;
		case LQL_VALUE_TYPE_BOOLEAN:
			ticker_command_request_set_boolean(self, name, lql_value_get_boolean(value));
			break;
		case LQL_VALUE_TYPE_INT:
		case LQL_VALUE_TYPE_DOUBLE:
		case LQL_VALUE_TYPE_STRING:
		case LQL_VALUE_TYPE_TIMESTAMP: {
			g_autofree gchar *text = ticker_format_value(value);

			ticker_command_request_set_text(self, name, text);
			break;
		}
		case LQL_VALUE_TYPE_ARRAY: {
			GPtrArray *items;
			guint j;

			items = lql_value_get_array(value);
			remove_arg(self, name);
			for (j = 0; j < items->len; j++) {
				g_autofree gchar *text = ticker_format_value(g_ptr_array_index(items, j));

				ticker_command_request_append_text(self, name, text);
			}
			break;
		}
		case LQL_VALUE_TYPE_DURATION:
		case LQL_VALUE_TYPE_RECORD:
		case LQL_VALUE_TYPE_ANY:
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s' cannot be a nested object", name);
			return FALSE;
		}
	}
	return TRUE;
}

/**
 * ticker_command_request_list_args:
 * @self: a request
 *
 * Returns: (transfer full): the argument names, in the order given
 */
GStrv
ticker_command_request_list_args(
	TickerCommandRequest *self
){
	g_autoptr(GStrvBuilder) builder = NULL;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	builder = g_strv_builder_new();
	for (i = 0; i < self->args->len; i++)
		g_strv_builder_add(builder, ((RequestArg *)g_ptr_array_index(self->args, i))->name);
	return g_strv_builder_end(builder);
}

/**
 * ticker_command_request_get_arg:
 * @self: a request
 * @name: an argument name
 * @is_text: (out) (optional): whether the value is text to convert
 *
 * Returns: (transfer none) (nullable): the argument's value
 */
const GValue *
ticker_command_request_get_arg(
	TickerCommandRequest *self,
	const gchar          *name,
	gboolean             *is_text
){
	RequestArg *arg;

	g_return_val_if_fail(self != NULL && name != NULL, NULL);

	arg = find_arg(self, name);
	if (arg == NULL)
		return NULL;
	if (is_text != NULL)
		*is_text = arg->is_text;
	return &arg->value;
}

/**
 * ticker_command_request_set_confirmed:
 * @self: a request
 * @confirmed: whether the person confirmed a destructive command
 *
 * Confirms a destructive request (the CLI's --yes).
 */
void
ticker_command_request_set_confirmed(
	TickerCommandRequest *self,
	gboolean              confirmed
){
	g_return_if_fail(self != NULL);

	self->confirmed = confirmed;
}

/**
 * ticker_command_request_get_confirmed:
 * @self: a request
 *
 * Returns: whether a destructive command is confirmed
 */
gboolean
ticker_command_request_get_confirmed(
	TickerCommandRequest *self
){
	g_return_val_if_fail(self != NULL, FALSE);

	return self->confirmed;
}

/**
 * ticker_command_request_set_origin:
 * @self: a request
 * @origin: the client ("cli", "tui", "gtk", "mcp", "cmacs")
 *
 * Records where the request came from, for logs and authority checks.
 */
void
ticker_command_request_set_origin(
	TickerCommandRequest *self,
	const gchar          *origin
){
	g_return_if_fail(self != NULL && origin != NULL);

	g_free(self->origin);
	self->origin = g_strdup(origin);
}

/**
 * ticker_command_request_get_origin:
 * @self: a request
 *
 * Returns: (transfer none): where the request came from
 */
const gchar *
ticker_command_request_get_origin(
	TickerCommandRequest *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->origin;
}
