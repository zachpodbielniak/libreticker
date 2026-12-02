/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-result.c - command results and their formatters.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerResultShape, ticker_result_shape,
	G_DEFINE_ENUM_VALUE(TICKER_RESULT_SHAPE_EMPTY, "empty"),
	G_DEFINE_ENUM_VALUE(TICKER_RESULT_SHAPE_TEXT, "text"),
	G_DEFINE_ENUM_VALUE(TICKER_RESULT_SHAPE_RECORD, "record"),
	G_DEFINE_ENUM_VALUE(TICKER_RESULT_SHAPE_TABLE, "table"))

G_DEFINE_ENUM_TYPE(TickerOutputFormat, ticker_output_format,
	G_DEFINE_ENUM_VALUE(TICKER_OUTPUT_FORMAT_TEXT, "text"),
	G_DEFINE_ENUM_VALUE(TICKER_OUTPUT_FORMAT_YAML, "yaml"),
	G_DEFINE_ENUM_VALUE(TICKER_OUTPUT_FORMAT_JSON, "json"),
	G_DEFINE_ENUM_VALUE(TICKER_OUTPUT_FORMAT_CSV, "csv"))

/**
 * ticker_output_format_from_string:
 * @text: (nullable): "text", "yaml", "json" or "csv" (any case)
 * @format: (out): the format
 *
 * Returns: %FALSE when @text names no format
 */
gboolean
ticker_output_format_from_string(
	const gchar        *text,
	TickerOutputFormat *format
){
	static const gchar *names[] = { "text", "yaml", "json", "csv" };
	guint i;

	g_return_val_if_fail(format != NULL, FALSE);

	for (i = 0; text != NULL && i < G_N_ELEMENTS(names); i++) {
		if (g_ascii_strcasecmp(text, names[i]) == 0) {
			*format = (TickerOutputFormat)i;
			return TRUE;
		}
	}
	return FALSE;
}

/**
 * TickerCommandResult:
 *
 * The reference-counted result of a command.
 */
struct _TickerCommandResult
{
	gatomicrefcount   ref_count;
	TickerResultShape shape;
	gchar            *text;
	LqlRecord        *record;
	LqlTable         *table;
	gchar            *title;
	GPtrArray        *warnings;   /* NULL-terminated */
};

G_DEFINE_BOXED_TYPE(TickerCommandResult, ticker_command_result, ticker_command_result_ref,
	ticker_command_result_unref)

static TickerCommandResult *
result_new(
	TickerResultShape shape
){
	TickerCommandResult *self;

	self = g_new0(TickerCommandResult, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->shape = shape;
	self->warnings = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(self->warnings, NULL);
	return self;
}

/**
 * ticker_command_result_new_empty:
 * @message: (nullable): what happened ("Imported 42 transactions")
 *
 * Returns: (transfer full): a result with no data
 */
TickerCommandResult *
ticker_command_result_new_empty(
	const gchar *message
){
	TickerCommandResult *self;

	self = result_new(TICKER_RESULT_SHAPE_EMPTY);
	self->text = g_strdup(message);
	return self;
}

/**
 * ticker_command_result_new_text:
 * @text: the text
 *
 * Returns: (transfer full): a text result
 */
TickerCommandResult *
ticker_command_result_new_text(
	const gchar *text
){
	TickerCommandResult *self;

	g_return_val_if_fail(text != NULL, NULL);

	self = result_new(TICKER_RESULT_SHAPE_TEXT);
	self->text = g_strdup(text);
	return self;
}

/**
 * ticker_command_result_new_record:
 * @record: (transfer none): the record; it is referenced
 *
 * Returns: (transfer full): a record result
 */
TickerCommandResult *
ticker_command_result_new_record(
	LqlRecord *record
){
	TickerCommandResult *self;

	g_return_val_if_fail(record != NULL, NULL);

	self = result_new(TICKER_RESULT_SHAPE_RECORD);
	self->record = lql_record_ref(record);
	return self;
}

/**
 * ticker_command_result_new_table:
 * @table: (transfer none): the table; it is referenced
 *
 * Returns: (transfer full): a table result
 */
TickerCommandResult *
ticker_command_result_new_table(
	LqlTable *table
){
	TickerCommandResult *self;

	g_return_val_if_fail(table != NULL, NULL);

	self = result_new(TICKER_RESULT_SHAPE_TABLE);
	self->table = lql_table_ref(table);
	return self;
}

/**
 * ticker_command_result_ref:
 * @self: a result
 *
 * Returns: (transfer full): @self
 */
TickerCommandResult *
ticker_command_result_ref(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_command_result_unref:
 * @self: (transfer full) (nullable): a result
 *
 * Drops a reference.
 */
void
ticker_command_result_unref(
	TickerCommandResult *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->text);
	g_free(self->title);
	g_clear_pointer(&self->record, lql_record_unref);
	g_clear_pointer(&self->table, lql_table_unref);
	g_ptr_array_unref(self->warnings);
	g_free(self);
}

/**
 * ticker_command_result_get_shape:
 * @self: a result
 *
 * Returns: the shape
 */
TickerResultShape
ticker_command_result_get_shape(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, TICKER_RESULT_SHAPE_EMPTY);

	return self->shape;
}

/**
 * ticker_command_result_get_text:
 * @self: a result
 *
 * Returns: (transfer none) (nullable): the text, or the message of an
 *   empty result
 */
const gchar *
ticker_command_result_get_text(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->text;
}

/**
 * ticker_command_result_get_record:
 * @self: a result
 *
 * Returns: (transfer none) (nullable): the record of a record result
 */
LqlRecord *
ticker_command_result_get_record(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->record;
}

/**
 * ticker_command_result_get_table:
 * @self: a result
 *
 * Returns: (transfer none) (nullable): the table of a table result
 */
LqlTable *
ticker_command_result_get_table(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->table;
}

/**
 * ticker_command_result_get_title:
 * @self: a result
 *
 * Returns: (transfer none) (nullable): a heading for the result
 */
const gchar *
ticker_command_result_get_title(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->title;
}

/**
 * ticker_command_result_set_title:
 * @self: a result
 * @title: (nullable): a heading
 *
 * Sets a heading clients may show above the data.
 */
void
ticker_command_result_set_title(
	TickerCommandResult *self,
	const gchar         *title
){
	g_return_if_fail(self != NULL);

	g_free(self->title);
	self->title = g_strdup(title);
}

/**
 * ticker_command_result_add_warning:
 * @self: a result
 * @warning: a message
 *
 * Adds something the person should know although the command succeeded
 * (a symbol without a quote, a value served from an old cache).
 */
void
ticker_command_result_add_warning(
	TickerCommandResult *self,
	const gchar         *warning
){
	g_return_if_fail(self != NULL && warning != NULL);

	g_ptr_array_insert(self->warnings, (gint)self->warnings->len - 1, g_strdup(warning));
}

/**
 * ticker_command_result_get_warnings:
 * @self: a result
 *
 * Returns: (transfer none) (array zero-terminated=1): the warnings
 */
const gchar * const *
ticker_command_result_get_warnings(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return (const gchar * const *)self->warnings->pdata;
}

/* ---------------------------------------------------------------------------
 * Value formatting
 * ------------------------------------------------------------------------- */

#define USEC_PER_DAY (G_GINT64_CONSTANT(86400000000))

/**
 * ticker_format_value:
 * @value: (nullable): a value
 *
 * A value as people read it: a timestamp at midnight UTC is a date
 * ("2026-12-02"), other timestamps "2026-12-02 21:00"; a number has no
 * trailing zeros and at most six decimals; NULL is empty; arrays and
 * records are JSON.
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_format_value(
	LqlValue *value
){
	if (value == NULL || lql_value_is_null(value))
		return g_strdup("");

	switch (lql_value_get_value_type(value)) {
	case LQL_VALUE_TYPE_BOOLEAN:
		return g_strdup(lql_value_get_boolean(value) ? "true" : "false");
	case LQL_VALUE_TYPE_INT:
		return g_strdup_printf("%" G_GINT64_FORMAT, lql_value_get_int(value));
	case LQL_VALUE_TYPE_DOUBLE: {
		gchar *text;
		gchar *end;
		gdouble d;

		d = lql_value_get_double(value);
		if (!isfinite(d))
			return g_strdup(isnan(d) ? "NaN" : (d > 0 ? "Infinity" : "-Infinity"));
		text = g_strdup_printf("%.6f", d);
		end = text + strlen(text) - 1;
		while (*end == '0')
			*end-- = '\0';
		if (*end == '.')
			*end = '\0';
		if (strcmp(text, "-0") == 0) {
			g_free(text);
			return g_strdup("0");
		}
		return text;
	}
	case LQL_VALUE_TYPE_STRING:
		return g_strdup(lql_value_get_string(value));
	case LQL_VALUE_TYPE_TIMESTAMP: {
		g_autoptr(GDateTime) time = NULL;
		gint64 usec;

		usec = lql_value_get_timestamp(value);
		time = g_date_time_new_from_unix_utc_usec(usec);
		if (time == NULL)
			return g_strdup_printf("%" G_GINT64_FORMAT, usec);
		if (usec % USEC_PER_DAY == 0)
			return g_date_time_format(time, "%Y-%m-%d");
		return g_date_time_format(time, "%Y-%m-%d %H:%M");
	}
	case LQL_VALUE_TYPE_NULL:
	case LQL_VALUE_TYPE_DURATION:
	case LQL_VALUE_TYPE_ARRAY:
	case LQL_VALUE_TYPE_RECORD:
	case LQL_VALUE_TYPE_ANY:
		break;
	}
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_DURATION)
		return lql_value_to_string(value);
	return lql_value_to_json(value);
}

/* whether a column reads best right-aligned */
static gboolean
is_numeric_type(
	LqlValueType type
){
	return type == LQL_VALUE_TYPE_INT || type == LQL_VALUE_TYPE_DOUBLE;
}

/* pads @text to @width display cells, on the left when @right */
static void
append_padded(
	GString     *out,
	const gchar *text,
	guint        width,
	gboolean     right
){
	glong cells;
	glong i;

	cells = g_utf8_strlen(text, -1);
	if (right)
		for (i = cells; i < (glong)width; i++)
			g_string_append_c(out, ' ');
	g_string_append(out, text);
	if (!right)
		for (i = cells; i < (glong)width; i++)
			g_string_append_c(out, ' ');
}

/* the table as aligned columns */
static gchar *
table_to_text(
	LqlTable *table
){
	g_autofree guint *widths = NULL;
	g_autofree gboolean *right = NULL;
	g_autoptr(GPtrArray) cells = NULL;
	GString *out;
	guint n_columns;
	guint n_rows;
	guint c;
	guint r;

	n_columns = lql_table_get_n_columns(table);
	n_rows = lql_table_get_n_rows(table);
	if (n_columns == 0)
		return g_strdup("");
	widths = g_new0(guint, n_columns);
	right = g_new0(gboolean, n_columns);
	cells = g_ptr_array_new_with_free_func(g_free);

	for (c = 0; c < n_columns; c++) {
		LqlColumn *column;

		column = lql_table_get_column(table, c);
		widths[c] = (guint)g_utf8_strlen(lql_column_get_name(column), -1);
		right[c] = is_numeric_type(lql_column_get_column_type(column));
	}
	for (r = 0; r < n_rows; r++) {
		LqlRecord *row;

		row = lql_table_get_row(table, r);
		for (c = 0; c < n_columns; c++)
			g_ptr_array_add(cells, ticker_format_value(lql_record_get(row,
				lql_column_get_name(lql_table_get_column(table, c)))));
	}

	/* decimal columns share one precision (2 to 4 places) so the points
	 * line up: 27.10 above 57.31, not 27.1 */
	for (c = 0; c < n_columns; c++) {
		guint places;

		if (lql_column_get_column_type(lql_table_get_column(table, c)) != LQL_VALUE_TYPE_DOUBLE)
			continue;
		places = 2;
		for (r = 0; r < n_rows; r++) {
			const gchar *point = strchr(g_ptr_array_index(cells, r * n_columns + c), '.');

			if (point != NULL)
				places = MAX(places, MIN((guint)strlen(point + 1), 4));
		}
		for (r = 0; r < n_rows; r++) {
			LqlValue *value;

			value = lql_record_get(lql_table_get_row(table, r),
				lql_column_get_name(lql_table_get_column(table, c)));
			if (value == NULL || lql_value_is_null(value) ||
			    lql_value_get_value_type(value) != LQL_VALUE_TYPE_DOUBLE ||
			    !isfinite(lql_value_get_double(value)))
				continue;
			g_free(g_ptr_array_index(cells, r * n_columns + c));
			g_ptr_array_index(cells, r * n_columns + c) =
				g_strdup_printf("%.*f", (gint)places, lql_value_get_double(value));
		}
	}

	for (r = 0; r < n_rows * n_columns; r++) {
		guint width;

		width = (guint)g_utf8_strlen(g_ptr_array_index(cells, r), -1);
		widths[r % n_columns] = MAX(widths[r % n_columns], width);
	}

	out = g_string_new(NULL);
	for (c = 0; c < n_columns; c++) {
		if (c > 0)
			g_string_append(out, "  ");
		append_padded(out, lql_column_get_name(lql_table_get_column(table, c)), widths[c], right[c]);
	}
	while (out->len > 0 && out->str[out->len - 1] == ' ')
		g_string_truncate(out, out->len - 1);
	g_string_append_c(out, '\n');
	for (c = 0; c < n_columns; c++) {
		guint i;

		if (c > 0)
			g_string_append(out, "  ");
		for (i = 0; i < widths[c]; i++)
			g_string_append(out, "─");
	}
	g_string_append_c(out, '\n');
	for (r = 0; r < n_rows; r++) {
		for (c = 0; c < n_columns; c++) {
			if (c > 0)
				g_string_append(out, "  ");
			append_padded(out, g_ptr_array_index(cells, r * n_columns + c), widths[c], right[c]);
		}
		/* no trailing blanks on a line */
		while (out->len > 0 && out->str[out->len - 1] == ' ')
			g_string_truncate(out, out->len - 1);
		g_string_append_c(out, '\n');
	}
	if (n_rows == 0)
		g_string_append(out, "(no rows)\n");
	return g_string_free(out, FALSE);
}

/* the record as "key  value" lines */
static gchar *
record_to_text(
	LqlRecord *record
){
	GString *out;
	guint width;
	guint i;

	width = 0;
	for (i = 0; i < lql_record_get_n_fields(record); i++)
		width = MAX(width, (guint)g_utf8_strlen(lql_record_get_field_name(record, i), -1));
	out = g_string_new(NULL);
	for (i = 0; i < lql_record_get_n_fields(record); i++) {
		g_autofree gchar *text = NULL;

		text = ticker_format_value(lql_record_get_field_value(record, i));
		append_padded(out, lql_record_get_field_name(record, i), width, FALSE);
		g_string_append(out, "  ");
		g_string_append(out, text);
		g_string_append_c(out, '\n');
	}
	return g_string_free(out, FALSE);
}

/* whether a plain YAML scalar would be read back as @text */
static gboolean
yaml_plain_ok(
	const gchar *text
){
	static const gchar *reserved[] = {
		"true", "false", "yes", "no", "on", "off", "null", "~", "y", "n", NULL
	};
	g_autofree gchar *lower = NULL;
	gchar *end;

	if (*text == '\0' || strchr("-?:,[]{}#&*!|>'\"%@` ", *text) != NULL)
		return FALSE;
	if (strstr(text, ": ") != NULL || strstr(text, " #") != NULL || strchr(text, '\n') != NULL ||
	    text[strlen(text) - 1] == ' ' || text[strlen(text) - 1] == ':')
		return FALSE;
	lower = g_ascii_strdown(text, -1);
	if (g_strv_contains(reserved, lower))
		return FALSE;
	/* a string that looks like a number must stay a string */
	g_ascii_strtod(text, &end);
	return *end != '\0';
}

/* appends a value as a YAML scalar */
static void
append_yaml_value(
	GString  *out,
	LqlValue *value
){
	g_autofree gchar *text = NULL;

	if (value == NULL || lql_value_is_null(value)) {
		g_string_append(out, "null");
		return;
	}
	text = ticker_format_value(value);
	switch (lql_value_get_value_type(value)) {
	case LQL_VALUE_TYPE_BOOLEAN:
	case LQL_VALUE_TYPE_INT:
	case LQL_VALUE_TYPE_DOUBLE:
	case LQL_VALUE_TYPE_TIMESTAMP:
	case LQL_VALUE_TYPE_ARRAY:
	case LQL_VALUE_TYPE_RECORD:
		/* numbers, dates and JSON flow collections are valid YAML as is */
		g_string_append(out, text);
		return;
	case LQL_VALUE_TYPE_NULL:
	case LQL_VALUE_TYPE_STRING:
	case LQL_VALUE_TYPE_DURATION:
	case LQL_VALUE_TYPE_ANY:
		break;
	}
	if (yaml_plain_ok(text)) {
		g_string_append(out, text);
	} else {
		g_autofree gchar *escaped = g_strescape(text, NULL);

		g_string_append_printf(out, "\"%s\"", escaped);
	}
}

/* a key safe as a plain YAML key */
static void
append_yaml_key(
	GString     *out,
	const gchar *key
){
	if (yaml_plain_ok(key)) {
		g_string_append(out, key);
	} else {
		g_autofree gchar *escaped = g_strescape(key, NULL);

		g_string_append_printf(out, "\"%s\"", escaped);
	}
	g_string_append(out, ": ");
}

static void
append_yaml_record(
	GString     *out,
	LqlRecord   *record,
	const gchar *first_prefix,
	const gchar *prefix
){
	guint i;

	for (i = 0; i < lql_record_get_n_fields(record); i++) {
		g_string_append(out, i == 0 ? first_prefix : prefix);
		append_yaml_key(out, lql_record_get_field_name(record, i));
		append_yaml_value(out, lql_record_get_field_value(record, i));
		g_string_append_c(out, '\n');
	}
}

/* RFC 4180 quoting */
static void
append_csv_field(
	GString     *out,
	const gchar *text
){
	const gchar *p;

	if (strpbrk(text, ",\"\r\n") == NULL) {
		g_string_append(out, text);
		return;
	}
	g_string_append_c(out, '"');
	for (p = text; *p != '\0'; p++) {
		if (*p == '"')
			g_string_append_c(out, '"');
		g_string_append_c(out, *p);
	}
	g_string_append_c(out, '"');
}

/* a table's rows as an LQL array value, for JSON */
static LqlValue *
table_value(
	LqlTable *table
){
	g_autoptr(GPtrArray) items = NULL;
	guint i;

	items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	for (i = 0; i < lql_table_get_n_rows(table); i++)
		g_ptr_array_add(items, lql_value_new_record(lql_table_get_row(table, i)));
	return lql_value_new_array(items);
}

/* @value as JSON; a double in the shortest form that reads back as the
 * same number (70.2, not 70.200000000000003), everything else as LQL
 * writes it */
static void
append_json_value(
	GString  *out,
	LqlValue *value
){
	guint i;

	switch (lql_value_get_value_type(value)) {
	case LQL_VALUE_TYPE_DOUBLE: {
		gdouble d = lql_value_get_double(value);
		gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];
		gint digits;

		if (!isfinite(d)) {
			g_string_append(out, "null");
			return;
		}
		for (digits = 15; digits <= 17; digits++) {
			g_autofree gchar *format = g_strdup_printf("%%.%dg", digits);

			g_ascii_formatd(buffer, sizeof(buffer), format, d);
			if (g_ascii_strtod(buffer, NULL) == d)
				break;
		}
		g_string_append(out, buffer);
		return;
	}
	case LQL_VALUE_TYPE_ARRAY: {
		GPtrArray *items = lql_value_get_array(value);

		g_string_append_c(out, '[');
		for (i = 0; i < items->len; i++) {
			if (i > 0)
				g_string_append_c(out, ',');
			append_json_value(out, g_ptr_array_index(items, i));
		}
		g_string_append_c(out, ']');
		return;
	}
	case LQL_VALUE_TYPE_RECORD: {
		LqlRecord *record = lql_value_get_record(value);

		g_string_append_c(out, '{');
		for (i = 0; i < lql_record_get_n_fields(record); i++) {
			g_autoptr(LqlValue) name = lql_value_new_string(lql_record_get_field_name(record, i));
			g_autofree gchar *key = lql_value_to_json(name);

			if (i > 0)
				g_string_append_c(out, ',');
			g_string_append(out, key);
			g_string_append_c(out, ':');
			append_json_value(out, lql_record_get_field_value(record, i));
		}
		g_string_append_c(out, '}');
		return;
	}
	default: {
		g_autofree gchar *json = lql_value_to_json(value);

		g_string_append(out, json);
		return;
	}
	}
}

/**
 * ticker_command_result_format:
 * @self: a result
 * @format: the output format
 *
 * Writes the result out. Text and empty results become a "text" or
 * "message" field in YAML and JSON so every format is structured data;
 * a record in CSV is two columns, field and value.
 *
 * Returns: (transfer full): the text, ending in a newline unless empty
 */
gchar *
ticker_command_result_format(
	TickerCommandResult *self,
	TickerOutputFormat   format
){
	GString *out;
	guint i;
	guint r;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new(NULL);
	switch (format) {
	case TICKER_OUTPUT_FORMAT_TEXT:
		if (self->shape == TICKER_RESULT_SHAPE_TABLE) {
			g_string_free(out, TRUE);
			return table_to_text(self->table);
		}
		if (self->shape == TICKER_RESULT_SHAPE_RECORD) {
			g_string_free(out, TRUE);
			return record_to_text(self->record);
		}
		if (self->text != NULL) {
			g_string_append(out, self->text);
			if (out->len > 0 && out->str[out->len - 1] != '\n')
				g_string_append_c(out, '\n');
		}
		break;

	case TICKER_OUTPUT_FORMAT_YAML:
		if (self->shape == TICKER_RESULT_SHAPE_TABLE) {
			if (lql_table_get_n_rows(self->table) == 0)
				g_string_append(out, "[]\n");
			for (r = 0; r < lql_table_get_n_rows(self->table); r++)
				append_yaml_record(out, lql_table_get_row(self->table, r), "- ", "  ");
		} else if (self->shape == TICKER_RESULT_SHAPE_RECORD) {
			append_yaml_record(out, self->record, "", "");
		} else if (self->shape == TICKER_RESULT_SHAPE_TEXT) {
			/* a literal block keeps the text byte for byte */
			g_auto(GStrv) lines = g_strsplit(self->text, "\n", -1);

			g_string_append(out, "text: |\n");
			for (i = 0; lines[i] != NULL; i++) {
				if (lines[i + 1] == NULL && lines[i][0] == '\0')
					break;
				g_string_append_printf(out, "  %s\n", lines[i]);
			}
		} else {
			g_autoptr(LqlValue) message = lql_value_new_string(self->text != NULL ? self->text : "");

			g_string_append(out, "message: ");
			append_yaml_value(out, message);
			g_string_append_c(out, '\n');
		}
		break;

	case TICKER_OUTPUT_FORMAT_JSON: {
		g_autoptr(LqlValue) value = NULL;

		if (self->shape == TICKER_RESULT_SHAPE_TABLE) {
			value = table_value(self->table);
		} else if (self->shape == TICKER_RESULT_SHAPE_RECORD) {
			value = lql_value_new_record(self->record);
		} else {
			g_autoptr(LqlRecord) wrapper = lql_record_new();

			lql_record_take(wrapper, self->shape == TICKER_RESULT_SHAPE_TEXT ? "text" : "message",
				lql_value_new_string(self->text != NULL ? self->text : ""));
			value = lql_value_new_record(wrapper);
		}
		append_json_value(out, value);
		g_string_append_c(out, '\n');
		break;
	}

	case TICKER_OUTPUT_FORMAT_CSV:
		if (self->shape == TICKER_RESULT_SHAPE_TABLE) {
			guint n_columns;

			n_columns = lql_table_get_n_columns(self->table);
			for (i = 0; i < n_columns; i++) {
				if (i > 0)
					g_string_append_c(out, ',');
				append_csv_field(out, lql_column_get_name(lql_table_get_column(self->table, i)));
			}
			g_string_append_c(out, '\n');
			for (r = 0; r < lql_table_get_n_rows(self->table); r++) {
				LqlRecord *row;

				row = lql_table_get_row(self->table, r);
				for (i = 0; i < n_columns; i++) {
					g_autofree gchar *text = NULL;

					if (i > 0)
						g_string_append_c(out, ',');
					text = ticker_format_value(lql_record_get(row,
						lql_column_get_name(lql_table_get_column(self->table, i))));
					append_csv_field(out, text);
				}
				g_string_append_c(out, '\n');
			}
		} else if (self->shape == TICKER_RESULT_SHAPE_RECORD) {
			g_string_append(out, "field,value\n");
			for (i = 0; i < lql_record_get_n_fields(self->record); i++) {
				g_autofree gchar *text = NULL;

				text = ticker_format_value(lql_record_get_field_value(self->record, i));
				append_csv_field(out, lql_record_get_field_name(self->record, i));
				g_string_append_c(out, ',');
				append_csv_field(out, text);
				g_string_append_c(out, '\n');
			}
		} else {
			g_string_append(out, self->shape == TICKER_RESULT_SHAPE_TEXT ? "text\n" : "message\n");
			append_csv_field(out, self->text != NULL ? self->text : "");
			g_string_append_c(out, '\n');
		}
		break;
	}
	return g_string_free(out, FALSE);
}
