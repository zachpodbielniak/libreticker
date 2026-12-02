/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-yaml.c - typed reads from yaml-glib documents.
 *
 * The typed getters share one contract: a missing key (or an explicit
 * null) returns FALSE with no error and leaves *out alone, so callers keep
 * their default; a present value of the wrong shape returns FALSE with a
 * %TICKER_ERROR_PARSE error naming the origin and key.
 */

#include <string.h>

#include "ticker-yaml-private.h"

/*
 * root_of:
 * Takes a reference to the parser's first document root; a null node for
 * an empty document.
 */
static YamlNode *
root_of(
	YamlParser   *parser,
	const gchar  *origin,
	GError      **error
){
	YamlNode *root;

	(void)origin;
	(void)error;
	/* an empty document (nothing, or only comments) is a null node, so
	 * each caller decides whether empty means "defaults" or "broken" */
	root = yaml_parser_get_root(parser);
	if (root == NULL)
		return yaml_node_new_null();
	return yaml_node_ref(root);
}

/*
 * wrap_error:
 * Restates a yaml-glib error in the TICKER_ERROR domain with its origin.
 */
static void
wrap_error(
	GError      **error,
	GError       *cause,
	const gchar  *origin
){
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: %s", origin, cause->message);
	g_error_free(cause);
}

/**
 * ticker_yaml_load_file:
 * @path: a YAML file
 * @error: return location for a %TICKER_ERROR error
 *
 * Parses a file. A missing file is %TICKER_ERROR_NOT_FOUND, so callers can
 * treat an absent optional file differently from a broken one.
 *
 * Returns: (transfer full) (nullable): the root node
 */
YamlNode *
ticker_yaml_load_file(
	const gchar  *path,
	GError      **error
){
	g_autoptr(YamlParser) parser = NULL;
	GError *cause;

	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s: no such file", path);
		return NULL;
	}
	parser = yaml_parser_new();
	cause = NULL;
	if (!yaml_parser_load_from_file(parser, path, &cause)) {
		wrap_error(error, cause, path);
		return NULL;
	}
	return root_of(parser, path, error);
}

/**
 * ticker_yaml_load_data:
 * @data: YAML text
 * @length: its length, or -1 when NUL-terminated
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Parses YAML text.
 *
 * Returns: (transfer full) (nullable): the root node
 */
YamlNode *
ticker_yaml_load_data(
	const gchar  *data,
	gssize        length,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlParser) parser = NULL;
	GError *cause;

	parser = yaml_parser_new();
	cause = NULL;
	if (!yaml_parser_load_from_data(parser, data, length, &cause)) {
		wrap_error(error, cause, origin);
		return NULL;
	}
	return root_of(parser, origin, error);
}

/**
 * ticker_yaml_load_resource:
 * @resource_path: a path in the libticker GResource
 * @error: return location for a %TICKER_ERROR error
 *
 * Parses a built-in YAML resource.
 *
 * Returns: (transfer full) (nullable): the root node
 */
YamlNode *
ticker_yaml_load_resource(
	const gchar  *resource_path,
	GError      **error
){
	g_autoptr(GBytes) bytes = NULL;
	GError *cause;
	gsize size;
	const gchar *data;

	cause = NULL;
	bytes = g_resources_lookup_data(resource_path, G_RESOURCE_LOOKUP_FLAGS_NONE, &cause);
	if (bytes == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s: %s", resource_path,
			cause->message);
		g_error_free(cause);
		return NULL;
	}
	data = g_bytes_get_data(bytes, &size);
	return ticker_yaml_load_data(data, (gssize)size, resource_path, error);
}

/**
 * ticker_yaml_as_mapping:
 * @node: (nullable): a node
 * @origin: where it came from, for messages
 * @what: what it should be, for messages ("the document", "a dividend")
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Returns: (transfer none) (nullable): @node's mapping, or %NULL with an
 *   error when it is not one
 */
YamlMapping *
ticker_yaml_as_mapping(
	YamlNode     *node,
	const gchar  *origin,
	const gchar  *what,
	GError      **error
){
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: %s must be a mapping",
			origin, what);
		return NULL;
	}
	return yaml_node_get_mapping(node);
}

/**
 * ticker_yaml_member:
 * @mapping: (nullable): a mapping
 * @key: a key
 *
 * Returns: (transfer none) (nullable): the value, or %NULL when absent or null
 */
YamlNode *
ticker_yaml_member(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node;

	if (mapping == NULL || !yaml_mapping_has_member(mapping, key))
		return NULL;
	node = yaml_mapping_get_member(mapping, key);
	if (node == NULL || yaml_node_get_node_type(node) == YAML_NODE_NULL)
		return NULL;
	return node;
}

/**
 * ticker_yaml_string:
 * @mapping: (nullable): a mapping
 * @key: a key
 *
 * Returns: (transfer none) (nullable): the scalar text, or %NULL when the
 *   key is absent, null or not a scalar
 */
const gchar *
ticker_yaml_string(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node;

	node = ticker_yaml_member(mapping, key);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SCALAR)
		return NULL;
	return yaml_node_get_scalar(node);
}

/**
 * ticker_yaml_mapping:
 * @mapping: (nullable): a mapping
 * @key: a key
 *
 * Returns: (transfer none) (nullable): the nested mapping, or %NULL
 */
YamlMapping *
ticker_yaml_mapping(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node;

	node = ticker_yaml_member(mapping, key);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
		return NULL;
	return yaml_node_get_mapping(node);
}

/**
 * ticker_yaml_sequence:
 * @mapping: (nullable): a mapping
 * @key: a key
 *
 * Returns: (transfer none) (nullable): the nested sequence, or %NULL
 */
YamlSequence *
ticker_yaml_sequence(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node;

	node = ticker_yaml_member(mapping, key);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE)
		return NULL;
	return yaml_node_get_sequence(node);
}

/*
 * scalar_or_error:
 * The scalar text of @key: NULL without error when absent, NULL with an
 * error when present but not a scalar.
 */
static const gchar *
scalar_or_error(
	YamlMapping  *mapping,
	const gchar  *key,
	const gchar  *origin,
	GError      **error
){
	YamlNode *node;

	node = ticker_yaml_member(mapping, key);
	if (node == NULL)
		return NULL;
	if (yaml_node_get_node_type(node) != YAML_NODE_SCALAR) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s' must be a single value",
			origin, key);
		return NULL;
	}
	return yaml_node_get_scalar(node);
}

/**
 * ticker_yaml_decimal:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @out: (out caller-allocates): the value; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads an exact decimal. Write amounts quoted ("0.2645") or bare; either
 * is parsed from its text, never through a double.
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_decimal(
	YamlMapping    *mapping,
	const gchar    *key,
	TickerDecimal  *out,
	const gchar    *origin,
	GError        **error
){
	GError *cause;
	const gchar *text;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	cause = NULL;
	if (!ticker_decimal_parse(text, out, &cause)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s': %s", origin, key,
			cause->message);
		g_error_free(cause);
		return FALSE;
	}
	return TRUE;
}

/**
 * ticker_yaml_day:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @out: (out): the day; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads a date (see ticker_day_parse()).
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_day(
	YamlMapping  *mapping,
	const gchar  *key,
	TickerDay    *out,
	const gchar  *origin,
	GError      **error
){
	GError *cause;
	const gchar *text;
	TickerDay day;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	cause = NULL;
	day = ticker_day_parse(text, &cause);
	if (day == TICKER_DAY_NONE) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s': %s", origin, key,
			cause->message);
		g_error_free(cause);
		return FALSE;
	}
	*out = day;
	return TRUE;
}

/**
 * ticker_yaml_double:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @out: (out): the value; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads a floating-point number (an estimate, a ratio).
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_double(
	YamlMapping  *mapping,
	const gchar  *key,
	gdouble      *out,
	const gchar  *origin,
	GError      **error
){
	const gchar *text;
	gchar *end;
	gdouble value;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	value = g_ascii_strtod(text, &end);
	if (end == text || *end != '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s': '%s' is not a number",
			origin, key, text);
		return FALSE;
	}
	*out = value;
	return TRUE;
}

/**
 * ticker_yaml_int:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @out: (out): the value; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads a whole number.
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_int(
	YamlMapping  *mapping,
	const gchar  *key,
	gint64       *out,
	const gchar  *origin,
	GError      **error
){
	const gchar *text;
	gint64 value;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	if (!g_ascii_string_to_signed(text, 10, G_MININT64, G_MAXINT64, &value, NULL)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: '%s': '%s' is not a whole number", origin, key, text);
		return FALSE;
	}
	*out = value;
	return TRUE;
}

/**
 * ticker_yaml_boolean:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @out: (out): the value; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads true/false (also yes/no, on/off).
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_boolean(
	YamlMapping  *mapping,
	const gchar  *key,
	gboolean     *out,
	const gchar  *origin,
	GError      **error
){
	const gchar *text;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	if (g_ascii_strcasecmp(text, "true") == 0 || g_ascii_strcasecmp(text, "yes") == 0 ||
	    g_ascii_strcasecmp(text, "on") == 0) {
		*out = TRUE;
		return TRUE;
	}
	if (g_ascii_strcasecmp(text, "false") == 0 || g_ascii_strcasecmp(text, "no") == 0 ||
	    g_ascii_strcasecmp(text, "off") == 0) {
		*out = FALSE;
		return TRUE;
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s': '%s' is not true or false",
		origin, key, text);
	return FALSE;
}

/**
 * ticker_enum_from_nick:
 * @enum_type: an enum or flags type
 * @nick: a value's nick ("quarterly"); '_' is accepted for '-'
 * @out: (out): the value
 *
 * Returns: %TRUE when @nick names a value of @enum_type
 */
gboolean
ticker_enum_from_nick(
	GType        enum_type,
	const gchar *nick,
	gint        *out
){
	g_autofree gchar *dashed = NULL;
	gboolean found;

	if (nick == NULL)
		return FALSE;
	dashed = g_strdelimit(g_ascii_strdown(nick, -1), "_", '-');
	found = FALSE;
	if (G_TYPE_IS_ENUM(enum_type)) {
		GEnumClass *klass;
		GEnumValue *value;

		klass = g_type_class_ref(enum_type);
		value = g_enum_get_value_by_nick(klass, dashed);
		if (value != NULL) {
			*out = value->value;
			found = TRUE;
		}
		g_type_class_unref(klass);
	} else if (G_TYPE_IS_FLAGS(enum_type)) {
		GFlagsClass *klass;
		GFlagsValue *value;

		klass = g_type_class_ref(enum_type);
		value = g_flags_get_value_by_nick(klass, dashed);
		if (value != NULL) {
			*out = (gint)value->value;
			found = TRUE;
		}
		g_type_class_unref(klass);
	}
	return found;
}

/**
 * ticker_enum_to_nick:
 * @enum_type: an enum type
 * @value: one of its values
 *
 * Returns: (transfer none): the nick, or "unknown"
 */
const gchar *
ticker_enum_to_nick(
	GType enum_type,
	gint  value
){
	GEnumClass *klass;
	GEnumValue *found;
	const gchar *nick;

	klass = g_type_class_ref(enum_type);
	found = g_enum_get_value(klass, value);
	nick = found != NULL ? found->value_nick : "unknown";
	g_type_class_unref(klass);
	/* the class of a static type outlives us, so the nick stays valid */
	return nick;
}

/**
 * ticker_yaml_enum:
 * @mapping: (nullable): a mapping
 * @key: a key
 * @enum_type: the enum type
 * @out: (out): the value; untouched when absent
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Reads an enum by nick, listing the accepted nicks in the error.
 *
 * Returns: %TRUE when present and valid
 */
gboolean
ticker_yaml_enum(
	YamlMapping  *mapping,
	const gchar  *key,
	GType         enum_type,
	gint         *out,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(GString) choices = NULL;
	GEnumClass *klass;
	const gchar *text;
	guint i;

	text = scalar_or_error(mapping, key, origin, error);
	if (text == NULL)
		return FALSE;
	if (ticker_enum_from_nick(enum_type, text, out))
		return TRUE;

	choices = g_string_new(NULL);
	klass = g_type_class_ref(enum_type);
	for (i = 0; i < klass->n_values; i++)
		g_string_append_printf(choices, "%s%s", i > 0 ? ", " : "", klass->values[i].value_nick);
	g_type_class_unref(klass);
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s': '%s' is not one of: %s",
		origin, key, text, choices->str);
	return FALSE;
}

/**
 * ticker_yaml_strv:
 * @mapping: (nullable): a mapping
 * @key: a key
 *
 * Reads a sequence of scalars; a single scalar is a one-element list.
 * Non-scalar elements are skipped.
 *
 * Returns: (transfer full) (nullable): the strings, or %NULL when absent
 */
GStrv
ticker_yaml_strv(
	YamlMapping *mapping,
	const gchar *key
){
	g_autoptr(GStrvBuilder) builder = NULL;
	YamlNode *node;

	node = ticker_yaml_member(mapping, key);
	if (node == NULL)
		return NULL;
	builder = g_strv_builder_new();
	if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR) {
		g_strv_builder_add(builder, yaml_node_get_scalar(node));
	} else if (yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE) {
		YamlSequence *sequence;
		guint i;

		sequence = yaml_node_get_sequence(node);
		for (i = 0; i < yaml_sequence_get_length(sequence); i++) {
			YamlNode *element;

			element = yaml_sequence_get_element(sequence, i);
			if (yaml_node_get_node_type(element) == YAML_NODE_SCALAR)
				g_strv_builder_add(builder, yaml_node_get_scalar(element));
		}
	}
	return g_strv_builder_end(builder);
}
