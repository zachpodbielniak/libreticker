/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command.c - one operation every client can invoke.
 *
 * Parameter metadata beyond the GParamSpec (kind, flags) is kept as
 * qdata on the spec, so a GPtrArray of specs is the whole description.
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_FLAGS_TYPE(TickerCommandFlags, ticker_command_flags,
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_NONE, "none"),
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_READ_ONLY, "read-only"),
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_MUTATES, "mutates"),
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_NETWORK, "network"),
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_DESTRUCTIVE, "destructive"),
	G_DEFINE_ENUM_VALUE(TICKER_COMMAND_FLAG_LONG_RUNNING, "long-running"))

G_DEFINE_ENUM_TYPE(TickerParamKind, ticker_param_kind,
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_PLAIN, "plain"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_SYMBOL, "symbol"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_SYMBOLS, "symbols"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_DAY, "day"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_DECIMAL, "decimal"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_QUERY, "query"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_KIND_PATH, "path"))

G_DEFINE_FLAGS_TYPE(TickerParamFlags, ticker_param_flags,
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_FLAG_NONE, "none"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_FLAG_REQUIRED, "required"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_FLAG_POSITIONAL, "positional"),
	G_DEFINE_ENUM_VALUE(TICKER_PARAM_FLAG_VERBATIM, "verbatim"))

/* the qdata keys holding a parameter's kind and flags */
static GQuark
param_kind_quark(
	void
){
	return g_quark_from_static_string("ticker-param-kind");
}

static GQuark
param_flags_quark(
	void
){
	return g_quark_from_static_string("ticker-param-flags");
}

struct _TickerCommand
{
	GObject parent_instance;

	gchar              *name;
	gchar              *summary;
	gchar              *description;
	TickerCommandFlags  flags;
	TickerCommandFunc   func;
	gpointer            user_data;
	GDestroyNotify      destroy;
	GPtrArray          *params;     /* GParamSpec, owned */
	GPtrArray          *examples;   /* NULL-terminated */
};

G_DEFINE_FINAL_TYPE(TickerCommand, ticker_command, G_TYPE_OBJECT)

static void
ticker_command_finalize(
	GObject *object
){
	TickerCommand *self;

	self = TICKER_COMMAND(object);
	if (self->destroy != NULL)
		self->destroy(self->user_data);
	g_free(self->name);
	g_free(self->summary);
	g_free(self->description);
	g_ptr_array_unref(self->params);
	g_ptr_array_unref(self->examples);

	G_OBJECT_CLASS(ticker_command_parent_class)->finalize(object);
}

static void
ticker_command_class_init(
	TickerCommandClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_command_finalize;
}

static void
ticker_command_init(
	TickerCommand *self
){
	self->params = g_ptr_array_new_with_free_func((GDestroyNotify)g_param_spec_unref);
	self->examples = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(self->examples, NULL);
}

/**
 * ticker_command_name_is_valid:
 * @name: (nullable): a command name
 *
 * Whether @name is two or more lower_snake_case words joined by dots,
 * such as "quote.get" or "portfolio.add_account".
 *
 * Returns: %TRUE for a valid name
 */
gboolean
ticker_command_name_is_valid(
	const gchar *name
){
	gboolean word_start;
	guint dots;
	const gchar *p;

	if (name == NULL || *name == '\0')
		return FALSE;
	word_start = TRUE;
	dots = 0;
	for (p = name; *p != '\0'; p++) {
		if (*p == '.') {
			if (word_start)
				return FALSE;
			dots++;
			word_start = TRUE;
			continue;
		}
		if (word_start && !g_ascii_islower(*p))
			return FALSE;
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '_')
			return FALSE;
		word_start = FALSE;
	}
	return dots > 0 && !word_start;
}

/**
 * ticker_command_new:
 * @name: a valid dotted name, see ticker_command_name_is_valid()
 * @summary: one line saying what it does
 * @flags: what it touches
 * @func: (scope notified): the handler
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data with the command
 *
 * Returns: (transfer full): the command
 */
TickerCommand *
ticker_command_new(
	const gchar        *name,
	const gchar        *summary,
	TickerCommandFlags  flags,
	TickerCommandFunc   func,
	gpointer            user_data,
	GDestroyNotify      destroy
){
	TickerCommand *self;

	g_return_val_if_fail(ticker_command_name_is_valid(name), NULL);
	g_return_val_if_fail(summary != NULL && func != NULL, NULL);

	self = g_object_new(TICKER_TYPE_COMMAND, NULL);
	self->name = g_strdup(name);
	self->summary = g_strdup(summary);
	self->flags = flags;
	self->func = func;
	self->user_data = user_data;
	self->destroy = destroy;
	return self;
}

/**
 * ticker_command_get_name:
 * @self: a command
 *
 * Returns: (transfer none): the dotted name
 */
const gchar *
ticker_command_get_name(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return self->name;
}

/**
 * ticker_command_get_summary:
 * @self: a command
 *
 * Returns: (transfer none): the one-line summary
 */
const gchar *
ticker_command_get_summary(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return self->summary;
}

/**
 * ticker_command_get_description:
 * @self: a command
 *
 * Returns: (transfer none) (nullable): the longer help
 */
const gchar *
ticker_command_get_description(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return self->description;
}

/**
 * ticker_command_set_description:
 * @self: a command
 * @description: (nullable): longer help, plain text
 *
 * Sets the help shown by `libreticker <command> --help` and in the
 * generated reference.
 */
void
ticker_command_set_description(
	TickerCommand *self,
	const gchar   *description
){
	g_return_if_fail(TICKER_IS_COMMAND(self));

	g_free(self->description);
	self->description = g_strdup(description);
}

/**
 * ticker_command_dup_category:
 * @self: a command
 *
 * Returns: (transfer full): the first word of the name ("quote")
 */
gchar *
ticker_command_dup_category(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return g_strndup(self->name, strcspn(self->name, "."));
}

/**
 * ticker_command_get_flags:
 * @self: a command
 *
 * Returns: what the command touches
 */
TickerCommandFlags
ticker_command_get_flags(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), TICKER_COMMAND_FLAG_NONE);

	return self->flags;
}

/**
 * ticker_command_add_example:
 * @self: a command
 * @example: a full command line, as typed ("libreticker quote get SCHD O")
 *
 * Adds an example for help output and the reference.
 */
void
ticker_command_add_example(
	TickerCommand *self,
	const gchar   *example
){
	g_return_if_fail(TICKER_IS_COMMAND(self));
	g_return_if_fail(example != NULL);

	g_ptr_array_insert(self->examples, (gint)self->examples->len - 1, g_strdup(example));
}

/**
 * ticker_command_get_examples:
 * @self: a command
 *
 * Returns: (transfer none) (array zero-terminated=1): the examples
 */
const gchar * const *
ticker_command_get_examples(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return (const gchar * const *)self->examples->pdata;
}

/**
 * ticker_command_add_param:
 * @self: a command
 * @pspec: (transfer full): the parameter; a floating reference is sunk
 * @kind: what its value means
 * @flags: whether it is required and/or positional
 *
 * Adds a parameter. Names are unique within a command; the supported
 * value types are string, string list (strv), boolean, int, int64,
 * double and enums.
 */
void
ticker_command_add_param(
	TickerCommand    *self,
	GParamSpec       *pspec,
	TickerParamKind   kind,
	TickerParamFlags  flags
){
	GType type;

	g_return_if_fail(TICKER_IS_COMMAND(self));
	g_return_if_fail(G_IS_PARAM_SPEC(pspec));
	g_return_if_fail(ticker_command_find_param(self, g_param_spec_get_name(pspec)) == NULL);

	type = G_PARAM_SPEC_VALUE_TYPE(pspec);
	g_return_if_fail(type == G_TYPE_STRING || type == G_TYPE_STRV || type == G_TYPE_BOOLEAN ||
		type == G_TYPE_INT || type == G_TYPE_INT64 || type == G_TYPE_DOUBLE ||
		G_TYPE_IS_ENUM(type));

	g_param_spec_ref_sink(pspec);
	g_param_spec_set_qdata(pspec, param_kind_quark(), GINT_TO_POINTER(kind));
	g_param_spec_set_qdata(pspec, param_flags_quark(), GINT_TO_POINTER(flags));
	g_ptr_array_add(self->params, pspec);
}

/**
 * ticker_command_add_string:
 * @self: a command
 * @name: the parameter name (lower_snake_case)
 * @description: what it is, one line
 * @kind: what its value means
 * @flags: whether it is required and/or positional
 * @default_value: (nullable): the value when absent
 *
 * Adds a string parameter.
 */
void
ticker_command_add_string(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamKind   kind,
	TickerParamFlags  flags,
	const gchar      *default_value
){
	ticker_command_add_param(self,
		g_param_spec_string(name, NULL, description, default_value, G_PARAM_READWRITE),
		kind, flags);
}

/**
 * ticker_command_add_strv:
 * @self: a command
 * @name: the parameter name
 * @description: what it is, one line
 * @kind: what each element means (%TICKER_PARAM_KIND_SYMBOLS for symbols)
 * @flags: whether it is required and/or positional
 *
 * Adds a list parameter. On the command line it may be repeated, given
 * comma-separated, or (when positional) take the remaining arguments.
 */
void
ticker_command_add_strv(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamKind   kind,
	TickerParamFlags  flags
){
	ticker_command_add_param(self,
		g_param_spec_boxed(name, NULL, description, G_TYPE_STRV, G_PARAM_READWRITE),
		kind, flags);
}

/**
 * ticker_command_add_boolean:
 * @self: a command
 * @name: the parameter name
 * @description: what it is, one line
 * @default_value: the value when absent
 *
 * Adds an optional boolean parameter (a switch on the command line).
 */
void
ticker_command_add_boolean(
	TickerCommand *self,
	const gchar   *name,
	const gchar   *description,
	gboolean       default_value
){
	ticker_command_add_param(self,
		g_param_spec_boolean(name, NULL, description, default_value, G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE);
}

/**
 * ticker_command_add_int:
 * @self: a command
 * @name: the parameter name
 * @description: what it is, one line
 * @flags: whether it is required and/or positional
 * @minimum: the smallest value accepted
 * @maximum: the largest value accepted
 * @default_value: the value when absent
 *
 * Adds a whole-number parameter.
 */
void
ticker_command_add_int(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	gint64            minimum,
	gint64            maximum,
	gint64            default_value
){
	ticker_command_add_param(self,
		g_param_spec_int64(name, NULL, description, minimum, maximum, default_value,
			G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, flags);
}

/**
 * ticker_command_add_double:
 * @self: a command
 * @name: the parameter name
 * @description: what it is, one line
 * @flags: whether it is required and/or positional
 * @minimum: the smallest value accepted
 * @maximum: the largest value accepted
 * @default_value: the value when absent
 *
 * Adds a floating-point parameter (an estimate or ratio; amounts are
 * %TICKER_PARAM_KIND_DECIMAL strings).
 */
void
ticker_command_add_double(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	gdouble           minimum,
	gdouble           maximum,
	gdouble           default_value
){
	ticker_command_add_param(self,
		g_param_spec_double(name, NULL, description, minimum, maximum, default_value,
			G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, flags);
}

/**
 * ticker_command_add_enum:
 * @self: a command
 * @name: the parameter name
 * @description: what it is, one line
 * @flags: whether it is required and/or positional
 * @enum_type: the enum; values are given by nick
 * @default_value: the value when absent
 *
 * Adds a choice parameter.
 */
void
ticker_command_add_enum(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	GType             enum_type,
	gint              default_value
){
	ticker_command_add_param(self,
		g_param_spec_enum(name, NULL, description, enum_type, default_value, G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, flags);
}

/**
 * ticker_command_get_params:
 * @self: a command
 *
 * Returns: (transfer none) (element-type GParamSpec): the parameters, in
 *   declaration order
 */
GPtrArray *
ticker_command_get_params(
	TickerCommand *self
){
	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	return self->params;
}

/**
 * ticker_command_find_param:
 * @self: a command
 * @name: a parameter name; '-' is read as '_'
 *
 * Returns: (transfer none) (nullable): the parameter
 */
GParamSpec *
ticker_command_find_param(
	TickerCommand *self,
	const gchar   *name
){
	g_autofree gchar *canonical = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_COMMAND(self), NULL);

	if (name == NULL)
		return NULL;
	canonical = g_strdelimit(g_strdup(name), "-", '_');
	for (i = 0; i < self->params->len; i++) {
		g_autofree gchar *pname = NULL;

		pname = g_strdelimit(g_strdup(g_param_spec_get_name(g_ptr_array_index(self->params, i))),
			"-", '_');
		if (strcmp(pname, canonical) == 0)
			return g_ptr_array_index(self->params, i);
	}
	return NULL;
}

/**
 * ticker_param_get_kind:
 * @pspec: a command parameter
 *
 * Returns: what its value means
 */
TickerParamKind
ticker_param_get_kind(
	GParamSpec *pspec
){
	g_return_val_if_fail(G_IS_PARAM_SPEC(pspec), TICKER_PARAM_KIND_PLAIN);

	return GPOINTER_TO_INT(g_param_spec_get_qdata(pspec, param_kind_quark()));
}

/**
 * ticker_param_get_flags:
 * @pspec: a command parameter
 *
 * Returns: whether it is required and/or positional
 */
TickerParamFlags
ticker_param_get_flags(
	GParamSpec *pspec
){
	g_return_val_if_fail(G_IS_PARAM_SPEC(pspec), TICKER_PARAM_FLAG_NONE);

	return GPOINTER_TO_INT(g_param_spec_get_qdata(pspec, param_flags_quark()));
}

/**
 * ticker_command_invoke: (skip)
 * @self: a command
 * @invocation: a prepared invocation of it
 *
 * Runs the handler. The registry calls this after validating arguments;
 * call ticker_command_registry_invoke_async() instead.
 */
void
ticker_command_invoke(
	TickerCommand           *self,
	TickerCommandInvocation *invocation
){
	g_return_if_fail(TICKER_IS_COMMAND(self));

	self->func(invocation, self->user_data);
}
