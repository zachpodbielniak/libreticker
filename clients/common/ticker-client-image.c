/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-client-image.c - a result's chart, or a dashboard, as an SVG or
 * PNG image: the CLI's --format svg|png and the TUI's :export.
 *
 * A command's table can carry an LQL chart (a widget's or query's
 * `| chart` stage, a forecast). The chart model (liblql-tools) resolves
 * it into series, axes and ticks; LQL's SVG renderer draws it in the
 * chosen theme, and for PNG librsvg rasterizes that SVG onto a cairo
 * surface. Drawing is the client's, as in the GTK client: the library
 * only attaches the chart to the data.
 *
 * dashboard.run's result carries every widget's rows (panels); those
 * are laid out as the GTK client's dashboard page, as cards.
 *
 * Shared by the clients that draw images (clients/common/). Built with
 * images only with CHARTS=yes (cairo and librsvg found); without it the
 * functions say what is missing.
 */

#include <string.h>

#include "ticker-client-image.h"

#ifdef TICKER_CLIENT_IMAGES
#include <cairo.h>
#include <librsvg/rsvg.h>

#include "chart/lql-chart-model.h"
#include "chart/lql-chart-svg.h"
#endif

/**
 * ticker_client_image_format_from_string:
 * @text: "svg" or "png"
 * @format: (out): the image format
 *
 * Returns: %TRUE when @text names an image format
 */
gboolean
ticker_client_image_format_from_string(
	const gchar          *text,
	TickerClientImageFormat *format
){
	if (text == NULL)
		return FALSE;
	if (g_ascii_strcasecmp(text, "svg") == 0) {
		*format = TICKER_CLIENT_IMAGE_SVG;
		return TRUE;
	}
	if (g_ascii_strcasecmp(text, "png") == 0) {
		*format = TICKER_CLIENT_IMAGE_PNG;
		return TRUE;
	}
	return FALSE;
}

/**
 * ticker_client_image_available:
 * @error: return location for why there are no images
 *
 * Returns: %TRUE when this build draws images (CHARTS=yes); otherwise
 *   %FALSE with a %TICKER_ERROR_UNSUPPORTED naming the packages
 */
gboolean
ticker_client_image_available(
	GError **error
){
#ifdef TICKER_CLIENT_IMAGES
	(void)error;
	return TRUE;
#else
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
		"this libreticker was built without charts (CHARTS=no): build it with cairo-devel and librsvg2-devel");
	return FALSE;
#endif
}

/**
 * ticker_client_image_format_from_path:
 * @path: a file name
 * @format: (out): the image format its extension names
 *
 * Returns: %TRUE when @path ends in ".svg" or ".png" (any case)
 */
gboolean
ticker_client_image_format_from_path(
	const gchar             *path,
	TickerClientImageFormat *format
){
	const gchar *dot;

	dot = path != NULL ? strrchr(path, '.') : NULL;
	if (dot == NULL || strchr(dot, '/') != NULL)
		return FALSE;
	return ticker_client_image_format_from_string(dot + 1, format);
}

/**
 * ticker_client_image_parse_size:
 * @text: "WIDTHxHEIGHT", e.g. "1200x675"
 * @width: (out): the width in pixels
 * @height: (out): the height in pixels
 * @error: return location for why @text is not a size
 *
 * Each side is between TICKER_CLIENT_IMAGE_MIN_SIDE and
 * TICKER_CLIENT_IMAGE_MAX_SIDE pixels.
 *
 * Returns: %TRUE when @text is a size
 */
gboolean
ticker_client_image_parse_size(
	const gchar  *text,
	guint        *width,
	guint        *height,
	GError      **error
){
	g_auto(GStrv) sides = NULL;
	guint64 w;
	guint64 h;

	/* two decimal numbers around one 'x' */
	sides = g_strsplit(text != NULL ? text : "", "x", -1);
	if (g_strv_length(sides) != 2 ||
	    !g_ascii_string_to_unsigned(sides[0], 10, TICKER_CLIENT_IMAGE_MIN_SIDE, TICKER_CLIENT_IMAGE_MAX_SIDE, &w, NULL) ||
	    !g_ascii_string_to_unsigned(sides[1], 10, TICKER_CLIENT_IMAGE_MIN_SIDE, TICKER_CLIENT_IMAGE_MAX_SIDE, &h, NULL)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"--size is WIDTHxHEIGHT, each %u to %u pixels (e.g. 1200x675), not '%s'",
			TICKER_CLIENT_IMAGE_MIN_SIDE, TICKER_CLIENT_IMAGE_MAX_SIDE, text != NULL ? text : "");
		return FALSE;
	}
	*width = (guint)w;
	*height = (guint)h;
	return TRUE;
}

#ifdef TICKER_CLIENT_IMAGES

/* cairo's PNG writer appends each piece to a byte array */
static cairo_status_t
append_png(
	void                *closure,
	const unsigned char *data,
	unsigned int         length
){
	g_byte_array_append((GByteArray *)closure, data, length);
	return CAIRO_STATUS_SUCCESS;
}

/*
 * svg_to_png:
 * Rasterizes @svg at @width by @height pixels: the document is fitted
 * into that viewport (LQL's SVG is drawn at exactly that size).
 */
static GBytes *
svg_to_png(
	const gchar  *svg,
	guint         width,
	guint         height,
	GError      **error
){
	RsvgHandle *handle;
	g_autoptr(GByteArray) png = NULL;
	cairo_surface_t *surface;
	cairo_t *cr;
	cairo_status_t status;
	RsvgRectangle viewport;
	gboolean drawn;

	handle = rsvg_handle_new_from_data((const guint8 *)svg, strlen(svg), error);
	if (handle == NULL) {
		g_prefix_error(error, "the chart's SVG: ");
		return NULL;
	}
	surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)width, (int)height);
	cr = cairo_create(surface);
	viewport.x = 0;
	viewport.y = 0;
	viewport.width = width;
	viewport.height = height;
	drawn = rsvg_handle_render_document(handle, cr, &viewport, error);
	cairo_destroy(cr);
	g_object_unref(handle);
	if (!drawn) {
		cairo_surface_destroy(surface);
		g_prefix_error(error, "drawing the chart: ");
		return NULL;
	}
	/* the image, encoded as PNG into memory */
	png = g_byte_array_new();
	status = cairo_surface_write_to_png_stream(surface, append_png, png);
	cairo_surface_destroy(surface);
	if (status != CAIRO_STATUS_SUCCESS) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_FAILED, "encoding the chart as PNG: %s",
			cairo_status_to_string(status));
		return NULL;
	}
	return g_byte_array_free_to_bytes(g_steal_pointer(&png));
}


/* ---------------------------------------------------------------------------
 * Dashboards
 *
 * dashboard.run attaches every widget's rows to its result as panels.
 * They are drawn as the GTK client lays them out: cards on a
 * four-column grid in reading order, a card going to the next line when
 * it does not fit. A chart card holds LQL's SVG of the chart; a table,
 * stat or text card is drawn here in SVG text, values formatted as the
 * widget asks. Text widths are estimates (no font metrics without a
 * renderer), so columns and lines are cut a little early.
 * ------------------------------------------------------------------------- */

#define DASH_DEFAULT_WIDTH (1600)
#define DASH_COLUMNS       (4)
#define DASH_MARGIN        (24)
#define DASH_SPACING       (16)
#define DASH_HEADER        (56)
#define DASH_ROW           (236)
#define DASH_MIN_ROW       (120)
#define DASH_PAD           (16)
#define DASH_CARD_TITLE    (44)
#define DASH_SANS_CHAR     (7.4)   /* px a character at 13 px sans, roughly */
#define DASH_MONO_CHAR     (7.3)   /* px a character at 12 px monospace */
#define DASH_LINE          (19)
#define DASH_TABLE_LINE    (20)
#define DASH_CELL_MAX      (28)    /* characters a table column shows at most */

/* the colours a dashboard is drawn in, as "#rrggbb" */
typedef struct
{
	gchar *background;
	gchar *surface;
	gchar *foreground;
	gchar *muted;
	gchar *grid;
	gchar *gain;
	gchar *loss;
} DashColors;

static void
dash_colors_init(
	DashColors  *colors,
	TickerTheme *theme
){
	/* with no theme, a plain light palette */
	colors->background = ticker_theme_color_to_string(theme != NULL ? theme->background : 0xf4f5f7);
	colors->surface = ticker_theme_color_to_string(theme != NULL ? theme->surface : 0xffffff);
	colors->foreground = ticker_theme_color_to_string(theme != NULL ? theme->foreground : 0x1f2328);
	colors->muted = ticker_theme_color_to_string(theme != NULL ? theme->muted : 0x6e7781);
	colors->grid = ticker_theme_color_to_string(theme != NULL ? theme->grid : 0xd0d7de);
	colors->gain = ticker_theme_color_to_string(theme != NULL ? theme->gain : 0x1a7f37);
	colors->loss = ticker_theme_color_to_string(theme != NULL ? theme->loss : 0xcf222e);
}

static void
dash_colors_clear(
	DashColors *colors
){
	g_free(colors->background);
	g_free(colors->surface);
	g_free(colors->foreground);
	g_free(colors->muted);
	g_free(colors->grid);
	g_free(colors->gain);
	g_free(colors->loss);
}

/* @text cut to @max characters, ending in "…" when cut */
static gchar *
dash_ellipsize(
	const gchar *text,
	glong        max
){
	g_autofree gchar *head = NULL;

	if (text == NULL)
		return g_strdup("");
	if (max < 1)
		return g_strdup("");
	if (g_utf8_strlen(text, -1) <= max)
		return g_strdup(text);
	head = g_utf8_substring(text, 0, max - 1);
	return g_strconcat(head, "…", NULL);
}

/* appends @text as SVG character data */
static void
dash_append_escaped(
	GString     *svg,
	const gchar *text
){
	g_autofree gchar *escaped = g_markup_escape_text(text != NULL ? text : "", -1);

	g_string_append(svg, escaped);
}

/* one line of text at (@x, @y): @anchor is "start" or "end" */
static void
dash_text(
	GString     *svg,
	gdouble      x,
	gdouble      y,
	const gchar *family,
	gdouble      size,
	const gchar *weight,
	const gchar *fill,
	const gchar *anchor,
	const gchar *text
){
	g_string_append_printf(svg, "<text x=\"%.1f\" y=\"%.1f\" font-family=\"%s\" font-size=\"%.1f\" "
		"font-weight=\"%s\" fill=\"%s\" text-anchor=\"%s\" xml:space=\"preserve\">", x, y, family, size,
		weight, fill, anchor);
	dash_append_escaped(svg, text);
	g_string_append(svg, "</text>");
}

/* "dividend_yield" as "Dividend yield", "pe_ttm" as "P/E (TTM)" (the
 * GTK client's labels) */
static gchar *
dash_humanize(
	const gchar *field
){
	static const struct {
		const gchar *field;
		const gchar *label;
	} known[] = {
		{ "pe_ttm", "P/E (TTM)" }, { "forward_pe", "Forward P/E" }, { "eps_ttm", "EPS (TTM)" },
		{ "change_pct", "Change %" }, { "cagr", "CAGR %" }, { "per_share", "Per share" },
		{ "market_cap", "Market cap" }, { "price_change", "Change" }
	};
	gchar *label;
	guint i;

	for (i = 0; i < G_N_ELEMENTS(known); i++)
		if (g_strcmp0(known[i].field, field) == 0)
			return g_strdup(known[i].label);

	label = g_strdelimit(g_strdup(field != NULL ? field : ""), "_", ' ');
	if (label[0] != '\0')
		label[0] = g_ascii_toupper(label[0]);
	return label;
}

/* whether a field's sign means up or down (as the GTK client colours it) */
static gboolean
dash_field_is_change(
	const gchar *field
){
	return field != NULL && (strstr(field, "change") != NULL || strstr(field, "growth") != NULL ||
		strstr(field, "move") != NULL || g_strcmp0(field, "cagr") == 0 ||
		g_strcmp0(field, "drawdown") == 0 || g_strcmp0(field, "best") == 0);
}

/* a value as the widget formats its field */
static gchar *
dash_format(
	TickerDashboardPanel *panel,
	const gchar          *field,
	LqlValue             *value
){
	return ticker_value_format(value, panel->widget != NULL ? ticker_widget_get_format(panel->widget, field) :
		TICKER_VALUE_FORMAT_AUTO);
}

/* the fill of a value: gain or loss for a change field with a sign */
static const gchar *
dash_value_fill(
	const gchar *field,
	LqlValue    *value,
	DashColors  *colors
){
	gdouble number;

	if (dash_field_is_change(field) && value != NULL && lql_value_get_number(value, &number) && number != 0)
		return number > 0 ? colors->gain : colors->loss;
	return colors->foreground;
}

/* @text wrapped at spaces into lines of at most @width characters, in at
 * most @max_lines lines (the last one ellipsized when there is more) */
static void
dash_wrapped(
	GString     *svg,
	gdouble      x,
	gdouble      y,
	glong        width,
	guint        max_lines,
	const gchar *fill,
	const gchar *text
){
	g_auto(GStrv) words = NULL;
	g_autoptr(GString) line = g_string_new(NULL);
	guint lines;
	guint i;

	words = g_strsplit_set(text != NULL ? text : "", " \t\n", -1);
	lines = 0;
	for (i = 0; words[i] != NULL && lines < max_lines; i++) {
		glong have = g_utf8_strlen(line->str, -1);
		glong word = g_utf8_strlen(words[i], -1);

		if (word == 0)
			continue;
		if (have > 0 && have + 1 + word > width) {
			/* the line is full: the last allowed line takes the rest, cut */
			if (lines + 1 == max_lines) {
				g_string_append_printf(line, " %s", words[i]);
				break;
			}
			{
				g_autofree gchar *shown = dash_ellipsize(line->str, width);

				dash_text(svg, x, y + lines * DASH_LINE, "sans-serif", 13, "normal", fill, "start", shown);
			}
			lines++;
			g_string_truncate(line, 0);
		}
		if (line->len > 0)
			g_string_append_c(line, ' ');
		g_string_append(line, words[i]);
	}
	if (line->len > 0 && lines < max_lines) {
		g_autofree gchar *shown = NULL;

		/* words left over: the last line says so */
		if (words[i] != NULL && words[i + 1] != NULL && g_utf8_strlen(line->str, -1) <= width)
			g_string_append(line, " …");
		shown = dash_ellipsize(line->str, width);
		dash_text(svg, x, y + lines * DASH_LINE, "sans-serif", 13, "normal", fill, "start", shown);
	}
}

/* a widget's rows as a table: the columns that fit, the rows that fit */
static void
dash_table(
	GString              *svg,
	TickerDashboardPanel *panel,
	DashColors           *colors,
	gdouble               x,
	gdouble               y,
	gdouble               width,
	gdouble               height
){
	LqlTable *table = panel->table;
	g_autofree guint *widths = NULL;
	g_autofree gboolean *numeric = NULL;
	guint n_columns;
	guint n_rows;
	guint shown_columns;
	guint shown_rows;
	guint fit_rows;
	glong available;
	glong used;
	gdouble cx;
	guint c;
	guint r;

	n_columns = lql_table_get_n_columns(table);
	n_rows = lql_table_get_n_rows(table);
	if (n_columns == 0 || n_rows == 0) {
		dash_text(svg, x, y + 14, "sans-serif", 13, "normal", colors->muted, "start", "(no rows)");
		return;
	}

	/* how many rows fit under the header (one line kept for "… more") */
	fit_rows = height > DASH_TABLE_LINE * 2 ? (guint)((height - DASH_TABLE_LINE - 6) / DASH_TABLE_LINE) : 1;
	shown_rows = MIN(n_rows, fit_rows);
	if (shown_rows < n_rows && shown_rows > 1)
		shown_rows--;

	/* each column as wide as its header or widest shown cell, at most
	 * DASH_CELL_MAX characters; numbers are right aligned */
	widths = g_new0(guint, n_columns);
	numeric = g_new0(gboolean, n_columns);
	for (c = 0; c < n_columns; c++) {
		const gchar *name = lql_column_get_name(lql_table_get_column(table, c));
		g_autofree gchar *header = dash_humanize(name);

		widths[c] = (guint)g_utf8_strlen(header, -1);
		numeric[c] = TRUE;
		for (r = 0; r < shown_rows; r++) {
			LqlValue *value = lql_record_get(lql_table_get_row(table, r), name);
			g_autofree gchar *text = dash_format(panel, name, value);
			gdouble number;

			widths[c] = MAX(widths[c], (guint)g_utf8_strlen(text, -1));
			if (value != NULL && !lql_value_is_null(value) && !lql_value_get_number(value, &number))
				numeric[c] = FALSE;
		}
		widths[c] = MIN(widths[c], DASH_CELL_MAX);
	}

	/* the columns that fit the card's width, two characters apart */
	available = (glong)(width / DASH_MONO_CHAR);
	used = 0;
	for (shown_columns = 0; shown_columns < n_columns; shown_columns++) {
		glong need = (glong)widths[shown_columns] + (shown_columns > 0 ? 2 : 0);

		if (used + need > available) {
			/* a first column wider than the card is cut to fit */
			if (shown_columns == 0) {
				widths[0] = (guint)MAX(available, 4);
				shown_columns = 1;
			}
			break;
		}
		used += need;
	}

	/* the header, then a rule under it */
	cx = x;
	for (c = 0; c < shown_columns; c++) {
		g_autofree gchar *header = dash_humanize(lql_column_get_name(lql_table_get_column(table, c)));
		g_autofree gchar *shown = dash_ellipsize(header, widths[c]);

		dash_text(svg, numeric[c] ? cx + widths[c] * DASH_MONO_CHAR : cx, y + 13, "monospace", 12, "bold",
			colors->muted, numeric[c] ? "end" : "start", shown);
		cx += (widths[c] + 2) * DASH_MONO_CHAR;
	}
	g_string_append_printf(svg, "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"%s\"/>",
		x, y + 19, x + MIN(width, (used + 0.5) * DASH_MONO_CHAR), y + 19, colors->grid);

	/* the rows */
	for (r = 0; r < shown_rows; r++) {
		LqlRecord *row = lql_table_get_row(table, r);
		gdouble ry = y + 19 + (r + 1) * DASH_TABLE_LINE - 4;

		cx = x;
		for (c = 0; c < shown_columns; c++) {
			const gchar *name = lql_column_get_name(lql_table_get_column(table, c));
			LqlValue *value = lql_record_get(row, name);
			g_autofree gchar *text = dash_format(panel, name, value);
			g_autofree gchar *shown = dash_ellipsize(text, widths[c]);

			dash_text(svg, numeric[c] ? cx + widths[c] * DASH_MONO_CHAR : cx, ry, "monospace", 12, "normal",
				dash_value_fill(name, value, colors), numeric[c] ? "end" : "start", shown);
			cx += (widths[c] + 2) * DASH_MONO_CHAR;
		}
	}

	/* what did not fit */
	if (shown_rows < n_rows || shown_columns < n_columns) {
		g_autoptr(GString) more = g_string_new("…");

		if (shown_rows < n_rows)
			g_string_append_printf(more, " %u more rows", n_rows - shown_rows);
		if (shown_columns < n_columns)
			g_string_append_printf(more, "%s %u more columns", shown_rows < n_rows ? "," : "",
				n_columns - shown_columns);
		dash_text(svg, x, y + 19 + (shown_rows + 1) * DASH_TABLE_LINE - 4, "sans-serif", 12, "normal",
			colors->muted, "start", more->str);
	}
}

/* a stat widget: its first row's fields as tiles, NAME_change as a chip */
static void
dash_stat(
	GString              *svg,
	TickerDashboardPanel *panel,
	DashColors           *colors,
	gdouble               x,
	gdouble               y,
	gdouble               width,
	gdouble               height
){
	LqlRecord *row;
	g_autoptr(GPtrArray) fields = NULL;
	guint per_line;
	guint lines;
	gdouble tile_w;
	gdouble tile_h;
	gdouble top;
	guint i;

	if (lql_table_get_n_rows(panel->table) == 0) {
		dash_text(svg, x, y + 14, "sans-serif", 13, "normal", colors->muted, "start", "(no rows)");
		return;
	}
	row = lql_table_get_row(panel->table, 0);

	/* the tiles: every field but a NAME_change after the first */
	fields = g_ptr_array_new();
	for (i = 0; i < lql_record_get_n_fields(row); i++) {
		const gchar *field = lql_record_get_field_name(row, i);

		if (g_str_has_suffix(field, "_change") && i > 0)
			continue;
		g_ptr_array_add(fields, (gpointer)field);
	}
	if (fields->len == 0)
		return;

	/* as many to a line as fit at 150 px, at most six; centred vertically */
	per_line = CLAMP((guint)(width / 150), 1, MIN(fields->len, 6u));
	lines = (fields->len + per_line - 1) / per_line;
	tile_w = width / per_line;
	tile_h = 62;
	top = y + MAX(0, (height - lines * tile_h) / 2);
	for (i = 0; i < fields->len; i++) {
		const gchar *field = g_ptr_array_index(fields, i);
		LqlValue *value = lql_record_get(row, field);
		g_autofree gchar *change_field = g_strdup_printf("%s_change", field);
		LqlValue *change = lql_record_get(row, change_field);
		g_autofree gchar *label = dash_humanize(field);
		g_autofree gchar *label_shown = dash_ellipsize(label, (glong)(tile_w / 6.6));
		g_autofree gchar *text = dash_format(panel, field, value);
		g_autofree gchar *text_shown = dash_ellipsize(text, (glong)(tile_w / 13.5));
		gdouble tx = x + (i % per_line) * tile_w;
		gdouble ty = top + (i / per_line) * tile_h;
		gdouble number;

		if (ty + tile_h > y + height + 8)
			break;
		dash_text(svg, tx, ty + 14, "sans-serif", 12, "normal", colors->muted, "start", label_shown);
		dash_text(svg, tx, ty + 42, "sans-serif", 24, "600", dash_value_fill(field, value, colors), "start",
			text_shown);
		/* NAME_change beside NAME's value, with an arrow */
		if (change != NULL && lql_value_get_number(change, &number)) {
			g_autofree gchar *formatted = dash_format(panel, change_field, change);
			g_autofree gchar *chip = g_strdup_printf("%s %s", number >= 0 ? "▲" : "▼",
				formatted[0] == '-' ? formatted + 1 : formatted);
			gdouble after = tx + g_utf8_strlen(text_shown, -1) * 13.5 + 8;

			if (after + g_utf8_strlen(chip, -1) * 7 < tx + tile_w)
				dash_text(svg, after, ty + 40, "sans-serif", 13, "600", number >= 0 ? colors->gain : colors->loss,
					"start", chip);
		}
	}
}

/* a chart widget: LQL's SVG of the chart, scaled into the card; FALSE
 * when the chart cannot be drawn (the card then shows the table) */
static gboolean
dash_chart(
	GString              *svg,
	TickerDashboardPanel *panel,
	LqlChartTheme        *chart_theme,
	gdouble               x,
	gdouble               y,
	gdouble               width,
	gdouble               height
){
	g_autoptr(LqlChartModel) model = NULL;
	g_autofree gchar *drawn = NULL;
	guint w;
	guint h;

	if (lql_table_get_chart(panel->table) == NULL)
		return FALSE;
	model = lql_chart_model_new(panel->table, NULL, NULL);
	if (model == NULL)
		return FALSE;
	/* LQL draws at least 200x120; a smaller card scales it down */
	w = MAX((guint)width, 200u);
	h = MAX((guint)height, 120u);
	drawn = lql_chart_svg_render(model, w, h, TRUE, chart_theme);
	if (drawn == NULL)
		return FALSE;
	g_string_append_printf(svg, "<svg x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" viewBox=\"0 0 %u %u\">",
		x, y, width, height, w, h);
	g_string_append(svg, drawn);
	g_string_append(svg, "</svg>");
	return TRUE;
}

/* one card: its frame and title, then what its widget shows */
static void
dash_card(
	GString              *svg,
	TickerDashboardPanel *panel,
	DashColors           *colors,
	LqlChartTheme        *chart_theme,
	gdouble               x,
	gdouble               y,
	gdouble               width,
	gdouble               height
){
	g_autofree gchar *title = NULL;
	gdouble cx;
	gdouble cy;
	gdouble cw;
	gdouble ch;

	g_string_append_printf(svg, "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" rx=\"12\" "
		"fill=\"%s\" stroke=\"%s\"/>", x, y, width, height, colors->surface, colors->grid);
	title = dash_ellipsize(panel->widget != NULL ? panel->widget->title : panel->widget_id,
		(glong)((width - 2 * DASH_PAD) / 8.4));
	dash_text(svg, x + DASH_PAD, y + 28, "sans-serif", 15, "600", colors->foreground, "start", title);

	/* the content box under the title; everything in it is clipped to it */
	cx = x + DASH_PAD;
	cy = y + DASH_CARD_TITLE;
	cw = width - 2 * DASH_PAD;
	ch = height - DASH_CARD_TITLE - 12;
	if (ch < 10)
		return;
	g_string_append_printf(svg, "<svg x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" overflow=\"hidden\">",
		cx, cy, cw, ch);
	if (panel->table == NULL)
		dash_wrapped(svg, 0, 14, (glong)(cw / DASH_SANS_CHAR), MAX(1u, (guint)(ch / DASH_LINE)), colors->loss,
			panel->error != NULL ? panel->error : "it failed");
	else switch (panel->widget != NULL ? panel->widget->kind : TICKER_WIDGET_KIND_TABLE) {
	case TICKER_WIDGET_KIND_CHART:
		if (!dash_chart(svg, panel, chart_theme, 0, 0, cw, ch))
			dash_table(svg, panel, colors, 0, 0, cw, ch);
		break;
	case TICKER_WIDGET_KIND_STAT:
		dash_stat(svg, panel, colors, 0, 0, cw, ch);
		break;
	case TICKER_WIDGET_KIND_TEXT: {
		LqlTable *table = panel->table;
		g_autofree gchar *text = NULL;

		if (lql_table_get_n_rows(table) > 0 && lql_record_get_n_fields(lql_table_get_row(table, 0)) > 0)
			text = ticker_format_value(lql_record_get_field_value(lql_table_get_row(table, 0), 0));
		dash_wrapped(svg, 0, 14, (glong)(cw / DASH_SANS_CHAR), MAX(1u, (guint)(ch / DASH_LINE)),
			colors->foreground, text);
		break;
	}
	case TICKER_WIDGET_KIND_TABLE:
	default:
		dash_table(svg, panel, colors, 0, 0, cw, ch);
		break;
	}
	g_string_append(svg, "</svg>");
}

/*
 * dash_render:
 * The dashboard of @panels as an SVG document. With no @height the rows
 * are DASH_ROW pixels; with one the rows share it (at least DASH_MIN_ROW
 * each, the image growing when they need more). *@out_height is the
 * image's height.
 */
static gchar *
dash_render(
	const gchar *title,
	GPtrArray   *panels,
	guint        width,
	guint        height,
	TickerTheme *theme,
	guint       *out_height
){
	g_autoptr(GString) svg = g_string_new(NULL);
	g_autoptr(LqlChartTheme) chart_theme = NULL;
	g_autofree guint *columns = NULL;
	g_autofree guint *rows = NULL;
	DashColors colors;
	gdouble column_w;
	gdouble row_h;
	guint column;
	guint row;
	guint row_height;
	guint total_rows;
	guint image_h;
	guint i;

	/* places the cards as the GTK client does: a card that does not fit
	 * the rest of the line starts the next one, below the line's tallest */
	columns = g_new0(guint, MAX(panels->len, 1));
	rows = g_new0(guint, MAX(panels->len, 1));
	column = 0;
	row = 0;
	row_height = 0;
	for (i = 0; i < panels->len; i++) {
		TickerDashboardPanel *panel = g_ptr_array_index(panels, i);

		if (column + panel->width > DASH_COLUMNS) {
			row += row_height;
			column = 0;
			row_height = 0;
		}
		columns[i] = column;
		rows[i] = row;
		column += panel->width;
		row_height = MAX(row_height, panel->height);
	}
	total_rows = MAX(row + row_height, 1);

	/* the grid's cells, then the image's height */
	column_w = (width - 2.0 * DASH_MARGIN - (DASH_COLUMNS - 1) * DASH_SPACING) / DASH_COLUMNS;
	row_h = DASH_ROW;
	if (height > 0) {
		gdouble share = ((gdouble)height - 2.0 * DASH_MARGIN - DASH_HEADER - (total_rows - 1) * DASH_SPACING) /
			total_rows;

		row_h = MAX(share, DASH_MIN_ROW);
	}
	image_h = (guint)(2 * DASH_MARGIN + DASH_HEADER + total_rows * row_h + (total_rows - 1) * DASH_SPACING + 0.5);
	if (height > 0)
		image_h = MAX(image_h, height);
	*out_height = image_h;

	/* the page: background, the dashboard's title, the cards */
	dash_colors_init(&colors, theme);
	chart_theme = theme != NULL ? ticker_theme_to_chart_theme(theme) : NULL;
	g_string_append_printf(svg, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %u %u\" width=\"%u\" height=\"%u\" role=\"img\">",
		width, image_h, width, image_h);
	g_string_append(svg, "<title>");
	dash_append_escaped(svg, title);
	g_string_append(svg, "</title>");
	g_string_append_printf(svg, "<rect width=\"%u\" height=\"%u\" fill=\"%s\"/>", width, image_h, colors.background);
	{
		g_autofree gchar *shown = dash_ellipsize(title, (glong)((width - 2 * DASH_MARGIN) / 13.0));

		dash_text(svg, DASH_MARGIN, DASH_MARGIN + 26, "sans-serif", 24, "bold", colors.foreground, "start", shown);
	}
	for (i = 0; i < panels->len; i++) {
		TickerDashboardPanel *panel = g_ptr_array_index(panels, i);

		dash_card(svg, panel, &colors, chart_theme,
			DASH_MARGIN + columns[i] * (column_w + DASH_SPACING),
			DASH_MARGIN + DASH_HEADER + rows[i] * (row_h + DASH_SPACING),
			panel->width * column_w + (panel->width - 1) * DASH_SPACING,
			panel->height * row_h + (panel->height - 1) * DASH_SPACING);
	}
	g_string_append(svg, "</svg>\n");
	dash_colors_clear(&colors);
	return g_string_free(g_steal_pointer(&svg), FALSE);
}

#endif /* TICKER_CLIENT_IMAGES */

/**
 * ticker_client_image_render:
 * @result: a command's result
 * @format: SVG or PNG
 * @width: the image's width in pixels, or 0 for the default (960 for a
 *   chart, 1600 for a dashboard)
 * @height: the image's height in pixels, or 0 for the default (540 for a
 *   chart; a dashboard's rows are then 236 pixels each)
 * @theme: (nullable): the colours; %NULL draws LQL's light/dark CSS on
 *   no background
 * @error: return location for why there is no image
 *
 * Draws the chart attached to @result's table, or, for a dashboard's
 * result (one with panels), the whole dashboard: its widgets as cards on
 * a four-column grid, sharing @height between the rows (at least 120
 * pixels each; the image grows taller when they need more). A result
 * that is neither, or a table without a chart, is an
 * %TICKER_ERROR_INVALID_ARGUMENT that says where charts come from.
 *
 * Returns: (transfer full): the image's bytes, or %NULL
 */
GBytes *
ticker_client_image_render(
	TickerCommandResult   *result,
	TickerClientImageFormat   format,
	guint                  width,
	guint                  height,
	TickerTheme           *theme,
	GError               **error
){
#ifdef TICKER_CLIENT_IMAGES
	g_autoptr(LqlChartModel) model = NULL;
	g_autoptr(LqlChartTheme) chart_theme = NULL;
	g_autofree gchar *svg = NULL;
	LqlTable *table;
	GPtrArray *panels;
	GError *model_error = NULL;
	gsize length;

	/* a dashboard is drawn whole, its height from its rows */
	panels = ticker_command_result_get_panels(result);
	if (panels != NULL) {
		guint drawn_height;

		width = width != 0 ? width : DASH_DEFAULT_WIDTH;
		svg = dash_render(ticker_command_result_get_title(result), panels, width, height, theme, &drawn_height);
		if (format == TICKER_CLIENT_IMAGE_PNG)
			return svg_to_png(svg, width, drawn_height, error);
		length = strlen(svg);
		return g_bytes_new_take(g_steal_pointer(&svg), length);
	}
	if (width == 0 || height == 0) {
		width = TICKER_CLIENT_IMAGE_DEFAULT_WIDTH;
		height = TICKER_CLIENT_IMAGE_DEFAULT_HEIGHT;
	}

	/* only a table with a chart stage has something to draw */
	table = ticker_command_result_get_shape(result) == TICKER_RESULT_SHAPE_TABLE ?
		ticker_command_result_get_table(result) : NULL;
	if (table == NULL || lql_table_get_chart(table) == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"this result has no chart to draw: charts come from chart widgets (widget run), dashboards "
			"(dashboard run), forecasts (forecast run) and queries ending in '| chart ...' (query run)");
		return NULL;
	}
	model = lql_chart_model_new(table, NULL, &model_error);
	if (model == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_QUERY, "the chart cannot be drawn: %s", model_error->message);
		g_error_free(model_error);
		return NULL;
	}

	/* the SVG, in the theme's colours on its background */
	chart_theme = theme != NULL ? ticker_theme_to_chart_theme(theme) : NULL;
	svg = lql_chart_svg_render(model, width, height, FALSE, chart_theme);
	if (svg == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_FAILED, "the chart drew nothing");
		return NULL;
	}
	if (format == TICKER_CLIENT_IMAGE_PNG)
		return svg_to_png(svg, width, height, error);
	length = strlen(svg);
	return g_bytes_new_take(g_steal_pointer(&svg), length);
#else
	(void)result;
	(void)format;
	(void)width;
	(void)height;
	(void)theme;
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
		"this libreticker was built without charts (CHARTS=no): build it with cairo-devel and librsvg2-devel");
	return NULL;
#endif
}
