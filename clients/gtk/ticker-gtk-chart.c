/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-chart.c - LQL charts drawn natively with GtkSnapshot.
 *
 * The chart model (liblql-tools) resolves a result table and its chart
 * specification into series, categories, ranges and ticks; this widget
 * only draws it, in the active theme's colours:
 *
 *   line, area, scatter   paths with a soft gradient under the line, a
 *                         forecast's interval as a translucent band and
 *                         its continuation dashed in its own colour
 *   bar, stacked_bar      rounded bars per category (side by side, stacked)
 *   hbar                  a ranking: label, bar and value on one row
 *   sparkline             one small line per series with its last value
 *   histogram             bins as touching bars
 *   anything else         LQL's own SVG, rendered as a paintable
 *
 * Moving the pointer shows a crosshair (or highlights a bar) and a
 * tooltip with every series' value there.
 */

#include <math.h>
#include <string.h>

#include "ticker-gtk.h"

#include "chart/lql-chart-model.h"
#include "chart/lql-chart-svg.h"

#define CHART_PAD          (10.0)
#define CHART_TICK_GAP     (6.0)
#define CHART_LEGEND_ROW   (20.0)
#define CHART_SPARK_ROW    (34.0)

struct _TickerGtkChart
{
	GtkWidget parent_instance;

	LqlTable      *table;
	LqlChartModel *model;
	TickerTheme   *theme;
	GdkPaintable  *svg;         /* fallback for kinds drawn by LQL */
	gboolean       hover;
	gdouble        pointer_x;
	gdouble        pointer_y;
};

G_DEFINE_FINAL_TYPE(TickerGtkChart, ticker_gtk_chart, GTK_TYPE_WIDGET)

/* the plot area and the scales of the current frame */
typedef struct
{
	gdouble x;
	gdouble y;
	gdouble w;
	gdouble h;
	gdouble x_min;
	gdouble x_max;
	gdouble y_min;
	gdouble y_max;
} Plot;

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static void
color(
	TickerGtkChart *self,
	guint32         rgb,
	gdouble         alpha,
	GdkRGBA        *out
){
	(void)self;
	ticker_gtk_rgba(rgb, alpha, out);
}

static guint32
series_color(
	TickerGtkChart *self,
	guint           index
){
	return self->theme != NULL ? self->theme->series[index % 8] : 0x89b4fa;
}

static guint32
theme_color(
	TickerGtkChart *self,
	gsize           offset,
	guint32         fallback
){
	if (self->theme == NULL)
		return fallback;
	return *(guint32 *)G_STRUCT_MEMBER_P(self->theme, offset);
}

#define FG(self)    theme_color(self, G_STRUCT_OFFSET(TickerTheme, foreground), 0xcdd6f4)
#define MUTED(self) theme_color(self, G_STRUCT_OFFSET(TickerTheme, muted), 0xa6adc8)
#define GRID(self)  theme_color(self, G_STRUCT_OFFSET(TickerTheme, grid), 0x45475a)
#define SURF(self)  theme_color(self, G_STRUCT_OFFSET(TickerTheme, surface), 0x272739)
#define GAIN(self)  theme_color(self, G_STRUCT_OFFSET(TickerTheme, gain), 0xa6e3a1)
#define LOSS(self)  theme_color(self, G_STRUCT_OFFSET(TickerTheme, loss), 0xf38ba8)

/* a text layout at a point size and weight */
static PangoLayout *
layout(
	TickerGtkChart *self,
	const gchar    *text,
	gdouble         points,
	gboolean        bold
){
	PangoLayout *result;
	PangoFontDescription *font;

	result = gtk_widget_create_pango_layout(GTK_WIDGET(self), text);
	font = pango_font_description_copy(pango_context_get_font_description(
		pango_layout_get_context(result)));
	pango_font_description_set_size(font, (gint)(points * PANGO_SCALE));
	if (bold)
		pango_font_description_set_weight(font, PANGO_WEIGHT_SEMIBOLD);
	pango_layout_set_font_description(result, font);
	pango_font_description_free(font);
	return result;
}

/* draws @text with its top-left corner, centre or right edge at x */
static void
draw_text(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const gchar    *text,
	gdouble         x,
	gdouble         y,
	gdouble         align,      /* 0 left, 0.5 centre, 1 right */
	gdouble         points,
	gboolean        bold,
	guint32         rgb,
	gdouble         alpha
){
	g_autoptr(PangoLayout) text_layout = NULL;
	GdkRGBA rgba;
	gint width;
	gint height;

	text_layout = layout(self, text, points, bold);
	pango_layout_get_pixel_size(text_layout, &width, &height);
	color(self, rgb, alpha, &rgba);
	gtk_snapshot_save(snapshot);
	gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((float)(x - align * width), (float)y));
	gtk_snapshot_append_layout(snapshot, text_layout, &rgba);
	gtk_snapshot_restore(snapshot);
}

static gint
text_width(
	TickerGtkChart *self,
	const gchar    *text,
	gdouble         points
){
	g_autoptr(PangoLayout) text_layout = layout(self, text, points, FALSE);
	gint width;

	pango_layout_get_pixel_size(text_layout, &width, NULL);
	return width;
}

static void
fill_rect(
	GtkSnapshot *snapshot,
	gdouble      x,
	gdouble      y,
	gdouble      w,
	gdouble      h,
	gdouble      radius,
	GdkRGBA     *rgba
){
	GskRoundedRect rounded;
	graphene_rect_t bounds;

	if (w <= 0 || h <= 0)
		return;
	bounds = GRAPHENE_RECT_INIT((float)x, (float)y, (float)w, (float)h);
	gsk_rounded_rect_init_from_rect(&rounded, &bounds, (float)MIN(radius, MIN(w, h) / 2));
	gtk_snapshot_push_rounded_clip(snapshot, &rounded);
	gtk_snapshot_append_color(snapshot, rgba, &bounds);
	gtk_snapshot_pop(snapshot);
}

static void
stroke_line(
	GtkSnapshot *snapshot,
	gdouble      x1,
	gdouble      y1,
	gdouble      x2,
	gdouble      y2,
	gdouble      width,
	gboolean     dashed,
	GdkRGBA     *rgba
){
	g_autoptr(GskPathBuilder) builder = gsk_path_builder_new();
	g_autoptr(GskPath) path = NULL;
	g_autoptr(GskStroke) stroke = gsk_stroke_new((float)width);

	gsk_path_builder_move_to(builder, (float)x1, (float)y1);
	gsk_path_builder_line_to(builder, (float)x2, (float)y2);
	path = gsk_path_builder_free_to_path(g_steal_pointer(&builder));
	if (dashed) {
		const float dash[] = { 4.0f, 4.0f };

		gsk_stroke_set_dash(stroke, dash, 2);
	}
	gtk_snapshot_append_stroke(snapshot, path, stroke, rgba);
}

static gdouble
px_x(
	const Plot *plot,
	gdouble     x
){
	if (!(plot->x_max > plot->x_min))
		return plot->x + plot->w / 2;
	return plot->x + (x - plot->x_min) / (plot->x_max - plot->x_min) * plot->w;
}

static gdouble
px_y(
	TickerGtkChart *self,
	const Plot     *plot,
	gdouble         y
){
	gdouble t;

	t = lql_chart_model_y(self->model, y);
	if (!(plot->y_max > plot->y_min))
		return plot->y + plot->h / 2;
	return plot->y + plot->h - (t - plot->y_min) / (plot->y_max - plot->y_min) * plot->h;
}

/* an x position as text: a date for time axes, the category, a number */
static gchar *
x_label(
	TickerGtkChart *self,
	gdouble         x
){
	if (self->model->x_axis == LQL_CHART_AXIS_TIME) {
		g_autoptr(GDateTime) time = g_date_time_new_from_unix_utc((gint64)x);

		if (time == NULL)
			return g_strdup("");
		return g_date_time_format(time, ((gint64)x) % 86400 == 0 ? "%Y-%m-%d" : "%Y-%m-%d %H:%M");
	}
	if (self->model->x_axis == LQL_CHART_AXIS_CATEGORY) {
		gint index = (gint)round(x);

		if (index >= 0 && (guint)index < self->model->categories->len)
			return g_strdup(g_ptr_array_index(self->model->categories, index));
		return g_strdup("");
	}
	return lql_chart_format_number(x);
}

/* a value as the tooltip and labels show it */
static gchar *
value_label(
	gdouble value
){
	if (!isfinite(value))
		return g_strdup("—");
	if (fabs(value) >= 10000)
		return lql_chart_format_number(value);
	if (fabs(value) >= 100)
		return g_strdup_printf("%.1f", value);
	return g_strdup_printf("%.2f", value);
}

/* ---------------------------------------------------------------------------
 * Axes, grid and legend
 * ------------------------------------------------------------------------- */

/* the legend at the top; returns the height used */
static gdouble
draw_legend(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	gdouble         x,
	gdouble         y,
	gdouble         width
){
	gdouble cursor;
	guint i;
	gboolean any_forecast;

	if (self->model->series->len < 2 && !self->model->has_band && !self->model->has_forecast)
		return 0;
	if (self->model->no_legend)
		return 0;
	cursor = x;
	any_forecast = FALSE;
	for (i = 0; i < self->model->series->len; i++) {
		LqlChartSeries *series = g_ptr_array_index(self->model->series, i);
		GdkRGBA rgba;
		gint w;

		w = text_width(self, series->name, 8.5) + 22;
		if (cursor + w > x + width)
			break;
		color(self, series_color(self, i), 1.0, &rgba);
		fill_rect(snapshot, cursor, y + 5, 10, 10, 5, &rgba);
		draw_text(self, snapshot, series->name, cursor + 14, y + 1, 0, 8.5, FALSE, MUTED(self), 1.0);
		cursor += w;
		any_forecast = any_forecast || series->has_forecast;
	}
	if (any_forecast && cursor + 80 < x + width) {
		GdkRGBA rgba;

		color(self, series_color(self, lql_chart_model_forecast_colour(self->model, 0)), 1.0, &rgba);
		stroke_line(snapshot, cursor, y + 10, cursor + 12, y + 10, 2, TRUE, &rgba);
		draw_text(self, snapshot, "forecast", cursor + 16, y + 1, 0, 8.5, FALSE, MUTED(self), 1.0);
		cursor += text_width(self, "forecast", 8.5) + 30;
	}
	if (self->model->has_band && self->model->band_label != NULL && cursor + 90 < x + width) {
		GdkRGBA rgba;

		color(self, series_color(self, lql_chart_model_forecast_colour(self->model, 0)), 0.25, &rgba);
		fill_rect(snapshot, cursor, y + 5, 12, 10, 2, &rgba);
		draw_text(self, snapshot, self->model->band_label, cursor + 16, y + 1, 0, 8.5, FALSE,
			MUTED(self), 1.0);
	}
	return CHART_LEGEND_ROW;
}

/* horizontal grid lines with their labels on the left */
static void
draw_y_grid(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot,
	gdouble         label_right
){
	guint i;

	for (i = 0; i < self->model->y_ticks->len; i++) {
		LqlChartTick *tick = &g_array_index(self->model->y_ticks, LqlChartTick, i);
		gdouble y;
		GdkRGBA rgba;

		if (tick->value < plot->y_min - 1e-9 || tick->value > plot->y_max + 1e-9)
			continue;
		y = plot->y + plot->h - (tick->value - plot->y_min) / (plot->y_max - plot->y_min) * plot->h;
		color(self, GRID(self), fabs(tick->value) < 1e-12 ? 0.9 : 0.45, &rgba);
		stroke_line(snapshot, plot->x, y, plot->x + plot->w, y, 1, FALSE, &rgba);
		draw_text(self, snapshot, tick->label, label_right, y - 7, 1, 8, FALSE, MUTED(self), 0.9);
	}
}

/* x labels under the plot, thinned so they never overlap */
static void
draw_x_labels(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot
){
	gdouble last_right;
	guint step;
	guint i;
	guint n;

	n = self->model->x_ticks->len;
	if (n == 0)
		return;
	/* thin category labels to what fits */
	step = 1;
	if (self->model->x_axis == LQL_CHART_AXIS_CATEGORY) {
		gdouble widest = 0;

		for (i = 0; i < n; i++)
			widest = MAX(widest, text_width(self, g_array_index(self->model->x_ticks, LqlChartTick, i).label, 8));
		step = (guint)ceil((widest + 8) * n / MAX(plot->w, 1));
		step = MAX(step, 1);
	}
	last_right = -G_MAXDOUBLE;
	for (i = 0; i < n; i += step) {
		LqlChartTick *tick = &g_array_index(self->model->x_ticks, LqlChartTick, i);
		gdouble x = px_x(plot, tick->value);
		gint w = text_width(self, tick->label, 8);

		if (x - w / 2.0 < last_right + 6 || x < plot->x - 2 || x > plot->x + plot->w + 2)
			continue;
		draw_text(self, snapshot, tick->label, CLAMP(x, plot->x + w / 2.0, plot->x + plot->w - w / 2.0),
			plot->y + plot->h + CHART_TICK_GAP, 0.5, 8, FALSE, MUTED(self), 0.9);
		last_right = x + w / 2.0;
	}
}

/* reference lines: hline at y values, dashed, labelled at the right */
static void
draw_hlines(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot
){
	guint i;

	for (i = 0; i < self->model->hlines->len; i++) {
		LqlChartLine *line = &g_array_index(self->model->hlines, LqlChartLine, i);
		gdouble y = px_y(self, plot, line->value);
		GdkRGBA rgba;

		if (y < plot->y || y > plot->y + plot->h)
			continue;
		color(self, MUTED(self), 0.7, &rgba);
		stroke_line(snapshot, plot->x, y, plot->x + plot->w, y, 1, TRUE, &rgba);
		if (line->label != NULL)
			draw_text(self, snapshot, line->label, plot->x + plot->w - 2, y - 15, 1, 8, FALSE,
				MUTED(self), 1.0);
	}
}

/* ---------------------------------------------------------------------------
 * Lines, areas, scatter, bands
 * ------------------------------------------------------------------------- */

/* a series' points with x in [from, to) as one path per unbroken run */
static GskPath *
series_path(
	TickerGtkChart *self,
	const Plot     *plot,
	LqlChartSeries *series,
	gboolean        forecast_part,
	gboolean        close_to_base,
	gdouble         base_y
){
	g_autoptr(GskPathBuilder) builder = gsk_path_builder_new();
	gboolean drawing;
	gdouble run_start_x;
	gdouble last_x;
	guint i;

	drawing = FALSE;
	run_start_x = 0;
	last_x = 0;
	for (i = 0; i < series->x->len; i++) {
		gdouble y = g_array_index(series->y, gdouble, i);
		gboolean is_forecast = series->forecast != NULL && i < series->forecast->len &&
			g_array_index(series->forecast, gboolean, i);
		gdouble px;
		gdouble py;

		/* the forecast part starts at the last actual point, so they join */
		if (forecast_part && !is_forecast && !(i + 1 < series->x->len && series->forecast != NULL &&
				g_array_index(series->forecast, gboolean, i + 1)))
			continue;
		if (!forecast_part && is_forecast)
			break;
		if (!isfinite(y)) {
			if (drawing && close_to_base) {
				gsk_path_builder_line_to(builder, (float)last_x, (float)base_y);
				gsk_path_builder_line_to(builder, (float)run_start_x, (float)base_y);
				gsk_path_builder_close(builder);
			}
			drawing = FALSE;
			continue;
		}
		px = px_x(plot, g_array_index(series->x, gdouble, i));
		py = px_y(self, plot, y);
		if (!drawing) {
			gsk_path_builder_move_to(builder, (float)px, (float)py);
			run_start_x = px;
			drawing = TRUE;
		} else {
			gsk_path_builder_line_to(builder, (float)px, (float)py);
		}
		last_x = px;
	}
	if (drawing && close_to_base) {
		gsk_path_builder_line_to(builder, (float)last_x, (float)base_y);
		gsk_path_builder_line_to(builder, (float)run_start_x, (float)base_y);
		gsk_path_builder_close(builder);
	}
	return gsk_path_builder_free_to_path(g_steal_pointer(&builder));
}

/* the band between lower and upper as one closed path */
static GskPath *
band_path(
	TickerGtkChart *self,
	const Plot     *plot,
	LqlChartSeries *series
){
	g_autoptr(GskPathBuilder) builder = gsk_path_builder_new();
	gboolean started;
	gint i;

	started = FALSE;
	for (i = 0; i < (gint)series->x->len; i++) {
		gdouble upper = g_array_index(series->upper, gdouble, i);

		if (!isfinite(upper))
			continue;
		if (!started)
			gsk_path_builder_move_to(builder, (float)px_x(plot, g_array_index(series->x, gdouble, i)),
				(float)px_y(self, plot, upper));
		else
			gsk_path_builder_line_to(builder, (float)px_x(plot, g_array_index(series->x, gdouble, i)),
				(float)px_y(self, plot, upper));
		started = TRUE;
	}
	for (i = (gint)series->x->len - 1; started && i >= 0; i--) {
		gdouble lower = g_array_index(series->lower, gdouble, i);

		if (!isfinite(lower))
			continue;
		gsk_path_builder_line_to(builder, (float)px_x(plot, g_array_index(series->x, gdouble, i)),
			(float)px_y(self, plot, lower));
	}
	if (started)
		gsk_path_builder_close(builder);
	return gsk_path_builder_free_to_path(g_steal_pointer(&builder));
}

/* a vertical gradient fill of @path in @rgb from @top to clear */
static void
gradient_fill(
	GtkSnapshot *snapshot,
	GskPath     *path,
	const Plot  *plot,
	guint32      rgb,
	gdouble      top_alpha
){
	GskColorStop stops[2];
	graphene_rect_t bounds;

	bounds = GRAPHENE_RECT_INIT((float)plot->x, (float)plot->y, (float)plot->w, (float)plot->h);
	stops[0].offset = 0.0f;
	ticker_gtk_rgba(rgb, top_alpha, &stops[0].color);
	stops[1].offset = 1.0f;
	ticker_gtk_rgba(rgb, 0.0, &stops[1].color);
	gtk_snapshot_push_fill(snapshot, path, GSK_FILL_RULE_WINDING);
	gtk_snapshot_append_linear_gradient(snapshot, &bounds,
		&GRAPHENE_POINT_INIT((float)plot->x, (float)plot->y),
		&GRAPHENE_POINT_INIT((float)plot->x, (float)(plot->y + plot->h)), stops, 2);
	gtk_snapshot_pop(snapshot);
}

static void
draw_lines(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot
){
	LqlChartKind kind;
	gdouble base;
	guint i;
	guint j;

	kind = self->model->kind;
	base = px_y(self, plot, MAX(plot->y_min, MIN(0.0, plot->y_max)));
	if (!(plot->y_min <= 0 && plot->y_max >= 0))
		base = plot->y + plot->h;

	/* bands first, under everything */
	for (i = 0; i < self->model->series->len; i++) {
		LqlChartSeries *series = g_ptr_array_index(self->model->series, i);
		g_autoptr(GskPath) path = NULL;
		GdkRGBA rgba;

		if (series->lower == NULL || series->upper == NULL)
			continue;
		path = band_path(self, plot, series);
		color(self, series_color(self, lql_chart_model_forecast_colour(self->model, i)), 0.16, &rgba);
		gtk_snapshot_append_fill(snapshot, path, GSK_FILL_RULE_WINDING, &rgba);
	}

	for (i = 0; i < self->model->series->len; i++) {
		LqlChartSeries *series = g_ptr_array_index(self->model->series, i);
		guint32 rgb = series_color(self, i);
		GdkRGBA rgba;

		if (kind == LQL_CHART_SCATTER) {
			color(self, rgb, 0.85, &rgba);
			for (j = 0; j < series->x->len; j++) {
				gdouble y = g_array_index(series->y, gdouble, j);

				if (isfinite(y))
					fill_rect(snapshot, px_x(plot, g_array_index(series->x, gdouble, j)) - 2.5,
						px_y(self, plot, y) - 2.5, 5, 5, 2.5, &rgba);
			}
			continue;
		}
		/* the soft area under the line: strong for area charts, a hint for
		 * a lone line */
		if (kind == LQL_CHART_AREA || self->model->series->len == 1) {
			g_autoptr(GskPath) area = series_path(self, plot, series, FALSE, TRUE, base);

			gradient_fill(snapshot, area, plot, rgb, kind == LQL_CHART_AREA ? 0.38 : 0.20);
		}
		{
			g_autoptr(GskPath) line = series_path(self, plot, series, FALSE, FALSE, base);
			g_autoptr(GskStroke) stroke = gsk_stroke_new(self->model->series->len > 4 ? 1.6f : 2.2f);

			gsk_stroke_set_line_join(stroke, GSK_LINE_JOIN_ROUND);
			gsk_stroke_set_line_cap(stroke, GSK_LINE_CAP_ROUND);
			color(self, rgb, 1.0, &rgba);
			gtk_snapshot_append_stroke(snapshot, line, stroke, &rgba);
		}
		if (series->has_forecast) {
			g_autoptr(GskPath) future = series_path(self, plot, series, TRUE, FALSE, base);
			g_autoptr(GskStroke) stroke = gsk_stroke_new(2.0f);
			const float dash[] = { 5.0f, 4.0f };

			gsk_stroke_set_dash(stroke, dash, 2);
			color(self, series_color(self, lql_chart_model_forecast_colour(self->model, i)), 1.0, &rgba);
			gtk_snapshot_append_stroke(snapshot, future, stroke, &rgba);
		}
		/* marked points (anomalies) */
		for (j = 0; series->marked != NULL && j < series->marked->len; j++) {
			if (!g_array_index(series->marked, gboolean, j))
				continue;
			color(self, LOSS(self), 1.0, &rgba);
			fill_rect(snapshot, px_x(plot, g_array_index(series->x, gdouble, j)) - 3.5,
				px_y(self, plot, g_array_index(series->y, gdouble, j)) - 3.5, 7, 7, 3.5, &rgba);
		}
	}
}

/* ---------------------------------------------------------------------------
 * Bars
 * ------------------------------------------------------------------------- */

static gint
hovered_category(
	TickerGtkChart *self,
	const Plot     *plot
){
	gdouble data_x;

	if (!self->hover || self->pointer_x < plot->x || self->pointer_x > plot->x + plot->w)
		return -1;
	data_x = plot->x_min + (self->pointer_x - plot->x) / plot->w * (plot->x_max - plot->x_min);
	return (gint)round(data_x);
}

static void
draw_bars(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot
){
	gboolean stacked;
	guint n_categories;
	guint n_series;
	gdouble slot;
	gint hovered;
	guint c;
	guint i;
	guint j;

	stacked = self->model->kind == LQL_CHART_STACKED_BAR;
	n_categories = MAX(self->model->categories->len, 1u);
	n_series = MAX(self->model->series->len, 1u);
	slot = plot->w / n_categories;
	hovered = hovered_category(self, plot);

	/* the hovered category's slot, softly highlighted */
	if (hovered >= 0 && (guint)hovered < n_categories) {
		GdkRGBA rgba;

		color(self, FG(self), 0.06, &rgba);
		fill_rect(snapshot, plot->x + hovered * slot, plot->y, slot, plot->h, 4, &rgba);
	}

	for (c = 0; c < n_categories; c++) {
		gdouble positive = 0;
		gdouble negative = 0;

		for (i = 0; i < self->model->series->len; i++) {
			LqlChartSeries *series = g_ptr_array_index(self->model->series, i);

			for (j = 0; j < series->x->len; j++) {
				gdouble value = g_array_index(series->y, gdouble, j);
				gdouble bottom;
				gdouble top;
				gdouble bx;
				gdouble bw;
				GdkRGBA rgba;

				if ((guint)round(g_array_index(series->x, gdouble, j)) != c || !isfinite(value))
					continue;
				if (stacked) {
					gdouble from = value >= 0 ? positive : negative;

					bottom = px_y(self, plot, from);
					top = px_y(self, plot, from + value);
					if (value >= 0)
						positive += value;
					else
						negative += value;
					bw = slot * 0.62;
					bx = plot->x + c * slot + (slot - bw) / 2;
				} else {
					bottom = px_y(self, plot, 0);
					top = px_y(self, plot, value);
					bw = slot * 0.72 / n_series;
					bx = plot->x + c * slot + slot * 0.14 + i * bw;
				}
				color(self, series_color(self, i), hovered == (gint)c ? 1.0 : 0.88, &rgba);
				fill_rect(snapshot, bx + 0.5, MIN(top, bottom), MAX(bw - 1, 1), fabs(bottom - top),
					stacked ? 2 : 3, &rgba);
			}
		}
	}
}

/* horizontal bars: category label, bar, value; returns nothing drawn
 * when there is no room */
static void
draw_hbars(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	gdouble         x,
	gdouble         y,
	gdouble         w,
	gdouble         h
){
	LqlChartSeries *series;
	gdouble label_w;
	gdouble value_w;
	gdouble row;
	gdouble zero;
	gdouble lo;
	gdouble hi;
	gint hovered;
	guint i;

	if (self->model->series->len == 0)
		return;
	series = g_ptr_array_index(self->model->series, 0);
	label_w = 0;
	value_w = 0;
	lo = 0;
	hi = 0;
	for (i = 0; i < series->x->len; i++) {
		gdouble value = g_array_index(series->y, gdouble, i);
		g_autofree gchar *text = value_label(value);
		g_autofree gchar *name = x_label(self, g_array_index(series->x, gdouble, i));

		label_w = MAX(label_w, text_width(self, name, 9));
		value_w = MAX(value_w, text_width(self, text, 9));
		if (isfinite(value)) {
			lo = MIN(lo, value);
			hi = MAX(hi, value);
		}
	}
	label_w += 10;
	value_w += 10;
	row = MIN(h / MAX(series->x->len, 1u), 28.0);
	if (!(hi > lo))
		hi = lo + 1;
	zero = x + label_w + (0 - lo) / (hi - lo) * (w - label_w - value_w);
	hovered = self->hover ? (gint)floor((self->pointer_y - y) / row) : -1;

	for (i = 0; i < series->x->len; i++) {
		gdouble value = g_array_index(series->y, gdouble, i);
		g_autofree gchar *text = value_label(value);
		g_autofree gchar *name = x_label(self, g_array_index(series->x, gdouble, i));
		gdouble top = y + i * row;
		gdouble end;
		gdouble bar_h;
		guint32 rgb;
		GdkRGBA rgba;

		if (top + row > y + h + 0.5)
			break;
		if (hovered == (gint)i) {
			color(self, FG(self), 0.06, &rgba);
			fill_rect(snapshot, x, top, w, row, 4, &rgba);
		}
		draw_text(self, snapshot, name, x + label_w - 10, top + row / 2 - 8, 1, 9, FALSE, FG(self), 0.92);
		if (!isfinite(value))
			continue;
		end = x + label_w + (value - lo) / (hi - lo) * (w - label_w - value_w);
		bar_h = MIN(row * 0.64, 18);
		/* negative values in the loss colour, so a ranking reads at a glance */
		rgb = value < 0 ? LOSS(self) : series_color(self, 0);
		color(self, rgb, hovered == (gint)i ? 1.0 : 0.85, &rgba);
		fill_rect(snapshot, MIN(zero, end), top + (row - bar_h) / 2, MAX(fabs(end - zero), 1.5), bar_h, 3,
			&rgba);
		draw_text(self, snapshot, text, MAX(zero, end) + 6, top + row / 2 - 8, 0, 9, TRUE, FG(self), 0.95);
	}
	/* the zero line */
	{
		GdkRGBA rgba;

		color(self, GRID(self), 0.9, &rgba);
		stroke_line(snapshot, zero, y, zero, y + MIN(h, series->x->len * row), 1, FALSE, &rgba);
	}
}

/* ---------------------------------------------------------------------------
 * Sparklines
 * ------------------------------------------------------------------------- */

static void
draw_sparklines(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	gdouble         x,
	gdouble         y,
	gdouble         w,
	gdouble         h
){
	gdouble row;
	gdouble name_w;
	gdouble value_w;
	guint i;
	guint j;

	if (self->model->series->len == 0)
		return;
	row = MIN(h / self->model->series->len, 46.0);
	name_w = 0;
	for (i = 0; i < self->model->series->len; i++)
		name_w = MAX(name_w, text_width(self, ((LqlChartSeries *)g_ptr_array_index(self->model->series, i))->name, 9.5));
	name_w += 14;
	value_w = 120;

	for (i = 0; i < self->model->series->len; i++) {
		LqlChartSeries *series = g_ptr_array_index(self->model->series, i);
		gdouble lo = G_MAXDOUBLE;
		gdouble hi = -G_MAXDOUBLE;
		gdouble first = NAN;
		gdouble last = NAN;
		Plot mini;
		guint32 rgb;
		GdkRGBA rgba;
		g_autofree gchar *last_text = NULL;
		g_autofree gchar *change_text = NULL;
		gdouble top = y + i * row;

		if (top + row > y + h + 0.5)
			break;
		for (j = 0; j < series->y->len; j++) {
			gdouble v = g_array_index(series->y, gdouble, j);

			if (!isfinite(v))
				continue;
			lo = MIN(lo, v);
			hi = MAX(hi, v);
			if (isnan(first))
				first = v;
			last = v;
		}
		if (isnan(first))
			continue;
		rgb = last >= first ? GAIN(self) : LOSS(self);

		draw_text(self, snapshot, series->name, x, top + row / 2 - 9, 0, 9.5, TRUE, FG(self), 1.0);
		mini.x = x + name_w;
		mini.y = top + 6;
		mini.w = MAX(w - name_w - value_w, 20);
		mini.h = row - 12;
		mini.x_min = self->model->x_min;
		mini.x_max = self->model->x_max;
		mini.y_min = lql_chart_model_y(self->model, lo);
		mini.y_max = lql_chart_model_y(self->model, hi);
		if (!(mini.y_max > mini.y_min))
			mini.y_max = mini.y_min + 1;
		{
			g_autoptr(GskPath) area = series_path(self, &mini, series, FALSE, TRUE, mini.y + mini.h);
			g_autoptr(GskPath) line = series_path(self, &mini, series, FALSE, FALSE, mini.y + mini.h);
			g_autoptr(GskStroke) stroke = gsk_stroke_new(1.6f);

			gradient_fill(snapshot, area, &mini, rgb, 0.28);
			gsk_stroke_set_line_join(stroke, GSK_LINE_JOIN_ROUND);
			color(self, rgb, 1.0, &rgba);
			gtk_snapshot_append_stroke(snapshot, line, stroke, &rgba);
		}
		last_text = value_label(last);
		change_text = g_strdup_printf("%+.2f%%", first != 0 ? (last / first - 1) * 100 : 0);
		draw_text(self, snapshot, last_text, x + w, top + row / 2 - 15, 1, 9.5, TRUE, FG(self), 1.0);
		draw_text(self, snapshot, change_text, x + w, top + row / 2 + 1, 1, 8.5, FALSE, rgb, 1.0);
		if (i + 1 < self->model->series->len) {
			color(self, GRID(self), 0.35, &rgba);
			stroke_line(snapshot, x, top + row, x + w, top + row, 1, FALSE, &rgba);
		}
	}
}

/* ---------------------------------------------------------------------------
 * Hover
 * ------------------------------------------------------------------------- */

/* the index of the point of @series nearest to @data_x */
static gint
nearest_point(
	LqlChartSeries *series,
	gdouble         data_x
){
	gdouble best;
	gint index;
	guint i;

	best = G_MAXDOUBLE;
	index = -1;
	for (i = 0; i < series->x->len; i++) {
		gdouble d = fabs(g_array_index(series->x, gdouble, i) - data_x);

		if (d < best && isfinite(g_array_index(series->y, gdouble, i))) {
			best = d;
			index = (gint)i;
		}
	}
	return index;
}

/* the tooltip: a rounded panel near the pointer, inside the widget */
static void
draw_tooltip(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	GPtrArray      *lines,      /* "label" then "●name\tvalue" lines */
	GArray         *colors,     /* guint32 per value line */
	gdouble         anchor_x,
	gdouble         anchor_y
){
	gdouble width;
	gdouble height;
	gdouble bx;
	gdouble by;
	gdouble line_h;
	GdkRGBA rgba;
	guint i;

	line_h = 16;
	width = 0;
	for (i = 0; i < lines->len; i++)
		width = MAX(width, text_width(self, g_ptr_array_index(lines, i), 8.5) + (i > 0 ? 16 : 0));
	width += 18;
	height = lines->len * line_h + 10;
	bx = anchor_x + 14;
	by = anchor_y - height - 6;
	if (bx + width > gtk_widget_get_width(GTK_WIDGET(self)) - 2)
		bx = anchor_x - width - 14;
	bx = MAX(bx, 2);
	by = CLAMP(by, 2, MAX(gtk_widget_get_height(GTK_WIDGET(self)) - height - 2, 2));

	color(self, 0x000000, 0.25, &rgba);
	fill_rect(snapshot, bx + 1, by + 2, width, height, 7, &rgba);
	color(self, SURF(self), 0.97, &rgba);
	fill_rect(snapshot, bx, by, width, height, 7, &rgba);
	for (i = 0; i < lines->len; i++) {
		const gchar *text = g_ptr_array_index(lines, i);

		if (i == 0) {
			draw_text(self, snapshot, text, bx + 9, by + 5, 0, 8.5, TRUE, FG(self), 1.0);
			continue;
		}
		color(self, g_array_index(colors, guint32, i - 1), 1.0, &rgba);
		fill_rect(snapshot, bx + 9, by + 5 + i * line_h + 4, 8, 8, 4, &rgba);
		draw_text(self, snapshot, text, bx + 23, by + 5 + i * line_h, 0, 8.5, FALSE, FG(self), 0.95);
	}
}

static void
draw_hover(
	TickerGtkChart *self,
	GtkSnapshot    *snapshot,
	const Plot     *plot
){
	g_autoptr(GPtrArray) lines = NULL;
	g_autoptr(GArray) colors = NULL;
	gdouble data_x;
	gdouble cross_x;
	gboolean bars;
	gint category;
	guint i;
	GdkRGBA rgba;

	if (!self->hover || self->pointer_x < plot->x || self->pointer_x > plot->x + plot->w ||
	    self->pointer_y < plot->y || self->pointer_y > plot->y + plot->h || self->model->series->len == 0)
		return;
	lines = g_ptr_array_new_with_free_func(g_free);
	colors = g_array_new(FALSE, FALSE, sizeof(guint32));
	bars = self->model->kind == LQL_CHART_BAR || self->model->kind == LQL_CHART_STACKED_BAR ||
		self->model->kind == LQL_CHART_HISTOGRAM;
	data_x = plot->x_min + (self->pointer_x - plot->x) / plot->w * (plot->x_max - plot->x_min);
	category = (gint)round(data_x);

	/* the x of the nearest point of the longest series */
	cross_x = data_x;
	if (!bars) {
		LqlChartSeries *longest = g_ptr_array_index(self->model->series, 0);
		gint index;

		for (i = 1; i < self->model->series->len; i++)
			if (((LqlChartSeries *)g_ptr_array_index(self->model->series, i))->x->len > longest->x->len)
				longest = g_ptr_array_index(self->model->series, i);
		index = nearest_point(longest, data_x);
		if (index < 0)
			return;
		cross_x = g_array_index(longest->x, gdouble, index);
		color(self, FG(self), 0.35, &rgba);
		stroke_line(snapshot, px_x(plot, cross_x), plot->y, px_x(plot, cross_x), plot->y + plot->h, 1,
			TRUE, &rgba);
	}
	g_ptr_array_add(lines, x_label(self, bars ? category : cross_x));

	for (i = 0; i < self->model->series->len && lines->len < 10; i++) {
		LqlChartSeries *series = g_ptr_array_index(self->model->series, i);
		gint index = -1;
		guint j;
		g_autofree gchar *value = NULL;
		gdouble y;
		guint32 rgb;

		if (bars) {
			for (j = 0; j < series->x->len; j++)
				if ((gint)round(g_array_index(series->x, gdouble, j)) == category)
					index = (gint)j;
		} else {
			index = nearest_point(series, cross_x);
			if (index >= 0 && fabs(g_array_index(series->x, gdouble, index) - cross_x) >
					(plot->x_max - plot->x_min) / 50)
				index = -1;
		}
		if (index < 0)
			continue;
		y = g_array_index(series->y, gdouble, index);
		if (!isfinite(y))
			continue;
		rgb = series->forecast != NULL && (guint)index < series->forecast->len &&
			g_array_index(series->forecast, gboolean, index) ?
			series_color(self, lql_chart_model_forecast_colour(self->model, i)) : series_color(self, i);
		value = value_label(y);
		if (series->lower != NULL && isfinite(g_array_index(series->lower, gdouble, index))) {
			g_autofree gchar *lo = value_label(g_array_index(series->lower, gdouble, index));
			g_autofree gchar *hi = value_label(g_array_index(series->upper, gdouble, index));

			g_ptr_array_add(lines, g_strdup_printf("%s  %s  (%s – %s)", series->name, value, lo, hi));
		} else {
			g_ptr_array_add(lines, g_strdup_printf("%s  %s", series->name, value));
		}
		g_array_append_val(colors, rgb);
		if (!bars) {
			GdkRGBA dot;

			color(self, SURF(self), 1.0, &dot);
			fill_rect(snapshot, px_x(plot, g_array_index(series->x, gdouble, index)) - 5,
				px_y(self, plot, y) - 5, 10, 10, 5, &dot);
			color(self, rgb, 1.0, &dot);
			fill_rect(snapshot, px_x(plot, g_array_index(series->x, gdouble, index)) - 3.5,
				px_y(self, plot, y) - 3.5, 7, 7, 3.5, &dot);
		}
	}
	if (lines->len > 1)
		draw_tooltip(self, snapshot, lines, colors, self->pointer_x, self->pointer_y);
}

/* ---------------------------------------------------------------------------
 * GtkWidget
 * ------------------------------------------------------------------------- */

static void
ticker_gtk_chart_snapshot(
	GtkWidget   *widget,
	GtkSnapshot *snapshot
){
	TickerGtkChart *self;
	gdouble width;
	gdouble height;
	gdouble top;
	gdouble label_w;
	Plot plot;
	guint i;

	self = TICKER_GTK_CHART(widget);
	width = gtk_widget_get_width(widget);
	height = gtk_widget_get_height(widget);
	if (width < 40 || height < 40)
		return;

	if (self->svg != NULL) {
		gdk_paintable_snapshot(self->svg, snapshot, width, height);
		return;
	}
	if (self->model == NULL) {
		draw_text(self, snapshot, "Nothing to draw", width / 2, height / 2 - 8, 0.5, 10, FALSE,
			MUTED(self), 1.0);
		return;
	}

	/* title and legend */
	top = 0;
	if (self->model->title != NULL) {
		draw_text(self, snapshot, self->model->title, 2, 0, 0, 9.5, TRUE, FG(self), 0.9);
		top += 20;
	}
	if (self->model->kind != LQL_CHART_SPARKLINE && self->model->kind != LQL_CHART_HBAR)
		top += draw_legend(self, snapshot, 2, top, width - 4);

	if (self->model->kind == LQL_CHART_HBAR) {
		draw_hbars(self, snapshot, 2, top + 2, width - 4, height - top - 4);
		return;
	}
	if (self->model->kind == LQL_CHART_SPARKLINE) {
		draw_sparklines(self, snapshot, 2, top + 2, width - 4, height - top - 4);
		return;
	}

	/* the plot area: room for y labels on the left, x labels below */
	label_w = 0;
	for (i = 0; i < self->model->y_ticks->len; i++)
		label_w = MAX(label_w, text_width(self, g_array_index(self->model->y_ticks, LqlChartTick, i).label, 8));
	plot.x = label_w + CHART_TICK_GAP + 2;
	plot.y = top + CHART_PAD;
	plot.w = width - plot.x - CHART_PAD;
	plot.h = height - plot.y - 22;
	plot.x_min = self->model->x_min;
	plot.x_max = self->model->x_max;
	plot.y_min = self->model->y_min;
	plot.y_max = self->model->y_max;
	if (plot.w < 20 || plot.h < 20)
		return;

	draw_y_grid(self, snapshot, &plot, plot.x - CHART_TICK_GAP);
	draw_x_labels(self, snapshot, &plot);
	gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT((float)plot.x - 4, (float)plot.y - 4,
		(float)plot.w + 8, (float)plot.h + 8));
	switch (self->model->kind) {
	case LQL_CHART_BAR:
	case LQL_CHART_STACKED_BAR:
	case LQL_CHART_HISTOGRAM:
		draw_bars(self, snapshot, &plot);
		break;
	case LQL_CHART_LINE:
	case LQL_CHART_AREA:
	case LQL_CHART_SCATTER:
	case LQL_CHART_HBAR:
	case LQL_CHART_SPARKLINE:
	case LQL_CHART_HEATMAP:
	case LQL_CHART_BOX:
		draw_lines(self, snapshot, &plot);
		break;
	}
	draw_hlines(self, snapshot, &plot);
	gtk_snapshot_pop(snapshot);
	draw_hover(self, snapshot, &plot);
}

static void
ticker_gtk_chart_measure(
	GtkWidget      *widget,
	GtkOrientation  orientation,
	int             for_size,
	int            *minimum,
	int            *natural,
	int            *minimum_baseline,
	int            *natural_baseline
){
	TickerGtkChart *self;

	(void)for_size;
	self = TICKER_GTK_CHART(widget);
	*minimum_baseline = -1;
	*natural_baseline = -1;
	if (orientation == GTK_ORIENTATION_HORIZONTAL) {
		*minimum = 120;
		*natural = 420;
		return;
	}
	*minimum = 90;
	*natural = 220;
	/* a ranking or sparklines want a row per entry */
	if (self->model != NULL && self->model->series->len > 0 &&
	    (self->model->kind == LQL_CHART_HBAR || self->model->kind == LQL_CHART_SPARKLINE)) {
		guint rows = self->model->kind == LQL_CHART_HBAR ?
			((LqlChartSeries *)g_ptr_array_index(self->model->series, 0))->x->len : self->model->series->len;

		/* never below the minimum: one or two rows still get a usable chart */
		*natural = (gint)CLAMP(rows * (self->model->kind == LQL_CHART_HBAR ? 24 : 40) + 10, (guint)*minimum, 900);
	}
}

static void
on_motion(
	GtkEventControllerMotion *controller,
	gdouble                   x,
	gdouble                   y,
	gpointer                  user_data
){
	TickerGtkChart *self = user_data;

	(void)controller;
	self->hover = TRUE;
	self->pointer_x = x;
	self->pointer_y = y;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
on_leave(
	GtkEventControllerMotion *controller,
	gpointer                  user_data
){
	TickerGtkChart *self = user_data;

	(void)controller;
	self->hover = FALSE;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
ticker_gtk_chart_dispose(
	GObject *object
){
	TickerGtkChart *self = TICKER_GTK_CHART(object);

	g_clear_pointer(&self->model, lql_chart_model_free);
	g_clear_pointer(&self->table, lql_table_unref);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	g_clear_object(&self->svg);

	G_OBJECT_CLASS(ticker_gtk_chart_parent_class)->dispose(object);
}

static void
ticker_gtk_chart_class_init(
	TickerGtkChartClass *klass
){
	GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

	G_OBJECT_CLASS(klass)->dispose = ticker_gtk_chart_dispose;
	widget_class->snapshot = ticker_gtk_chart_snapshot;
	widget_class->measure = ticker_gtk_chart_measure;
	gtk_widget_class_set_css_name(widget_class, "tickerchart");
}

static void
ticker_gtk_chart_init(
	TickerGtkChart *self
){
	GtkEventController *motion;

	motion = gtk_event_controller_motion_new();
	g_signal_connect(motion, "motion", G_CALLBACK(on_motion), self);
	g_signal_connect(motion, "leave", G_CALLBACK(on_leave), self);
	gtk_widget_add_controller(GTK_WIDGET(self), motion);
	gtk_widget_set_hexpand(GTK_WIDGET(self), TRUE);
	gtk_widget_set_vexpand(GTK_WIDGET(self), TRUE);
}

/**
 * ticker_gtk_chart_new:
 *
 * Returns: (transfer full): an empty chart
 */
TickerGtkChart *
ticker_gtk_chart_new(
	void
){
	return g_object_new(TICKER_GTK_TYPE_CHART, NULL);
}

/* renders kinds this widget does not draw with LQL's SVG */
static void
use_svg(
	TickerGtkChart *self
){
	g_autoptr(LqlChartTheme) chart_theme = NULL;
	g_autofree gchar *svg = NULL;
	g_autoptr(GBytes) bytes = NULL;

	gsize length;

	chart_theme = self->theme != NULL ? ticker_theme_to_chart_theme(self->theme) : NULL;
	svg = lql_chart_svg_render(self->model, 640, 360, FALSE, chart_theme);
	if (svg == NULL)
		return;
	length = strlen(svg);
	bytes = g_bytes_new_take(g_steal_pointer(&svg), length);
	g_clear_object(&self->svg);
	self->svg = GDK_PAINTABLE(gtk_svg_new_from_bytes(bytes));
}

/**
 * ticker_gtk_chart_set_table:
 * @self: a chart
 * @table: a result table with a chart attached
 * @error: return location for why it cannot be drawn
 *
 * Returns: %FALSE when the table has nothing to draw
 */
gboolean
ticker_gtk_chart_set_table(
	TickerGtkChart  *self,
	LqlTable        *table,
	GError         **error
){
	LqlChartModel *model;

	g_return_val_if_fail(TICKER_GTK_IS_CHART(self), FALSE);

	model = lql_chart_model_new(table, NULL, error);
	if (model == NULL)
		return FALSE;
	g_clear_pointer(&self->model, lql_chart_model_free);
	g_clear_pointer(&self->table, lql_table_unref);
	g_clear_object(&self->svg);
	self->model = model;
	self->table = lql_table_ref(table);
	if (model->kind == LQL_CHART_HEATMAP || model->kind == LQL_CHART_BOX || model->facets != NULL)
		use_svg(self);
	gtk_widget_queue_resize(GTK_WIDGET(self));
	return TRUE;
}

/**
 * ticker_gtk_chart_set_theme:
 * @self: a chart
 * @theme: the colours to draw in
 *
 * Redraws in @theme.
 */
void
ticker_gtk_chart_set_theme(
	TickerGtkChart *self,
	TickerTheme    *theme
){
	g_return_if_fail(TICKER_GTK_IS_CHART(self));

	if (theme != NULL)
		ticker_theme_ref(theme);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	self->theme = theme;
	if (self->svg != NULL)
		use_svg(self);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}
