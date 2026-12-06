/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-cli-chart.c - a result's chart as an SVG or PNG image.
 *
 * A command's table can carry an LQL chart (a widget's or query's
 * `| chart` stage, a forecast). The chart model (liblql-tools) resolves
 * it into series, axes and ticks; LQL's SVG renderer draws it in the
 * chosen theme, and for PNG librsvg rasterizes that SVG onto a cairo
 * surface. Drawing is the client's, as in the GTK client: the library
 * only attaches the chart to the data.
 *
 * Built only with CHARTS=yes (cairo and librsvg found); without it the
 * functions say what is missing.
 */

#include <string.h>

#include "ticker-cli-chart.h"

#ifdef TICKER_CLI_CHARTS
#include <cairo.h>
#include <librsvg/rsvg.h>

#include "chart/lql-chart-model.h"
#include "chart/lql-chart-svg.h"
#endif

/**
 * ticker_cli_chart_format_from_string:
 * @text: "svg" or "png"
 * @format: (out): the image format
 *
 * Returns: %TRUE when @text names an image format
 */
gboolean
ticker_cli_chart_format_from_string(
	const gchar          *text,
	TickerCliChartFormat *format
){
	if (text == NULL)
		return FALSE;
	if (g_ascii_strcasecmp(text, "svg") == 0) {
		*format = TICKER_CLI_CHART_SVG;
		return TRUE;
	}
	if (g_ascii_strcasecmp(text, "png") == 0) {
		*format = TICKER_CLI_CHART_PNG;
		return TRUE;
	}
	return FALSE;
}

/**
 * ticker_cli_chart_parse_size:
 * @text: "WIDTHxHEIGHT", e.g. "1200x675"
 * @width: (out): the width in pixels
 * @height: (out): the height in pixels
 * @error: return location for why @text is not a size
 *
 * Each side is between TICKER_CLI_CHART_MIN_SIDE and
 * TICKER_CLI_CHART_MAX_SIDE pixels.
 *
 * Returns: %TRUE when @text is a size
 */
gboolean
ticker_cli_chart_parse_size(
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
	    !g_ascii_string_to_unsigned(sides[0], 10, TICKER_CLI_CHART_MIN_SIDE, TICKER_CLI_CHART_MAX_SIDE, &w, NULL) ||
	    !g_ascii_string_to_unsigned(sides[1], 10, TICKER_CLI_CHART_MIN_SIDE, TICKER_CLI_CHART_MAX_SIDE, &h, NULL)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"--size is WIDTHxHEIGHT, each %u to %u pixels (e.g. 1200x675), not '%s'",
			TICKER_CLI_CHART_MIN_SIDE, TICKER_CLI_CHART_MAX_SIDE, text != NULL ? text : "");
		return FALSE;
	}
	*width = (guint)w;
	*height = (guint)h;
	return TRUE;
}

#ifdef TICKER_CLI_CHARTS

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

#endif /* TICKER_CLI_CHARTS */

/**
 * ticker_cli_chart_render:
 * @result: a command's result
 * @format: SVG or PNG
 * @width: the image's width in pixels
 * @height: the image's height in pixels
 * @theme: (nullable): the colours; %NULL draws LQL's light/dark CSS on
 *   no background
 * @error: return location for why there is no image
 *
 * Draws the chart attached to @result's table. A result that is not a
 * table, or a table without a chart, is an %TICKER_ERROR_INVALID_ARGUMENT
 * that says where charts come from.
 *
 * Returns: (transfer full): the image's bytes, or %NULL
 */
GBytes *
ticker_cli_chart_render(
	TickerCommandResult   *result,
	TickerCliChartFormat   format,
	guint                  width,
	guint                  height,
	TickerTheme           *theme,
	GError               **error
){
#ifdef TICKER_CLI_CHARTS
	g_autoptr(LqlChartModel) model = NULL;
	g_autoptr(LqlChartTheme) chart_theme = NULL;
	g_autofree gchar *svg = NULL;
	LqlTable *table;
	GError *model_error = NULL;
	gsize length;

	/* only a table with a chart stage has something to draw */
	table = ticker_command_result_get_shape(result) == TICKER_RESULT_SHAPE_TABLE ?
		ticker_command_result_get_table(result) : NULL;
	if (table == NULL || lql_table_get_chart(table) == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"this result has no chart to draw: charts come from chart widgets (widget run), forecasts "
			"(forecast run) and queries ending in '| chart ...' (query run)");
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
	if (format == TICKER_CLI_CHART_PNG)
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
