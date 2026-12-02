/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-render.c - a query's result drawn into a rectangle of the
 * grid, the way the widget's kind says:
 *
 *   chart  LQL's text chart canvas (liblql-tools), its roles coloured by
 *          the theme: series, axes, labels, bands, marks
 *   table  columns fitted to the width, numbers right-aligned, values
 *          formatted as the widget says (money, percent, ...), changes and
 *          gains green or red by sign
 *   stat   a tile per field of the first row: a label and a figure, with
 *          its change (NAME_change) beside it
 *   text   the first field of the first row, wrapped
 */

#include <math.h>
#include <string.h>

#include "ticker-tui.h"
#include "chart/lql-chart-model.h"
#include "chart/lql-chart-text.h"

/* a field name as a heading: "change_pct" -> "Change %" */
static gchar *
humanize(
	const gchar *name
){
	g_auto(GStrv) words = g_strsplit(name, "_", -1);
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; words[i] != NULL; i++) {
		if (*words[i] == '\0')
			continue;
		if (out->len > 0)
			g_string_append_c(out, ' ');
		if (g_strcmp0(words[i], "pct") == 0)
			g_string_append_c(out, '%');
		else
			g_string_append(out, words[i]);
	}
	if (out->len > 0)
		out->str[0] = g_ascii_toupper(out->str[0]);
	return g_string_free(out, FALSE);
}

/* a value as the widget's format for @field shows it */
static gchar *
value_text(
	TickerWidget *widget,
	const gchar  *field,
	LqlValue     *value
){
	TickerValueFormat format = widget != NULL ? ticker_widget_get_format(widget, field) : TICKER_VALUE_FORMAT_AUTO;

	if (value == NULL || lql_value_is_null(value))
		return g_strdup("");
	if (format != TICKER_VALUE_FORMAT_AUTO)
		return ticker_value_format(value, format);
	return ticker_format_value(value);
}

static gboolean
is_number(
	LqlValue *value
){
	LqlValueType type;

	if (value == NULL || lql_value_is_null(value))
		return FALSE;
	type = lql_value_get_value_type(value);
	return type == LQL_VALUE_TYPE_INT || type == LQL_VALUE_TYPE_DOUBLE;
}

static gdouble
number_of(
	LqlValue *value
){
	return lql_value_get_value_type(value) == LQL_VALUE_TYPE_INT ? (gdouble)lql_value_get_int(value) :
		lql_value_get_double(value);
}

/* whether a field is a change whose sign is good or bad news */
static gboolean
is_change(
	const gchar *field
){
	return g_str_has_suffix(field, "change") || g_str_has_suffix(field, "change_pct") ||
	       g_str_has_suffix(field, "gain") || g_str_has_suffix(field, "gain_pct") ||
	       g_strcmp0(field, "drift") == 0 || g_strcmp0(field, "return_pct") == 0 ||
	       g_strcmp0(field, "difference") == 0;
}

static TickerTuiStyle
sign_style(
	const gchar *field,
	LqlValue    *value
){
	gdouble number;

	if (!is_change(field) || !is_number(value))
		return TICKER_TUI_STYLE_NORMAL;
	number = number_of(value);
	return number > 0 ? TICKER_TUI_STYLE_GAIN : number < 0 ? TICKER_TUI_STYLE_LOSS : TICKER_TUI_STYLE_NORMAL;
}

void
ticker_tui_draw_message(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	const gchar    *message,
	TickerTuiStyle  style
){
	g_auto(GStrv) words = g_strsplit_set(message != NULL ? message : "", " \n", -1);
	g_autoptr(GString) line = g_string_new(NULL);
	gint row = 0;
	guint i;

	/* word-wrapped; a word wider than the space is cut */
	for (i = 0; words[i] != NULL && row < height; i++) {
		if (*words[i] == '\0')
			continue;
		if (line->len > 0 && (gint)(ticker_tui_text_width(line->str) + 1 + ticker_tui_text_width(words[i])) > width) {
			ticker_tui_grid_text(grid, x, y + row++, width, line->str, style, FALSE);
			g_string_truncate(line, 0);
		}
		if (line->len > 0)
			g_string_append_c(line, ' ');
		g_string_append(line, words[i]);
	}
	if (line->len > 0 && row < height)
		ticker_tui_grid_text(grid, x, y + row, width, line->str, style, FALSE);
}

/* ---------------------------------------------------------------------------
 * Charts
 * ------------------------------------------------------------------------- */

static TickerTuiStyle
role_style(
	gint16 role
){
	if (role >= LQL_CHART_ROLE_SERIES && role < LQL_CHART_ROLE_SERIES + 16)
		return (TickerTuiStyle)(TICKER_TUI_STYLE_SERIES + (role - LQL_CHART_ROLE_SERIES) % 8);
	switch (role) {
	case LQL_CHART_ROLE_AXIS:
		return TICKER_TUI_STYLE_BORDER;
	case LQL_CHART_ROLE_LABEL:
	case LQL_CHART_ROLE_REFERENCE:
		return TICKER_TUI_STYLE_MUTED;
	case LQL_CHART_ROLE_BAND:
		return TICKER_TUI_STYLE_BAND;
	case LQL_CHART_ROLE_TITLE:
		return TICKER_TUI_STYLE_TITLE;
	case LQL_CHART_ROLE_MARK:
		return TICKER_TUI_STYLE_LOSS;
	default:
		return TICKER_TUI_STYLE_NORMAL;
	}
}

static void
draw_chart(
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height,
	LqlTable      *table,
	gboolean       unicode
){
	g_autoptr(GError) error = NULL;
	LqlChartModel *model;
	LqlChartCanvas *canvas;
	guint i;
	guint j;

	if (lql_table_get_chart(table) == NULL) {
		ticker_tui_draw_message(grid, x, y, width, height, "the query has no chart stage", TICKER_TUI_STYLE_LOSS);
		return;
	}
	if (width < 12 || height < 4) {
		ticker_tui_draw_message(grid, x, y, width, height, "(too small to draw)", TICKER_TUI_STYLE_MUTED);
		return;
	}
	model = lql_chart_model_new(table, lql_table_get_chart(table), &error);
	if (model == NULL) {
		ticker_tui_draw_message(grid, x, y, width, height, error->message, TICKER_TUI_STYLE_LOSS);
		return;
	}
	canvas = lql_chart_canvas_render(model, (guint)width, (guint)height, unicode);
	for (j = 0; j < canvas->height && (gint)j < height; j++)
		for (i = 0; i < canvas->width && (gint)i < width; i++) {
			TickerTuiCell *cell = ticker_tui_grid_cell(grid, x + (gint)i, y + (gint)j);
			gunichar glyph = canvas->glyphs[(gsize)j * canvas->width + i];
			gint16 role = canvas->roles[(gsize)j * canvas->width + i];

			if (cell == NULL)
				continue;
			cell->glyph = glyph != 0 ? glyph : ' ';
			cell->style = role_style(role);
			cell->bold = role == LQL_CHART_ROLE_TITLE;
		}
	lql_chart_canvas_free(canvas);
	lql_chart_model_free(model);
}

/* ---------------------------------------------------------------------------
 * Tables
 * ------------------------------------------------------------------------- */

static void
draw_table(
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height,
	LqlTable      *table,
	TickerWidget  *widget,
	guint          first_row,
	gboolean       unicode
){
	guint n_columns = lql_table_get_n_columns(table);
	guint n_rows = lql_table_get_n_rows(table);
	g_autofree guint *widths = g_new0(guint, MAX(n_columns, 1));
	g_autofree gboolean *numeric = g_new0(gboolean, MAX(n_columns, 1));
	guint visible = height > 1 ? (guint)height - 1 : 0;
	guint total;
	gint col_x;
	guint c;
	guint r;

	if (n_columns == 0)
		return;
	if (n_rows == 0) {
		ticker_tui_draw_message(grid, x, y, width, height, "nothing to show", TICKER_TUI_STYLE_MUTED);
		return;
	}
	if (first_row >= n_rows)
		first_row = n_rows - 1;

	/* each column as wide as its heading and the rows shown, 32 at most */
	for (c = 0; c < n_columns; c++) {
		const gchar *name = lql_column_get_name(lql_table_get_column(table, c));
		g_autofree gchar *heading = humanize(name);

		widths[c] = ticker_tui_text_width(heading);
		numeric[c] = TRUE;
		for (r = first_row; r < n_rows && r < first_row + visible; r++) {
			LqlValue *value = lql_record_get(lql_table_get_row(table, r), name);
			g_autofree gchar *text = value_text(widget, name, value);

			widths[c] = MAX(widths[c], ticker_tui_text_width(text));
			if (value != NULL && !lql_value_is_null(value) && !is_number(value))
				numeric[c] = FALSE;
		}
		widths[c] = MIN(widths[c], 32);
	}
	/* too wide: narrow the widest columns, none under 4 */
	total = 0;
	for (c = 0; c < n_columns; c++)
		total += widths[c] + (c > 0 ? 2 : 0);
	while (total > (guint)width) {
		guint widest = 0;

		for (c = 1; c < n_columns; c++)
			if (widths[c] > widths[widest])
				widest = c;
		if (widths[widest] <= 4)
			break;
		widths[widest]--;
		total--;
	}

	/* the headings, then the rows */
	col_x = x;
	for (c = 0; c < n_columns && col_x < x + width; c++) {
		g_autofree gchar *heading = humanize(lql_column_get_name(lql_table_get_column(table, c)));
		g_autofree gchar *fitted = ticker_tui_fit(heading, widths[c], unicode);
		gint pad = numeric[c] ? (gint)(widths[c] - ticker_tui_text_width(fitted)) : 0;

		ticker_tui_grid_text(grid, col_x + pad, y, x + width - col_x - pad, fitted, TICKER_TUI_STYLE_MUTED, TRUE);
		col_x += (gint)widths[c] + 2;
	}
	for (r = first_row; r < n_rows && r < first_row + visible; r++) {
		LqlRecord *row = lql_table_get_row(table, r);

		col_x = x;
		for (c = 0; c < n_columns && col_x < x + width; c++) {
			const gchar *name = lql_column_get_name(lql_table_get_column(table, c));
			LqlValue *value = lql_record_get(row, name);
			g_autofree gchar *text = value_text(widget, name, value);
			g_autofree gchar *fitted = ticker_tui_fit(text, widths[c], unicode);
			gint pad = numeric[c] ? (gint)(widths[c] - ticker_tui_text_width(fitted)) : 0;

			ticker_tui_grid_text(grid, col_x + pad, y + 1 + (gint)(r - first_row), x + width - col_x - pad, fitted,
				sign_style(name, value), c == 0);
			col_x += (gint)widths[c] + 2;
		}
	}
	/* more rows than shown */
	if (n_rows > first_row + visible || first_row > 0) {
		g_autofree gchar *more = g_strdup_printf(" %u-%u of %u ", first_row + 1, MIN(n_rows, first_row + visible),
			n_rows);

		ticker_tui_grid_text(grid, x + width - (gint)ticker_tui_text_width(more), y, -1, more, TICKER_TUI_STYLE_MUTED,
			FALSE);
	}
}

/* ---------------------------------------------------------------------------
 * Stat tiles and text
 * ------------------------------------------------------------------------- */

static void
draw_stat(
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height,
	LqlTable      *table,
	TickerWidget  *widget
){
	LqlRecord *row;
	g_autoptr(GPtrArray) fields = g_ptr_array_new();
	gint tile_width;
	gint per_line;
	guint i;

	if (lql_table_get_n_rows(table) == 0) {
		ticker_tui_draw_message(grid, x, y, width, height, "nothing to show", TICKER_TUI_STYLE_MUTED);
		return;
	}
	row = lql_table_get_row(table, 0);
	/* the fields to tile: every one but a NAME_change beside its NAME */
	for (i = 0; i < lql_table_get_n_columns(table); i++) {
		const gchar *name = lql_column_get_name(lql_table_get_column(table, i));

		if (g_str_has_suffix(name, "_change")) {
			g_autofree gchar *base = g_strndup(name, strlen(name) - 7);

			if (lql_record_get(row, base) != NULL)
				continue;
		}
		g_ptr_array_add(fields, (gpointer)name);
	}
	if (fields->len == 0)
		return;
	per_line = MAX(1, MIN((gint)fields->len, width / 18));
	tile_width = width / per_line;
	for (i = 0; i < fields->len; i++) {
		const gchar *name = g_ptr_array_index(fields, i);
		gint tx = x + (gint)(i % (guint)per_line) * tile_width;
		gint ty = y + (gint)(i / (guint)per_line) * 3;
		g_autofree gchar *label = humanize(name);
		g_autofree gchar *text = value_text(widget, name, lql_record_get(row, name));
		g_autofree gchar *change_name = g_strdup_printf("%s_change", name);
		LqlValue *change = lql_record_get(row, change_name);
		guint used;

		if (ty + 1 >= y + height)
			break;
		ticker_tui_grid_text(grid, tx, ty, tile_width - 1, label, TICKER_TUI_STYLE_MUTED, FALSE);
		used = ticker_tui_grid_text(grid, tx, ty + 1, tile_width - 1, text, sign_style(name, lql_record_get(row, name)),
			TRUE);
		if (change != NULL && is_number(change)) {
			g_autofree gchar *delta = value_text(widget, change_name, change);
			gdouble number = number_of(change);
			g_autofree gchar *shown = g_strdup_printf(" %s%s", number > 0 ? "+" : "", delta);

			ticker_tui_grid_text(grid, tx + (gint)used, ty + 1, tile_width - 1 - (gint)used, shown,
				number > 0 ? TICKER_TUI_STYLE_GAIN : number < 0 ? TICKER_TUI_STYLE_LOSS : TICKER_TUI_STYLE_MUTED,
				FALSE);
		}
	}
}

/**
 * ticker_tui_draw_result:
 * @grid: the grid
 * @x: the rectangle's left
 * @y: its top
 * @width: its width
 * @height: its height
 * @table: the result
 * @kind: how to show it
 * @widget: (nullable): the widget, for its formats
 * @first_row: a table's first row shown (scrolling)
 * @unicode: whether box-drawing and block characters may be used
 *
 * Draws a result in the rectangle; nothing outside it.
 */
void
ticker_tui_draw_result(
	TickerTuiGrid    *grid,
	gint              x,
	gint              y,
	gint              width,
	gint              height,
	LqlTable         *table,
	TickerWidgetKind  kind,
	TickerWidget     *widget,
	guint             first_row,
	gboolean          unicode
){
	if (width <= 0 || height <= 0 || table == NULL)
		return;
	switch (kind) {
	case TICKER_WIDGET_KIND_CHART:
		draw_chart(grid, x, y, width, height, table, unicode);
		break;
	case TICKER_WIDGET_KIND_STAT:
		draw_stat(grid, x, y, width, height, table, widget);
		break;
	case TICKER_WIDGET_KIND_TEXT:
		if (lql_table_get_n_rows(table) > 0 && lql_table_get_n_columns(table) > 0) {
			const gchar *name = lql_column_get_name(lql_table_get_column(table, 0));
			g_autofree gchar *text = value_text(widget, name, lql_record_get(lql_table_get_row(table, 0), name));

			ticker_tui_draw_message(grid, x, y, width, height, text, TICKER_TUI_STYLE_NORMAL);
		}
		break;
	case TICKER_WIDGET_KIND_TABLE:
	default:
		draw_table(grid, x, y, width, height, table, widget, first_row, unicode);
		break;
	}
}
