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
	GPtrArray        *panels;     /* TickerDashboardPanel, or NULL */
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
	g_clear_pointer(&self->panels, g_ptr_array_unref);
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

/**
 * ticker_command_result_add_panel:
 * @self: a result
 * @panel: a dashboard's widget after it ran
 *
 * Attaches @panel, for clients that draw the dashboard (an image, a
 * page) rather than print the result. The panels do not change how the
 * result is formatted.
 */
void
ticker_command_result_add_panel(
	TickerCommandResult  *self,
	TickerDashboardPanel *panel
){
	g_return_if_fail(self != NULL && panel != NULL);

	if (self->panels == NULL)
		self->panels = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dashboard_panel_unref);
	g_ptr_array_add(self->panels, ticker_dashboard_panel_ref(panel));
}

/**
 * ticker_command_result_get_panels:
 * @self: a result
 *
 * Returns: (transfer none) (nullable) (element-type TickerDashboardPanel):
 *   the dashboard's widgets in reading order, or %NULL when @self is not
 *   a dashboard
 */
GPtrArray *
ticker_command_result_get_panels(
	TickerCommandResult *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return self->panels;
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

/*
 * Wrapping, after LQL's lql_table_to_text_wrapped(): when a table is wider
 * than the terminal, the wide columns shrink so it fits and their cells
 * wrap onto further lines of the same row.
 */

/* below this a column is not shrunk (unless its content is narrower) */
#define TICKER_TABLE_MIN_WRAP (8)

/*
 * Appends @line broken into pieces of at most @width characters to @out:
 * at the last space that fits (or just after the last '_' when
 * @underscores: column names), else (a word longer than the column) inside
 * the word. Spaces at the start of a continuation are dropped.
 */
static void
wrap_line(
	GPtrArray   *out,
	const gchar *line,
	glong        width,
	gboolean     underscores
){
	const gchar *p;

	if (width < 1)
		width = 1;
	p = line;
	for (;;) {
		const gchar *cut;
		const gchar *end;
		const gchar *q;
		glong n;

		/* the end of the first @width characters, and the last space in them */
		cut = NULL;
		end = p;
		n = 0;
		while (*end != '\0' && n < width) {
			gunichar c;

			if (*end == ' ')
				cut = end;
			else if (underscores && *end == '_' && n + 1 < width)
				cut = end + 1;
			/* invalid or truncated UTF-8 counts as one byte, never past the NUL */
			c = g_utf8_get_char_validated(end, -1);
			end = c >= (gunichar)-2 ? end + 1 : g_utf8_next_char(end);
			n++;
		}
		if (*end == '\0') {
			g_ptr_array_add(out, g_strdup(p));
			return;
		}
		if (*end == ' ')
			cut = end;
		if (cut == NULL || cut == p)
			cut = end;
		g_ptr_array_add(out, g_strndup(p, (gsize)(cut - p)));
		for (q = cut; *q == ' '; q++)
			;
		if (*q == '\0')
			return;
		p = q;
	}
}

/* a cell's physical lines in a column of @width characters (G_MAXLONG:
 * no wrapping); line breaks in the text always start a new line; names
 * (@underscores) may also break after a '_' */
static GPtrArray *
wrap_cell(
	const gchar *text,
	glong        width,
	gboolean     underscores
){
	g_auto(GStrv) lines = NULL;
	GPtrArray *out;
	guint i;

	out = g_ptr_array_new_with_free_func(g_free);
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
		wrap_line(out, lines[i], width, underscores);
	if (out->len == 0)
		g_ptr_array_add(out, g_strdup(""));
	return out;
}

/* the widest line of @text, in characters */
static glong
widest_line(
	const gchar *text
){
	g_auto(GStrv) lines = NULL;
	glong width;
	guint i;

	lines = g_strsplit(text, "\n", -1);
	width = 0;
	for (i = 0; lines[i] != NULL; i++)
		width = MAX(width, g_utf8_strlen(lines[i], -1));
	return width;
}

/*
 * Shrinks @widths (the natural ones) so the columns and their two-space
 * gaps fit in @total characters. Each column gets its @floor first (what
 * it cannot go below); what is left is shared by water-filling: from the
 * column that wants the least more, each takes what it wants while that is
 * below an even share of the rest. When even the floors do not fit, the
 * floors are the widths.
 */
static void
fit_widths(
	glong       *widths,
	const glong *floor,
	guint        n_columns,
	glong        total
){
	g_autofree guint *order = NULL;
	g_autofree glong *want = NULL;
	glong extra;
	glong sum;
	guint i;

	extra = total - 2 * (glong)(n_columns - 1);
	sum = 0;
	for (i = 0; i < n_columns; i++)
		sum += widths[i];
	if (sum <= extra)
		return;

	/* what each column wants beyond its floor */
	want = g_new(glong, n_columns);
	for (i = 0; i < n_columns; i++) {
		want[i] = MAX(widths[i] - floor[i], 0);
		extra -= floor[i];
	}

	/* the columns by what they want, least first (an insertion sort: few
	 * columns, and equal ones stay in table order) */
	order = g_new(guint, n_columns);
	for (i = 0; i < n_columns; i++) {
		guint j;

		j = i;
		while (j > 0 && want[order[j - 1]] > want[i]) {
			order[j] = order[j - 1];
			j--;
		}
		order[j] = i;
	}
	for (i = 0; i < n_columns; i++) {
		guint c;
		glong more;

		c = order[i];
		more = extra > 0 ? MIN(want[c], extra / (glong)(n_columns - i)) : 0;
		widths[c] = floor[c] + more;
		extra -= more;
	}
}

/* the longest piece of a column name broken after its '_' (the widest a
 * header cannot wrap below), in characters */
static glong
name_floor(
	const gchar *name
){
	glong widest;
	glong run;
	const gchar *p;

	widest = run = 0;
	for (p = name; *p != '\0'; p = g_utf8_next_char(p)) {
		run++;
		if (*p == '_' || *p == ' ') {
			widest = MAX(widest, run - (*p == ' ' ? 1 : 0));
			run = 0;
		}
	}
	return MAX(widest, run);
}

/* appends one physical line: each cell's @k-th line, padded to its column
 * (numbers on the right) and joined by two spaces, without trailing blanks */
static void
append_wrapped_line(
	GString         *out,
	GPtrArray      **cells,
	const glong     *widths,
	const gboolean  *right,
	guint            n_columns,
	guint            k
){
	guint c;

	for (c = 0; c < n_columns; c++) {
		const gchar *text;

		text = k < cells[c]->len ? g_ptr_array_index(cells[c], k) : "";
		if (c > 0)
			g_string_append(out, "  ");
		append_padded(out, text, (guint)widths[c], right[c]);
	}
	while (out->len > 0 && out->str[out->len - 1] == ' ')
		g_string_truncate(out, out->len - 1);
	g_string_append_c(out, '\n');
}

/* appends a row of @n_columns cell texts, wrapped to @widths when @wrap */
static void
append_row(
	GString         *out,
	const gchar    **texts,
	const glong     *widths,
	const gboolean  *right,
	guint            n_columns,
	gboolean         wrap,
	gboolean         header
){
	g_autofree GPtrArray **cells = NULL;
	guint height;
	guint c;
	guint k;

	cells = g_new0(GPtrArray *, n_columns);
	height = 1;
	for (c = 0; c < n_columns; c++) {
		cells[c] = wrap_cell(texts[c], wrap ? widths[c] : G_MAXLONG, header);
		height = MAX(height, cells[c]->len);
	}
	for (k = 0; k < height; k++)
		append_wrapped_line(out, cells, widths, right, n_columns, k);
	for (c = 0; c < n_columns; c++)
		g_ptr_array_unref(cells[c]);
}

/* whether values of @type are kept whole, never wrapped: numbers, dates,
 * booleans */
static gboolean
is_atomic_type(
	LqlValueType type
){
	return is_numeric_type(type) || type == LQL_VALUE_TYPE_TIMESTAMP || type == LQL_VALUE_TYPE_BOOLEAN;
}

/* appends "name  value" lines, the value wrapped under itself to fit
 * @limit characters (0: no limit) unless it is @atomic */
static void
append_field(
	GString     *out,
	const gchar *name,
	const gchar *text,
	gboolean     atomic,
	guint        name_width,
	guint        limit
){
	g_autoptr(GPtrArray) lines = NULL;
	guint k;

	lines = wrap_cell(text, limit > 0 && !atomic ?
		MAX((glong)limit - (glong)name_width - 2, TICKER_TABLE_MIN_WRAP) : G_MAXLONG, FALSE);
	for (k = 0; k < lines->len; k++) {
		append_padded(out, k == 0 ? name : "", name_width, FALSE);
		g_string_append(out, "  ");
		g_string_append(out, g_ptr_array_index(lines, k));
		while (out->len > 0 && out->str[out->len - 1] == ' ')
			g_string_truncate(out, out->len - 1);
		g_string_append_c(out, '\n');
	}
}

/* a table too wide for @width even at its narrowest: each row as a block
 * of "name  value" lines under a rule, the @cells already formatted */
static gchar *
table_to_blocks(
	LqlTable  *table,
	GPtrArray *cells,
	guint      width
){
	GString *out;
	guint n_columns;
	guint name_width;
	guint c;
	guint r;

	n_columns = lql_table_get_n_columns(table);
	name_width = 0;
	for (c = 0; c < n_columns; c++)
		name_width = MAX(name_width, (guint)g_utf8_strlen(lql_column_get_name(lql_table_get_column(table, c)), -1));
	out = g_string_new(NULL);
	for (r = 0; r < lql_table_get_n_rows(table); r++) {
		guint i;

		if (r > 0)
			g_string_append_c(out, '\n');
		for (i = 0; i < MIN(width, name_width + 2 + 40); i++)
			g_string_append(out, "─");
		g_string_append_c(out, '\n');
		for (c = 0; c < n_columns; c++)
			append_field(out, lql_column_get_name(lql_table_get_column(table, c)),
				g_ptr_array_index(cells, r * n_columns + c),
				is_atomic_type(lql_column_get_column_type(lql_table_get_column(table, c))), name_width, width);
	}
	if (lql_table_get_n_rows(table) == 0)
		g_string_append(out, "(no rows)\n");
	return g_string_free(out, FALSE);
}

/*
 * The table as aligned columns for a terminal of @width characters (0: no
 * limit). When it fits, or with no limit, one line per row (line breaks in
 * a value become spaces). Otherwise the wide columns shrink to fit and
 * their cells -- the header's names too -- wrap at spaces (or inside a
 * word longer than the column) onto further lines of the row, line breaks
 * in a value start a new line, and a blank line separates the rows.
 * Numbers and dates never wrap. A table that cannot fit even at its
 * narrowest is written as one "name  value" block per row.
 */
static gchar *
table_to_text(
	LqlTable *table,
	guint     width
){
	g_autofree glong *widths = NULL;
	g_autofree glong *split = NULL;
	g_autofree gboolean *right = NULL;
	g_autofree gboolean *atomic = NULL;
	g_autofree const gchar **texts = NULL;
	g_autoptr(GPtrArray) cells = NULL;
	GString *out;
	glong natural_total;
	gboolean wrap;
	guint n_columns;
	guint n_rows;
	guint c;
	guint r;

	n_columns = lql_table_get_n_columns(table);
	n_rows = lql_table_get_n_rows(table);
	if (n_columns == 0)
		return g_strdup("");
	widths = g_new0(glong, n_columns);
	split = g_new0(glong, n_columns);
	right = g_new0(gboolean, n_columns);
	texts = g_new0(const gchar *, n_columns);
	cells = g_ptr_array_new_with_free_func(g_free);

	atomic = g_new0(gboolean, n_columns);
	for (c = 0; c < n_columns; c++) {
		LqlValueType type = lql_column_get_column_type(lql_table_get_column(table, c));

		right[c] = is_numeric_type(type);
		atomic[c] = is_atomic_type(type);
	}
	for (r = 0; r < n_rows; r++) {
		LqlRecord *row;

		row = lql_table_get_row(table, r);
		for (c = 0; c < n_columns; c++) {
			gchar *text;

			text = ticker_format_value(lql_record_get(row,
				lql_column_get_name(lql_table_get_column(table, c))));
			g_strdelimit(text, "\r\t", ' ');
			g_ptr_array_add(cells, text);
		}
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

	/* each column's natural width: one line per row (a value's lines
	 * joined by spaces), and wrapped (its longest line) */
	for (c = 0; c < n_columns; c++)
		widths[c] = split[c] = g_utf8_strlen(lql_column_get_name(lql_table_get_column(table, c)), -1);
	for (r = 0; r < n_rows * n_columns; r++) {
		const gchar *text = g_ptr_array_index(cells, r);

		widths[r % n_columns] = MAX(widths[r % n_columns], g_utf8_strlen(text, -1));
		split[r % n_columns] = MAX(split[r % n_columns], widest_line(text));
	}
	natural_total = 0;
	for (c = 0; c < n_columns; c++)
		natural_total += widths[c] + (c + 1 < n_columns ? 2 : 0);

	/* one line per row when there is no limit or everything fits */
	wrap = width > 0 && natural_total > (glong)width;
	if (wrap) {
		g_autofree glong *floor = NULL;
		glong least;

		/* how narrow each column may go: numbers and dates keep their
		 * values whole (their names break after a '_'); text goes down to
		 * TICKER_TABLE_MIN_WRAP, or its natural width when narrower */
		floor = g_new0(glong, n_columns);
		for (r = 0; r < n_rows * n_columns; r++)
			if (atomic[r % n_columns])
				floor[r % n_columns] = MAX(floor[r % n_columns], widest_line(g_ptr_array_index(cells, r)));
		least = 0;
		for (c = 0; c < n_columns; c++) {
			if (atomic[c])
				floor[c] = MIN(MAX(floor[c], name_floor(lql_column_get_name(lql_table_get_column(table, c)))),
					split[c]);
			else
				floor[c] = MIN(split[c], TICKER_TABLE_MIN_WRAP);
			least += floor[c] + (c + 1 < n_columns ? 2 : 0);
		}

		/* too many columns to fit even at their narrowest: each row as a
		 * block of "name  value" lines instead */
		if (least > (glong)width)
			return table_to_blocks(table, cells, width);
		memcpy(widths, split, sizeof(glong) * n_columns);
		fit_widths(widths, floor, n_columns, (glong)width);
	} else {
		for (r = 0; r < n_rows * n_columns; r++)
			g_strdelimit(g_ptr_array_index(cells, r), "\n", ' ');
	}

	/* the header (wrapped like a row), the rule, the rows */
	out = g_string_new(NULL);
	for (c = 0; c < n_columns; c++)
		texts[c] = lql_column_get_name(lql_table_get_column(table, c));
	append_row(out, texts, widths, right, n_columns, wrap, TRUE);
	for (c = 0; c < n_columns; c++) {
		glong i;

		if (c > 0)
			g_string_append(out, "  ");
		for (i = 0; i < widths[c]; i++)
			g_string_append(out, "─");
	}
	g_string_append_c(out, '\n');
	for (r = 0; r < n_rows; r++) {
		for (c = 0; c < n_columns; c++)
			texts[c] = g_ptr_array_index(cells, r * n_columns + c);
		if (wrap && r > 0)
			g_string_append_c(out, '\n');
		append_row(out, texts, widths, right, n_columns, wrap, FALSE);
	}
	if (n_rows == 0)
		g_string_append(out, "(no rows)\n");
	return g_string_free(out, FALSE);
}

/* the record as "key  value" lines; with a @limit (a terminal's width),
 * long values wrap under themselves */
static gchar *
record_to_text(
	LqlRecord *record,
	guint      limit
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
		g_strdelimit(text, "\r\t", ' ');
		append_field(out, lql_record_get_field_name(record, i), text,
			is_atomic_type(lql_value_get_value_type(lql_record_get_field_value(record, i))), width, limit);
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
 * a record in CSV is two columns, field and value. Tables in the text
 * format are one line per row; see ticker_command_result_format_width()
 * to fit them to a terminal.
 *
 * Returns: (transfer full): the text, ending in a newline unless empty
 */
gchar *
ticker_command_result_format(
	TickerCommandResult *self,
	TickerOutputFormat   format
){
	return ticker_command_result_format_width(self, format, 0);
}

/**
 * ticker_command_result_format_width:
 * @self: a result
 * @format: the output format
 * @width: for the text format, the width to fit in characters (a
 *   terminal's columns); 0 for no limit. Other formats ignore it
 *
 * As ticker_command_result_format(), fitting text to @width: a table wider
 * than @width shrinks its wide columns (narrow ones keep their width, none
 * goes below 8 characters unless its content is narrower) and wraps their
 * cells at spaces onto further lines of the row, with a blank line between
 * rows; a record's long values wrap under themselves.
 *
 * Returns: (transfer full): the text, ending in a newline unless empty
 */
gchar *
ticker_command_result_format_width(
	TickerCommandResult *self,
	TickerOutputFormat   format,
	guint                width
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
			return table_to_text(self->table, width);
		}
		if (self->shape == TICKER_RESULT_SHAPE_RECORD) {
			g_string_free(out, TRUE);
			return record_to_text(self->record, width);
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
