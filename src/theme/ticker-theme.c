/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-theme.c - colour themes.
 *
 *   name: catppuccin-mocha
 *   label: Catppuccin Mocha
 *   dark: true
 *   colors:
 *     background: "#1e1e2e"
 *     panel: "#181825"
 *     surface: "#313244"
 *     foreground: "#cdd6f4"
 *     muted: "#a6adc8"
 *     grid: "#45475a"
 *     accent: "#cba6f7"
 *     gain: "#a6e3a1"
 *     loss: "#f38ba8"
 *     warning: "#f9e2af"
 *   series: ["#89b4fa", "#a6e3a1", ...]    # exactly eight
 */

#include <string.h>

#include "ticker.h"
#include "ticker-theme-private.h"
#include "../config/ticker-catalog-private.h"

G_DEFINE_BOXED_TYPE(TickerTheme, ticker_theme, ticker_theme_ref, ticker_theme_unref)

/**
 * ticker_theme_ref:
 * @self: a theme
 *
 * Returns: (transfer full): @self
 */
TickerTheme *
ticker_theme_ref(
	TickerTheme *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_theme_unref:
 * @self: (transfer full) (nullable): a theme
 *
 * Drops a reference.
 */
void
ticker_theme_unref(
	TickerTheme *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->label);
	g_free(self);
}

/**
 * ticker_theme_to_chart_theme:
 * @self: a theme
 *
 * The theme as LQL draws charts: its background, text, muted text, grid
 * and series colours.
 *
 * Returns: (transfer full): the chart theme
 */
LqlChartTheme *
ticker_theme_to_chart_theme(
	TickerTheme *self
){
	guint series[8];
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	for (i = 0; i < 8; i++)
		series[i] = self->series[i];
	return lql_chart_theme_new(self->name, self->dark, self->surface, self->foreground,
		self->muted, self->grid, series);
}

/**
 * ticker_theme_color_to_string:
 * @color: 0xRRGGBB
 *
 * Returns: (transfer full): "#rrggbb"
 */
gchar *
ticker_theme_color_to_string(
	guint32 color
){
	return g_strdup_printf("#%06x", color & 0xffffff);
}

/* "#rrggbb" (or "rrggbb", "#rgb") as 0xRRGGBB */
static gboolean
parse_color(
	const gchar *text,
	guint32     *color
){
	gchar expanded[7];
	gsize length;
	guint64 value;

	if (text == NULL)
		return FALSE;
	if (*text == '#')
		text++;
	length = strlen(text);
	if (length == 3) {
		expanded[0] = expanded[1] = text[0];
		expanded[2] = expanded[3] = text[1];
		expanded[4] = expanded[5] = text[2];
		expanded[6] = '\0';
		text = expanded;
	} else if (length != 6) {
		return FALSE;
	}
	if (!g_ascii_string_to_unsigned(text, 16, 0, 0xffffff, &value, NULL))
		return FALSE;
	*color = (guint32)value;
	return TRUE;
}

/* the theme in a document, or NULL with an error naming the key */
static gpointer
load_theme(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	static const struct {
		const gchar *key;
		gsize        offset;
		gboolean     required;
	} colors[] = {
		{ "background", G_STRUCT_OFFSET(TickerTheme, background), TRUE },
		{ "panel", G_STRUCT_OFFSET(TickerTheme, panel), FALSE },
		{ "surface", G_STRUCT_OFFSET(TickerTheme, surface), FALSE },
		{ "foreground", G_STRUCT_OFFSET(TickerTheme, foreground), TRUE },
		{ "muted", G_STRUCT_OFFSET(TickerTheme, muted), TRUE },
		{ "grid", G_STRUCT_OFFSET(TickerTheme, grid), TRUE },
		{ "accent", G_STRUCT_OFFSET(TickerTheme, accent), TRUE },
		{ "gain", G_STRUCT_OFFSET(TickerTheme, gain), TRUE },
		{ "loss", G_STRUCT_OFFSET(TickerTheme, loss), TRUE },
		{ "warning", G_STRUCT_OFFSET(TickerTheme, warning), TRUE }
	};
	g_autoptr(TickerTheme) theme = NULL;
	g_auto(GStrv) series = NULL;
	YamlMapping *map;
	const gchar *name;
	GError *cause;
	guint i;

	name = ticker_yaml_string(root, "name");
	if (name == NULL || *name == '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: a theme needs a 'name'", origin);
		return NULL;
	}
	theme = g_new0(TickerTheme, 1);
	g_atomic_ref_count_init(&theme->ref_count);
	theme->name = g_strdup(name);
	theme->label = g_strdup(ticker_yaml_string(root, "label") != NULL ?
		ticker_yaml_string(root, "label") : name);
	theme->builtin = builtin;
	cause = NULL;
	if (!ticker_yaml_boolean(root, "dark", &theme->dark, origin, &cause) && cause != NULL) {
		g_propagate_error(error, cause);
		return NULL;
	}

	map = ticker_yaml_mapping(root, "colors");
	for (i = 0; i < G_N_ELEMENTS(colors); i++) {
		const gchar *text = ticker_yaml_string(map, colors[i].key);
		guint32 *slot = G_STRUCT_MEMBER_P(theme, colors[i].offset);

		if (text == NULL && !colors[i].required)
			continue;
		if (!parse_color(text, slot)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: colors.%s must be a colour such as \"#1e1e2e\"", origin, colors[i].key);
			return NULL;
		}
	}
	/* optional colours derive from the required ones */
	if (ticker_yaml_string(map, "panel") == NULL)
		theme->panel = theme->background;
	if (ticker_yaml_string(map, "surface") == NULL)
		theme->surface = theme->background;

	series = ticker_yaml_strv(root, "series");
	if (series == NULL || g_strv_length(series) != 8) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: 'series' must list exactly eight colours", origin);
		return NULL;
	}
	for (i = 0; i < 8; i++) {
		if (!parse_color(series[i], &theme->series[i])) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: series colour %u '%s' is not a colour", origin, i + 1, series[i]);
			return NULL;
		}
	}
	return g_steal_pointer(&theme);
}

static const gchar *
theme_name(
	gpointer item
){
	return ((TickerTheme *)item)->name;
}

/**
 * ticker_themes_load: (skip)
 * @user_dir: (nullable): the person's themes directory
 * @problems: (nullable): receives a message per broken file
 *
 * Returns: (transfer full) (element-type TickerTheme): every theme
 */
GPtrArray *
ticker_themes_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("themes", user_dir, load_theme, theme_name,
		(GDestroyNotify)ticker_theme_unref, problems);
}
