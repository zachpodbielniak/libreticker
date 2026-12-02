/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-theme.h - colour themes, shared by every client and by charts.
 *
 * A theme is a palette: window and panel backgrounds, text, the accent,
 * the colours of gains and losses, and eight series colours for charts.
 * One theme is projected three ways: an LQL chart theme (SVG and
 * terminal charts), GTK CSS, and terminal colour pairs. Built-in themes
 * ship as YAML in the library; a person adds their own as
 * $XDG_CONFIG_HOME/libreticker/themes/<name>.yaml.
 */

#ifndef TICKER_THEME_H
#define TICKER_THEME_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>
#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerTheme:
 * @name: the unique name ("catppuccin-mocha")
 * @label: a human-readable name ("Catppuccin Mocha")
 * @dark: whether it is a dark theme
 * @builtin: whether it ships with libreticker
 * @background: the window background, 0xRRGGBB
 * @panel: the sidebar and header background
 * @surface: cards and raised surfaces
 * @foreground: text
 * @muted: secondary text
 * @grid: chart grid lines and borders
 * @accent: selection and focus
 * @gain: rising values
 * @loss: falling values
 * @warning: warnings and stale data
 * @series: eight chart series colours
 *
 * A colour theme. Treat it as immutable.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar    *name;
	gchar    *label;
	gboolean  dark;
	gboolean  builtin;
	guint32   background;
	guint32   panel;
	guint32   surface;
	guint32   foreground;
	guint32   muted;
	guint32   grid;
	guint32   accent;
	guint32   gain;
	guint32   loss;
	guint32   warning;
	guint32   series[8];
} TickerTheme;

GType
ticker_theme_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_THEME (ticker_theme_get_type())

TickerTheme *
ticker_theme_ref(
	TickerTheme *self
);

void
ticker_theme_unref(
	TickerTheme *self
);

LqlChartTheme *
ticker_theme_to_chart_theme(
	TickerTheme *self
);

gchar *
ticker_theme_color_to_string(
	guint32 color
);

GPtrArray *
ticker_context_list_themes(
	TickerContext *context
);

TickerTheme *
ticker_context_get_theme(
	TickerContext *context
);

TickerTheme *
ticker_context_lookup_theme(
	TickerContext *context,
	const gchar   *name
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerTheme, ticker_theme_unref)

G_END_DECLS

#endif /* TICKER_THEME_H */
