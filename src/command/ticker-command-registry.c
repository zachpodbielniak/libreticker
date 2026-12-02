/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-registry.c - the catalogue of commands and the single
 * path from a request to an invocation.
 *
 * Argument checks happen here, before any handler runs:
 *
 *   - the command exists, and every argument names one of its parameters
 *   - text is converted to the parameter's type: numbers and booleans
 *     parsed, enums by nick, lists split on commas; anything that does not
 *     convert, or falls outside the declared range, is refused with a
 *     message naming the argument
 *   - kinds are normalised: symbols upper-cased and validated, days
 *     resolved ("-6m", "yesterday") to ISO dates, decimals checked exact,
 *     paths with "~" expanded
 *   - required parameters are present (a required list is non-empty),
 *     and parameters not given take their defaults
 *   - a destructive command was confirmed
 */

#include <string.h>

#include "ticker.h"
#include "../config/ticker-yaml-private.h"

struct _TickerCommandRegistry
{
	GObject parent_instance;

	GHashTable *commands;   /* name -> TickerCommand */
};

G_DEFINE_FINAL_TYPE(TickerCommandRegistry, ticker_command_registry, G_TYPE_OBJECT)

static void
ticker_command_registry_finalize(
	GObject *object
){
	g_hash_table_unref(TICKER_COMMAND_REGISTRY(object)->commands);

	G_OBJECT_CLASS(ticker_command_registry_parent_class)->finalize(object);
}

static void
ticker_command_registry_class_init(
	TickerCommandRegistryClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_command_registry_finalize;
}

static void
ticker_command_registry_init(
	TickerCommandRegistry *self
){
	self->commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
}

/**
 * ticker_command_registry_new:
 *
 * Returns: (transfer full): an empty registry
 */
TickerCommandRegistry *
ticker_command_registry_new(
	void
){
	return g_object_new(TICKER_TYPE_COMMAND_REGISTRY, NULL);
}

/**
 * ticker_command_registry_add:
 * @self: a registry
 * @command: a command
 * @error: return location for a %TICKER_ERROR_CONFLICT error
 *
 * Adds a command. Names are unique.
 *
 * Returns: %FALSE when the name is taken
 */
gboolean
ticker_command_registry_add(
	TickerCommandRegistry  *self,
	TickerCommand          *command,
	GError                **error
){
	const gchar *name;

	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(self), FALSE);
	g_return_val_if_fail(TICKER_IS_COMMAND(command), FALSE);

	name = ticker_command_get_name(command);
	if (g_hash_table_contains(self->commands, name)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT,
			"a command named '%s' is already registered", name);
		return FALSE;
	}
	g_hash_table_insert(self->commands, g_strdup(name), g_object_ref(command));
	return TRUE;
}

/**
 * ticker_command_registry_lookup:
 * @self: a registry
 * @name: a command name
 *
 * Returns: (transfer none) (nullable): the command
 */
TickerCommand *
ticker_command_registry_lookup(
	TickerCommandRegistry *self,
	const gchar           *name
){
	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(self), NULL);

	return name != NULL ? g_hash_table_lookup(self->commands, name) : NULL;
}

static gint
compare_commands(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(ticker_command_get_name(*(TickerCommand * const *)a),
		ticker_command_get_name(*(TickerCommand * const *)b));
}

/**
 * ticker_command_registry_list:
 * @self: a registry
 *
 * Returns: (transfer container) (element-type TickerCommand): every
 *   command, sorted by name
 */
GPtrArray *
ticker_command_registry_list(
	TickerCommandRegistry *self
){
	GPtrArray *list;
	GHashTableIter iter;
	gpointer value;

	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(self), NULL);

	list = g_ptr_array_new_with_free_func(g_object_unref);
	g_hash_table_iter_init(&iter, self->commands);
	while (g_hash_table_iter_next(&iter, NULL, &value))
		g_ptr_array_add(list, g_object_ref(value));
	g_ptr_array_sort(list, compare_commands);
	return list;
}

/**
 * ticker_command_registry_resolve_words:
 * @self: a registry
 * @words: (array zero-terminated=1): command-line words ("quote", "get", "SCHD")
 * @n_consumed: (out) (optional): how many words named the command
 *
 * Finds the command the leading words name: "quote get" or "quote.get"
 * both name quote.get; the longest match wins.
 *
 * Returns: (transfer none) (nullable): the command
 */
TickerCommand *
ticker_command_registry_resolve_words(
	TickerCommandRegistry *self,
	const gchar * const   *words,
	guint                 *n_consumed
){
	guint n;
	guint take;

	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(self), NULL);

	if (n_consumed != NULL)
		*n_consumed = 0;
	if (words == NULL || words[0] == NULL)
		return NULL;
	n = g_strv_length((gchar **)words);
	for (take = MIN(n, 4); take >= 1; take--) {
		g_autofree gchar *name = NULL;
		g_autofree gchar *lower = NULL;
		TickerCommand *command;
		gchar **slice;

		slice = g_new0(gchar *, take + 1);
		memcpy(slice, words, take * sizeof(gchar *));
		name = g_strjoinv(".", slice);
		g_free(slice);
		lower = g_strdelimit(g_ascii_strdown(name, -1), "-", '_');
		command = g_hash_table_lookup(self->commands, lower);
		if (command != NULL) {
			if (n_consumed != NULL)
				*n_consumed = take;
			return command;
		}
	}
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Days given relative to today
 * ------------------------------------------------------------------------- */

/**
 * ticker_day_parse_relative:
 * @text: a date: anything ticker_day_parse() accepts, "today",
 *   "yesterday", "tomorrow", or an offset "-30d", "+2w", "-6m", "-5y"
 * @today: the day offsets count from
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Returns: the day, or %TICKER_DAY_NONE with @error set
 */
TickerDay
ticker_day_parse_relative(
	const gchar  *text,
	TickerDay     today,
	GError      **error
){
	g_autofree gchar *trimmed = NULL;
	gint64 amount;
	gchar unit;
	gsize length;
	TickerDay day;

	if (text == NULL)
		return ticker_day_parse(text, error);
	trimmed = g_strstrip(g_ascii_strdown(text, -1));
	if (strcmp(trimmed, "today") == 0)
		return today;
	if (strcmp(trimmed, "yesterday") == 0)
		return today - 1;
	if (strcmp(trimmed, "tomorrow") == 0)
		return today + 1;

	length = strlen(trimmed);
	if (length >= 3 && (trimmed[0] == '-' || trimmed[0] == '+') &&
	    strchr("dwmy", trimmed[length - 1]) != NULL) {
		g_autofree gchar *number = g_strndup(trimmed + 1, length - 2);

		unit = trimmed[length - 1];
		if (!g_ascii_string_to_signed(number, 10, 0, 100000, &amount, NULL))
			goto bad;
		if (trimmed[0] == '-')
			amount = -amount;
		switch (unit) {
		case 'd':
			day = (TickerDay)((gint64)today + amount);
			break;
		case 'w':
			day = (TickerDay)((gint64)today + amount * 7);
			break;
		case 'm':
			day = ticker_day_add_months(today, (gint)amount);
			break;
		default:
			day = ticker_day_add_years(today, (gint)amount);
			break;
		}
		if (!ticker_day_is_valid(day))
			goto bad;
		return day;
	}
	return ticker_day_parse(trimmed, error);

bad:
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "'%s' is not a date or an offset", text);
	return TICKER_DAY_NONE;
}

/* ---------------------------------------------------------------------------
 * Argument conversion
 * ------------------------------------------------------------------------- */

/* the source value as text, for parsing */
static gchar *
value_as_text(
	const GValue *value
){
	GValue text = G_VALUE_INIT;
	gchar *result;

	if (G_VALUE_HOLDS_STRING(value))
		return g_strdup(g_value_get_string(value));
	g_value_init(&text, G_TYPE_STRING);
	if (!g_value_transform(value, &text)) {
		g_value_unset(&text);
		return NULL;
	}
	result = g_value_dup_string(&text);
	g_value_unset(&text);
	return result;
}

/* normalises one string by its kind */
static gchar *
normalize_text(
	GParamSpec   *pspec,
	const gchar  *text,
	GError      **error
){
	const gchar *name;

	name = g_param_spec_get_name(pspec);
	switch (ticker_param_get_kind(pspec)) {
	case TICKER_PARAM_KIND_SYMBOL:
	case TICKER_PARAM_KIND_SYMBOLS: {
		gchar *symbol = ticker_symbol_normalize(text);

		if (!ticker_symbol_is_valid(symbol)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' is not a valid symbol (argument '%s')", text, name);
			g_free(symbol);
			return NULL;
		}
		return symbol;
	}
	case TICKER_PARAM_KIND_DAY: {
		GError *cause = NULL;
		TickerDay day;

		day = ticker_day_parse_relative(text, ticker_day_today(), &cause);
		if (day == TICKER_DAY_NONE) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s': %s", name, cause->message);
			g_error_free(cause);
			return NULL;
		}
		return ticker_day_to_iso(day);
	}
	case TICKER_PARAM_KIND_DECIMAL: {
		GError *cause = NULL;
		TickerDecimal value;

		if (!ticker_decimal_parse(text, &value, &cause)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s': %s", name, cause->message);
			g_error_free(cause);
			return NULL;
		}
		return ticker_decimal_to_string(&value);
	}
	case TICKER_PARAM_KIND_PATH:
		if (text[0] == '~' && (text[1] == '/' || text[1] == '\0'))
			return g_build_filename(g_get_home_dir(), text + 1, NULL);
		return g_strdup(text);
	case TICKER_PARAM_KIND_PLAIN:
	case TICKER_PARAM_KIND_QUERY:
		break;
	}
	return g_strdup(text);
}

/* the accepted nicks of an enum, for messages */
static gchar *
enum_choices(
	GType type
){
	GEnumClass *klass;
	GString *out;
	guint i;

	klass = g_type_class_ref(type);
	out = g_string_new(NULL);
	for (i = 0; i < klass->n_values; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", klass->values[i].value_nick);
	g_type_class_unref(klass);
	return g_string_free(out, FALSE);
}

/* the range of a numeric parameter, for messages */
static gboolean
check_range(
	GParamSpec    *pspec,
	GValue        *value,
	const gchar   *text,
	GError       **error
){
	if (!g_param_value_validate(pspec, value))
		return TRUE;
	if (G_IS_PARAM_SPEC_INT64(pspec))
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"argument '%s' must be between %" G_GINT64_FORMAT " and %" G_GINT64_FORMAT ", not %s",
			g_param_spec_get_name(pspec), G_PARAM_SPEC_INT64(pspec)->minimum,
			G_PARAM_SPEC_INT64(pspec)->maximum, text);
	else if (G_IS_PARAM_SPEC_INT(pspec))
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"argument '%s' must be between %d and %d, not %s", g_param_spec_get_name(pspec),
			G_PARAM_SPEC_INT(pspec)->minimum, G_PARAM_SPEC_INT(pspec)->maximum, text);
	else if (G_IS_PARAM_SPEC_DOUBLE(pspec))
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"argument '%s' must be between %g and %g, not %s", g_param_spec_get_name(pspec),
			G_PARAM_SPEC_DOUBLE(pspec)->minimum, G_PARAM_SPEC_DOUBLE(pspec)->maximum, text);
	else
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"argument '%s' has an invalid value %s", g_param_spec_get_name(pspec), text);
	return FALSE;
}

/*
 * coerce:
 * Converts a request argument to the parameter's type and kind.
 */
static gboolean
coerce(
	GParamSpec    *pspec,
	const GValue  *source,
	gboolean       is_text,
	GValue        *out,
	GError       **error
){
	g_autofree gchar *text = NULL;
	const gchar *name;
	GType type;

	name = g_param_spec_get_name(pspec);
	type = G_PARAM_SPEC_VALUE_TYPE(pspec);
	g_value_init(out, type);

	/* lists: from a list, or from text split on commas */
	if (type == G_TYPE_STRV) {
		g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
		g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		g_auto(GStrv) items = NULL;
		g_auto(GStrv) result = NULL;
		guint i;

		gboolean verbatim = (ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_VERBATIM) != 0;

		if (G_VALUE_HOLDS(source, G_TYPE_STRV)) {
			GStrvBuilder *split = g_strv_builder_new();
			const gchar * const *given = g_value_get_boxed(source);

			for (i = 0; given != NULL && given[i] != NULL; i++) {
				g_auto(GStrv) parts = is_text && !verbatim ? g_strsplit(given[i], ",", -1) : NULL;

				if (parts != NULL)
					g_strv_builder_addv(split, (const gchar **)parts);
				else
					g_strv_builder_add(split, given[i]);
			}
			items = g_strv_builder_end(split);
			g_strv_builder_unref(split);
		} else {
			text = value_as_text(source);
			if (text == NULL)
				goto wrong_type;
			items = verbatim ? g_strsplit(text, "\x01", 1) : g_strsplit(text, ",", -1);
		}
		for (i = 0; items[i] != NULL; i++) {
			gchar *item;

			g_strstrip(items[i]);
			if (*items[i] == '\0')
				continue;
			item = normalize_text(pspec, items[i], error);
			if (item == NULL)
				return FALSE;
			/* a symbol listed twice is listed once */
			if (!verbatim && g_hash_table_contains(seen, item)) {
				g_free(item);
				continue;
			}
			g_strv_builder_add(builder, item);
			if (verbatim || !g_hash_table_add(seen, item))
				g_free(item);
		}
		result = g_strv_builder_end(builder);
		g_value_set_boxed(out, result);
		return TRUE;
	}

	/* typed values of the right type need no parsing */
	if (!is_text && G_VALUE_TYPE(source) == type) {
		g_value_copy(source, out);
		if (type == G_TYPE_STRING && g_value_get_string(out) != NULL) {
			gchar *normal = normalize_text(pspec, g_value_get_string(out), error);

			if (normal == NULL)
				return FALSE;
			g_value_take_string(out, normal);
		}
		text = value_as_text(source);
		return check_range(pspec, out, text != NULL ? text : "?", error);
	}

	text = value_as_text(source);
	if (text == NULL)
		goto wrong_type;
	g_strstrip(text);

	if (type == G_TYPE_STRING) {
		gchar *normal = normalize_text(pspec, text, error);

		if (normal == NULL)
			return FALSE;
		g_value_take_string(out, normal);
		return TRUE;
	}
	if (type == G_TYPE_BOOLEAN) {
		if (g_ascii_strcasecmp(text, "true") == 0 || g_ascii_strcasecmp(text, "yes") == 0 ||
		    g_ascii_strcasecmp(text, "on") == 0 || strcmp(text, "1") == 0) {
			g_value_set_boolean(out, TRUE);
			return TRUE;
		}
		if (g_ascii_strcasecmp(text, "false") == 0 || g_ascii_strcasecmp(text, "no") == 0 ||
		    g_ascii_strcasecmp(text, "off") == 0 || strcmp(text, "0") == 0) {
			g_value_set_boolean(out, FALSE);
			return TRUE;
		}
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"argument '%s' must be true or false, not '%s'", name, text);
		return FALSE;
	}
	if (type == G_TYPE_INT64 || type == G_TYPE_INT) {
		gint64 number;

		if (!g_ascii_string_to_signed(text, 10, G_MININT64, G_MAXINT64, &number, NULL)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s' must be a whole number, not '%s'", name, text);
			return FALSE;
		}
		if (type == G_TYPE_INT64) {
			g_value_set_int64(out, number);
		} else {
			if (number < G_MININT || number > G_MAXINT) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
					"argument '%s' must be between %d and %d, not %s", name,
					G_PARAM_SPEC_INT(pspec)->minimum, G_PARAM_SPEC_INT(pspec)->maximum, text);
				return FALSE;
			}
			g_value_set_int(out, (gint)number);
		}
		return check_range(pspec, out, text, error);
	}
	if (type == G_TYPE_DOUBLE) {
		gchar *end;
		gdouble number;

		number = g_ascii_strtod(text, &end);
		if (end == text || *end != '\0') {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s' must be a number, not '%s'", name, text);
			return FALSE;
		}
		g_value_set_double(out, number);
		return check_range(pspec, out, text, error);
	}
	if (G_TYPE_IS_ENUM(type)) {
		gint value;

		if (!ticker_enum_from_nick(type, text, &value)) {
			g_autofree gchar *choices = enum_choices(type);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"argument '%s' must be one of %s, not '%s'", name, choices, text);
			return FALSE;
		}
		g_value_set_enum(out, value);
		return TRUE;
	}

wrong_type:
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
		"argument '%s' has the wrong type", name);
	return FALSE;
}

/* the names of a command's parameters, for messages */
static gchar *
param_names(
	TickerCommand *command
){
	GPtrArray *params;
	GString *out;
	guint i;

	params = ticker_command_get_params(command);
	out = g_string_new(NULL);
	for (i = 0; i < params->len; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "",
			g_param_spec_get_name(g_ptr_array_index(params, i)));
	if (params->len == 0)
		g_string_append(out, "none");
	return g_string_free(out, FALSE);
}

static void
free_value(
	gpointer data
){
	g_value_unset(data);
	g_free(data);
}

/*
 * build_args:
 * The validated arguments of @request for @command, defaults included.
 */
static GHashTable *
build_args(
	TickerCommand         *command,
	TickerCommandRequest  *request,
	GError               **error
){
	g_autoptr(GHashTable) args = NULL;
	g_auto(GStrv) names = NULL;
	GPtrArray *params;
	guint i;

	args = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_value);
	names = ticker_command_request_list_args(request);
	for (i = 0; names[i] != NULL; i++) {
		GParamSpec *pspec;
		const GValue *source;
		GValue *value;
		gboolean is_text;

		pspec = ticker_command_find_param(command, names[i]);
		if (pspec == NULL) {
			g_autofree gchar *known = param_names(command);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' has no argument '%s' (it takes: %s)", ticker_command_get_name(command),
				names[i], known);
			return NULL;
		}
		source = ticker_command_request_get_arg(request, names[i], &is_text);
		value = g_new0(GValue, 1);
		if (!coerce(pspec, source, is_text, value, error)) {
			if (G_IS_VALUE(value))
				g_value_unset(value);
			g_free(value);
			return NULL;
		}
		g_hash_table_insert(args, g_strdup(g_param_spec_get_name(pspec)), value);
	}

	params = ticker_command_get_params(command);
	for (i = 0; i < params->len; i++) {
		GParamSpec *pspec;
		GValue *value;
		gboolean required;

		pspec = g_ptr_array_index(params, i);
		required = (ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_REQUIRED) != 0;
		value = g_hash_table_lookup(args, g_param_spec_get_name(pspec));
		if (value != NULL) {
			if (required && G_VALUE_HOLDS(value, G_TYPE_STRV) &&
			    (g_value_get_boxed(value) == NULL || ((gchar **)g_value_get_boxed(value))[0] == NULL)) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
					"'%s' needs at least one value for '%s'", ticker_command_get_name(command),
					g_param_spec_get_name(pspec));
				return NULL;
			}
			continue;
		}
		if (required) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' needs the argument '%s' (%s)", ticker_command_get_name(command),
				g_param_spec_get_name(pspec), g_param_spec_get_blurb(pspec));
			return NULL;
		}
		value = g_new0(GValue, 1);
		g_value_init(value, G_PARAM_SPEC_VALUE_TYPE(pspec));
		g_param_value_set_default(pspec, value);
		g_hash_table_insert(args, g_strdup(g_param_spec_get_name(pspec)), value);
	}
	return g_steal_pointer(&args);
}

/**
 * ticker_command_registry_invoke_async:
 * @self: a registry
 * @context: the context the command runs in
 * @request: the request
 * @cancellable: (nullable): a cancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Validates @request (see the file description) and runs the command.
 * Validation failures complete with %TICKER_ERROR_NOT_FOUND (no such
 * command), %TICKER_ERROR_INVALID_ARGUMENT or
 * %TICKER_ERROR_CONFIRMATION_REQUIRED without running anything.
 */
void
ticker_command_registry_invoke_async(
	TickerCommandRegistry *self,
	TickerContext         *context,
	TickerCommandRequest  *request,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
){
	g_autoptr(GHashTable) args = NULL;
	g_autoptr(GTask) task = NULL;
	g_autoptr(TickerCommandInvocation) invocation = NULL;
	TickerCommand *command;
	GError *error;

	g_return_if_fail(TICKER_IS_COMMAND_REGISTRY(self));
	g_return_if_fail(request != NULL);

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_command_registry_invoke_async);

	command = ticker_command_registry_lookup(self, ticker_command_request_get_command(request));
	if (command == NULL) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"there is no command '%s' (see 'libreticker command list')",
			ticker_command_request_get_command(request));
		return;
	}
	error = NULL;
	args = build_args(command, request, &error);
	if (args == NULL) {
		g_task_return_error(task, error);
		return;
	}
	if ((ticker_command_get_flags(command) & TICKER_COMMAND_FLAG_DESTRUCTIVE) != 0 &&
	    !ticker_command_request_get_confirmed(request)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_CONFIRMATION_REQUIRED,
			"'%s' deletes or overwrites data; confirm it to proceed (the CLI's --yes)",
			ticker_command_get_name(command));
		return;
	}
	if (g_task_return_error_if_cancelled(task))
		return;

	invocation = ticker_command_invocation_new(context, command, request, args, task);
	ticker_command_invoke(command, invocation);
}

/**
 * ticker_command_registry_invoke_finish:
 * @self: a registry
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the command's result
 */
TickerCommandResult *
ticker_command_registry_invoke_finish(
	TickerCommandRegistry  *self,
	GAsyncResult           *result,
	GError                **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Description and schema
 * ------------------------------------------------------------------------- */

/* the value of a GValue as an LQL value */
static LqlValue *
lql_from_gvalue(
	const GValue *value
){
	GType type;

	type = G_VALUE_TYPE(value);
	if (type == G_TYPE_STRING)
		return g_value_get_string(value) != NULL ? lql_value_new_string(g_value_get_string(value)) :
			lql_value_new_null();
	if (type == G_TYPE_BOOLEAN)
		return lql_value_new_boolean(g_value_get_boolean(value));
	if (type == G_TYPE_INT)
		return lql_value_new_int(g_value_get_int(value));
	if (type == G_TYPE_INT64)
		return lql_value_new_int(g_value_get_int64(value));
	if (type == G_TYPE_DOUBLE)
		return lql_value_new_double(g_value_get_double(value));
	if (G_TYPE_IS_ENUM(type))
		return lql_value_new_string(ticker_enum_to_nick(type, g_value_get_enum(value)));
	return lql_value_new_null();
}

/* a strv as an LQL array */
static LqlValue *
lql_from_strv(
	const gchar * const *items
){
	g_autoptr(GPtrArray) values = NULL;
	guint i;

	values = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	for (i = 0; items != NULL && items[i] != NULL; i++)
		g_ptr_array_add(values, lql_value_new_string(items[i]));
	return lql_value_new_array(values);
}

/* the JSON-ish type name of a parameter */
static const gchar *
param_type_name(
	GParamSpec *pspec
){
	GType type;

	type = G_PARAM_SPEC_VALUE_TYPE(pspec);
	if (type == G_TYPE_STRV)
		return "list";
	if (type == G_TYPE_BOOLEAN)
		return "boolean";
	if (type == G_TYPE_INT || type == G_TYPE_INT64)
		return "integer";
	if (type == G_TYPE_DOUBLE)
		return "number";
	if (G_TYPE_IS_ENUM(type))
		return "choice";
	return "string";
}

/* the nicks of an enum as an LQL array */
static LqlValue *
enum_nicks(
	GType type
){
	g_autoptr(GPtrArray) values = NULL;
	GEnumClass *klass;
	guint i;

	values = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	klass = g_type_class_ref(type);
	for (i = 0; i < klass->n_values; i++)
		g_ptr_array_add(values, lql_value_new_string(klass->values[i].value_nick));
	g_type_class_unref(klass);
	return lql_value_new_array(values);
}

/**
 * ticker_command_describe:
 * @command: a command
 *
 * Everything a client needs to present @command: name, category,
 * summary, description, flags, examples and each parameter (name, type,
 * kind, required, positional, default, choices, range, description).
 *
 * Returns: (transfer full): the description
 */
LqlRecord *
ticker_command_describe(
	TickerCommand *command
){
	g_autoptr(GPtrArray) params = NULL;
	g_autoptr(GPtrArray) flags = NULL;
	LqlRecord *record;
	GFlagsClass *klass;
	GPtrArray *specs;
	guint i;

	g_return_val_if_fail(TICKER_IS_COMMAND(command), NULL);

	record = lql_record_new();
	lql_record_take(record, "name", lql_value_new_string(ticker_command_get_name(command)));
	lql_record_take(record, "category", lql_value_new_string_take(ticker_command_dup_category(command)));
	lql_record_take(record, "summary", lql_value_new_string(ticker_command_get_summary(command)));
	lql_record_take(record, "description", ticker_command_get_description(command) != NULL ?
		lql_value_new_string(ticker_command_get_description(command)) : lql_value_new_null());

	flags = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	klass = g_type_class_ref(TICKER_TYPE_COMMAND_FLAGS);
	for (i = 0; i < klass->n_values; i++)
		if (klass->values[i].value != 0 &&
		    (ticker_command_get_flags(command) & klass->values[i].value) == klass->values[i].value)
			g_ptr_array_add(flags, lql_value_new_string(klass->values[i].value_nick));
	g_type_class_unref(klass);
	lql_record_take(record, "flags", lql_value_new_array(flags));
	lql_record_take(record, "examples", lql_from_strv(ticker_command_get_examples(command)));

	params = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	specs = ticker_command_get_params(command);
	for (i = 0; i < specs->len; i++) {
		g_autoptr(LqlRecord) param = lql_record_new();
		GParamSpec *pspec = g_ptr_array_index(specs, i);
		const GValue *def = g_param_spec_get_default_value(pspec);

		lql_record_take(param, "name", lql_value_new_string(g_param_spec_get_name(pspec)));
		lql_record_take(param, "type", lql_value_new_string(param_type_name(pspec)));
		lql_record_take(param, "kind", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_PARAM_KIND,
			ticker_param_get_kind(pspec))));
		lql_record_take(param, "required", lql_value_new_boolean(
			(ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_REQUIRED) != 0));
		lql_record_take(param, "positional", lql_value_new_boolean(
			(ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_POSITIONAL) != 0));
		lql_record_take(param, "default", G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_STRV ?
			lql_value_new_null() : lql_from_gvalue(def));
		if (G_TYPE_IS_ENUM(G_PARAM_SPEC_VALUE_TYPE(pspec)))
			lql_record_take(param, "choices", enum_nicks(G_PARAM_SPEC_VALUE_TYPE(pspec)));
		if (G_IS_PARAM_SPEC_INT64(pspec)) {
			lql_record_take(param, "minimum", lql_value_new_int(G_PARAM_SPEC_INT64(pspec)->minimum));
			lql_record_take(param, "maximum", lql_value_new_int(G_PARAM_SPEC_INT64(pspec)->maximum));
		} else if (G_IS_PARAM_SPEC_DOUBLE(pspec)) {
			lql_record_take(param, "minimum", lql_value_new_double(G_PARAM_SPEC_DOUBLE(pspec)->minimum));
			lql_record_take(param, "maximum", lql_value_new_double(G_PARAM_SPEC_DOUBLE(pspec)->maximum));
		}
		lql_record_take(param, "description", lql_value_new_string(g_param_spec_get_blurb(pspec) != NULL ?
			g_param_spec_get_blurb(pspec) : ""));
		g_ptr_array_add(params, lql_value_new_record(param));
	}
	lql_record_take(record, "params", lql_value_new_array(params));
	return record;
}

/**
 * ticker_command_dup_json_schema:
 * @command: a command
 *
 * A JSON Schema (draft 2020-12 subset) for @command's arguments, as an
 * MCP tool's inputSchema: an object with one property per parameter,
 * the required list, and no additional properties.
 *
 * Returns: (transfer full): the schema as JSON
 */
gchar *
ticker_command_dup_json_schema(
	TickerCommand *command
){
	g_autoptr(LqlRecord) schema = NULL;
	g_autoptr(LqlRecord) properties = NULL;
	g_autoptr(GPtrArray) required = NULL;
	g_autoptr(LqlValue) value = NULL;
	GPtrArray *specs;
	guint i;

	g_return_val_if_fail(TICKER_IS_COMMAND(command), NULL);

	schema = lql_record_new();
	properties = lql_record_new();
	required = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	specs = ticker_command_get_params(command);
	for (i = 0; i < specs->len; i++) {
		g_autoptr(LqlRecord) property = lql_record_new();
		GParamSpec *pspec = g_ptr_array_index(specs, i);
		GType type = G_PARAM_SPEC_VALUE_TYPE(pspec);

		if (type == G_TYPE_STRV) {
			g_autoptr(LqlRecord) items = lql_record_new();

			lql_record_take(items, "type", lql_value_new_string("string"));
			lql_record_take(property, "type", lql_value_new_string("array"));
			lql_record_take(property, "items", lql_value_new_record(items));
		} else if (type == G_TYPE_BOOLEAN) {
			lql_record_take(property, "type", lql_value_new_string("boolean"));
		} else if (G_IS_PARAM_SPEC_INT64(pspec)) {
			lql_record_take(property, "type", lql_value_new_string("integer"));
			lql_record_take(property, "minimum", lql_value_new_int(G_PARAM_SPEC_INT64(pspec)->minimum));
			lql_record_take(property, "maximum", lql_value_new_int(G_PARAM_SPEC_INT64(pspec)->maximum));
		} else if (G_IS_PARAM_SPEC_DOUBLE(pspec)) {
			lql_record_take(property, "type", lql_value_new_string("number"));
		} else if (G_TYPE_IS_ENUM(type)) {
			lql_record_take(property, "type", lql_value_new_string("string"));
			lql_record_take(property, "enum", enum_nicks(type));
		} else {
			lql_record_take(property, "type", lql_value_new_string("string"));
			if (ticker_param_get_kind(pspec) == TICKER_PARAM_KIND_DECIMAL)
				lql_record_take(property, "pattern",
					lql_value_new_string("^[-+]?[0-9][0-9,]*(\\.[0-9]+)?$"));
		}
		if (type != G_TYPE_STRV) {
			LqlValue *def = lql_from_gvalue(g_param_spec_get_default_value(pspec));

			if (!lql_value_is_null(def))
				lql_record_take(property, "default", def);
			else
				lql_value_unref(def);
		}
		lql_record_take(property, "description", lql_value_new_string(
			g_param_spec_get_blurb(pspec) != NULL ? g_param_spec_get_blurb(pspec) : ""));
		lql_record_take(properties, g_param_spec_get_name(pspec), lql_value_new_record(property));
		if ((ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_REQUIRED) != 0)
			g_ptr_array_add(required, lql_value_new_string(g_param_spec_get_name(pspec)));
	}
	lql_record_take(schema, "type", lql_value_new_string("object"));
	lql_record_take(schema, "properties", lql_value_new_record(properties));
	lql_record_take(schema, "required", lql_value_new_array(required));
	lql_record_take(schema, "additionalProperties", lql_value_new_boolean(FALSE));
	value = lql_value_new_record(schema);
	return lql_value_to_json(value);
}

/* ---------------------------------------------------------------------------
 * The org reference
 * ------------------------------------------------------------------------- */

/* org table cells cannot contain '|' */
static void
append_org_cell(
	GString     *out,
	const gchar *text
){
	const gchar *p;

	for (p = text != NULL ? text : ""; *p != '\0'; p++) {
		if (*p == '|')
			g_string_append(out, "\\vert{}");
		else
			g_string_append_c(out, *p);
	}
}

/**
 * ticker_command_registry_to_org:
 * @self: a registry
 *
 * The command reference as org-mode, one section per category and one
 * subsection per command: summary, description, flags, an argument table
 * and examples. docs/reference/commands.org is this text; a test fails
 * when they differ.
 *
 * Returns: (transfer full): the org text
 */
gchar *
ticker_command_registry_to_org(
	TickerCommandRegistry *self
){
	g_autoptr(GPtrArray) commands = NULL;
	g_autofree gchar *category = NULL;
	GString *out;
	guint i;

	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(self), NULL);

	out = g_string_new(
		"#+title: Command reference\n"
		"#+description: Every libreticker command, generated from the command registry\n"
		"\n"
		"Generated by =make docs-reference= (=libreticker docs reference=); do not edit by hand. "
		"Every command runs the same way from every client: on the command line its words are the "
		"name with the dot replaced by a space (=quote.get= is =libreticker quote get=), and each "
		"argument is =--name VALUE= (positional ones may omit the name).\n");
	commands = ticker_command_registry_list(self);
	for (i = 0; i < commands->len; i++) {
		TickerCommand *command = g_ptr_array_index(commands, i);
		g_autofree gchar *own = ticker_command_dup_category(command);
		g_autoptr(LqlRecord) description = ticker_command_describe(command);
		GPtrArray *flags = lql_value_get_array(lql_record_get(description, "flags"));
		GPtrArray *params = ticker_command_get_params(command);
		const gchar * const *examples = ticker_command_get_examples(command);
		guint j;

		if (g_strcmp0(own, category) != 0) {
			g_string_append_printf(out, "\n* %s\n", own);
			g_free(category);
			category = g_strdup(own);
		}
		g_string_append_printf(out, "\n** =%s=\n%s.\n", ticker_command_get_name(command),
			ticker_command_get_summary(command));
		if (ticker_command_get_description(command) != NULL)
			g_string_append_printf(out, "\n%s\n", ticker_command_get_description(command));
		if (flags->len > 0) {
			g_string_append(out, "\nFlags:");
			for (j = 0; j < flags->len; j++)
				g_string_append_printf(out, " =%s=", lql_value_get_string(g_ptr_array_index(flags, j)));
			g_string_append_c(out, '\n');
		}
		if (params->len > 0) {
			g_string_append(out, "\n| Argument | Type | Kind | Required | Positional | Default | Description |\n"
				"|-\n");
			for (j = 0; j < params->len; j++) {
				LqlRecord *param = lql_value_get_record(g_ptr_array_index(
					lql_value_get_array(lql_record_get(description, "params")), j));
				g_autofree gchar *def = ticker_format_value(lql_record_get(param, "default"));
				LqlValue *choices = lql_record_get(param, "choices");

				g_string_append_printf(out, "| =%s= | %s",
					lql_value_get_string(lql_record_get(param, "name")),
					lql_value_get_string(lql_record_get(param, "type")));
				if (choices != NULL) {
					g_autofree gchar *list = ticker_format_value(choices);

					g_string_append(out, " ");
					append_org_cell(out, list);
				}
				g_string_append_printf(out, " | %s | %s | %s | ",
					lql_value_get_string(lql_record_get(param, "kind")),
					lql_value_get_boolean(lql_record_get(param, "required")) ? "yes" : "",
					lql_value_get_boolean(lql_record_get(param, "positional")) ? "yes" : "");
				append_org_cell(out, def);
				g_string_append(out, " | ");
				append_org_cell(out, lql_value_get_string(lql_record_get(param, "description")));
				g_string_append(out, " |\n");
			}
		}
		if (examples[0] != NULL) {
			g_string_append(out, "\n#+begin_src sh\n");
			for (j = 0; examples[j] != NULL; j++)
				g_string_append_printf(out, "%s\n", examples[j]);
			g_string_append(out, "#+end_src\n");
		}
	}
	return g_string_free(out, FALSE);
}
