/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-style.c - the theme as GTK CSS, and small shared helpers.
 *
 * Two layers, as in the other GLib clients: structural CSS written once
 * against libadwaita's named colours, and the theme's palette as
 * @define-color overrides of those names, replaced whenever the theme
 * changes. A person's ~/.config/libreticker/style.css loads last.
 */

#include <math.h>
#include <string.h>

#include "ticker-gtk.h"

static const gchar structure_css[] =
	"window.ticker-window { background: @window_bg_color; }\n"
	".ticker-sidebar { background: @sidebar_bg_color; }\n"
	".ticker-sidebar .navigation-sidebar row { margin: 1px 8px; border-radius: 9px; padding: 7px 10px; }\n"
	".ticker-sidebar .navigation-sidebar row:selected { background: alpha(@accent_bg_color, 0.22); }\n"
	".ticker-section { font-size: 8.5pt; font-weight: 700; letter-spacing: 1px; color: alpha(@window_fg_color, 0.55);"
	"  margin: 14px 18px 4px 18px; }\n"
	".ticker-brand { font-size: 13pt; font-weight: 800; letter-spacing: 0.5px; }\n"
	".ticker-brand-accent { color: @accent_color; }\n"
	".ticker-card { background: @card_bg_color; border-radius: 16px; padding: 14px 16px 12px 16px;"
	"  border: 1px solid alpha(@window_fg_color, 0.07);"
	"  box-shadow: 0 1px 3px alpha(black, 0.18), 0 6px 18px alpha(black, 0.10); }\n"
	".ticker-card-title { font-weight: 700; font-size: 10.5pt; }\n"
	".ticker-card-subtitle { font-size: 8pt; color: alpha(@window_fg_color, 0.55); }\n"
	".ticker-pill { font-size: 8pt; font-weight: 700; padding: 1px 8px; border-radius: 999px;"
	" color: @accent_color; background: alpha(@accent_bg_color, 0.16); }\n"
	".ticker-tile { padding: 4px 18px 4px 0; }\n"
	".ticker-tile-label { font-size: 8.5pt; color: alpha(@window_fg_color, 0.6); }\n"
	".ticker-tile-value { font-size: 20pt; font-weight: 800; font-feature-settings: \"tnum\"; }\n"
	".ticker-chip { border-radius: 999px; padding: 1px 8px; font-size: 8.5pt; font-weight: 700;"
	"  font-feature-settings: \"tnum\"; }\n"
	".ticker-chip.ticker-gain { background: alpha(@success_color, 0.16); }\n"
	".ticker-chip.ticker-loss { background: alpha(@error_color, 0.16); }\n"
	".ticker-gain { color: @success_color; }\n"
	".ticker-loss { color: @error_color; }\n"
	".ticker-num { font-feature-settings: \"tnum\"; }\n"
	".ticker-table { background: transparent; }\n"
	".ticker-table > header > button { font-size: 8.5pt; font-weight: 700;"
	"  color: alpha(@window_fg_color, 0.6); background: transparent; }\n"
	".ticker-table row { font-size: 9.5pt; }\n"
	".ticker-code { font-family: monospace; font-size: 10pt; background: alpha(@window_fg_color, 0.05);"
	"  border-radius: 10px; padding: 12px; }\n"
	".ticker-params { padding: 8px 18px; }\n"
	".ticker-page-title { font-size: 20pt; font-weight: 800; }\n"
	".ticker-page-subtitle { color: alpha(@window_fg_color, 0.6); }\n"
	".ticker-inspector { background: @sidebar_bg_color; }\n"
	".ticker-chat-sessions { background: @sidebar_bg_color; }\n"
	".ticker-chat-sessions .navigation-sidebar row { margin: 1px 8px; border-radius: 9px; padding: 6px 10px; }\n"
	".ticker-chat-sessions .navigation-sidebar row:selected { background: alpha(@accent_bg_color, 0.22); }\n"
	".ticker-chat-settings { padding: 10px 18px; }\n"
	".ticker-chat-message { border-radius: 16px; padding: 10px 14px; margin: 0 18px; }\n"
	".ticker-chat-user { background: alpha(@accent_bg_color, 0.20); }\n"
	".ticker-chat-assistant { background: @card_bg_color; border: 1px solid alpha(@window_fg_color, 0.07); }\n"
	".ticker-chat-error { background: alpha(@error_color, 0.12); }\n"
	".ticker-chat-live { border: 1px solid alpha(@accent_color, 0.45); }\n"
	".ticker-chat-meta { font-size: 8pt; color: alpha(@window_fg_color, 0.55); }\n"
	".ticker-chat-steps { font-size: 8.5pt; color: alpha(@window_fg_color, 0.7); }\n"
	".ticker-chat-step { font-family: monospace; font-size: 8.5pt; color: alpha(@window_fg_color, 0.7); }\n"
	".ticker-chat-image { border-radius: 10px; }\n"
	".ticker-chat-composer { background: @card_bg_color; border-radius: 16px; padding: 8px 10px;"
	"  border: 1px solid alpha(@window_fg_color, 0.10); }\n"
	".ticker-chat-input { background: transparent; font-size: 10.5pt; }\n"
	".ticker-chat-chip { background: alpha(@window_fg_color, 0.06); border-radius: 10px; padding: 3px 4px 3px 6px; }\n";

static GtkCssProvider *structure_provider;
static GtkCssProvider *palette_provider;
static GtkCssProvider *user_provider;

/**
 * ticker_gtk_rgba:
 * @color: 0xRRGGBB
 * @alpha: opacity
 * @rgba: (out caller-allocates): the colour
 */
void
ticker_gtk_rgba(
	guint32  color,
	gdouble  alpha,
	GdkRGBA *rgba
){
	rgba->red = ((color >> 16) & 0xff) / 255.0f;
	rgba->green = ((color >> 8) & 0xff) / 255.0f;
	rgba->blue = (color & 0xff) / 255.0f;
	rgba->alpha = (float)alpha;
}

/* a colour as CSS */
static gchar *
css_color(
	guint32 color
){
	return g_strdup_printf("#%06x", color & 0xffffff);
}

/* @a mixed toward @b by @t (0..1) */
static guint32
mix(
	guint32 a,
	guint32 b,
	gdouble t
){
	guint32 result;
	guint shift;

	result = 0;
	for (shift = 0; shift <= 16; shift += 8) {
		gdouble x = (a >> shift) & 0xff;
		gdouble y = (b >> shift) & 0xff;

		result |= ((guint32)lround(x + (y - x) * t) & 0xff) << shift;
	}
	return result;
}

/**
 * ticker_gtk_style_apply:
 * @theme: the theme
 *
 * Applies @theme to every window: its palette as libadwaita's named
 * colours, and dark or light to match.
 */
void
ticker_gtk_style_apply(
	TickerTheme *theme
){
	g_autoptr(GString) css = NULL;
	g_autofree gchar *user_css = NULL;
	GdkDisplay *display;
	static const struct {
		const gchar *name;
		gsize        offset;
	} names[] = {
		{ "window_bg_color", G_STRUCT_OFFSET(TickerTheme, background) },
		{ "view_bg_color", G_STRUCT_OFFSET(TickerTheme, background) },
		{ "window_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "view_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "headerbar_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "sidebar_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "card_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "popover_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "dialog_fg_color", G_STRUCT_OFFSET(TickerTheme, foreground) },
		{ "headerbar_bg_color", G_STRUCT_OFFSET(TickerTheme, background) },
		{ "sidebar_bg_color", G_STRUCT_OFFSET(TickerTheme, panel) },
		{ "card_bg_color", G_STRUCT_OFFSET(TickerTheme, surface) },
		{ "popover_bg_color", G_STRUCT_OFFSET(TickerTheme, surface) },
		{ "dialog_bg_color", G_STRUCT_OFFSET(TickerTheme, background) },
		{ "accent_bg_color", G_STRUCT_OFFSET(TickerTheme, accent) },
		{ "accent_color", G_STRUCT_OFFSET(TickerTheme, accent) },
		{ "success_color", G_STRUCT_OFFSET(TickerTheme, gain) },
		{ "error_color", G_STRUCT_OFFSET(TickerTheme, loss) },
		{ "destructive_color", G_STRUCT_OFFSET(TickerTheme, loss) },
		{ "warning_color", G_STRUCT_OFFSET(TickerTheme, warning) }
	};
	guint i;

	display = gdk_display_get_default();
	if (display == NULL || theme == NULL)
		return;
	if (structure_provider == NULL) {
		g_autofree gchar *dir = ticker_config_default_dir();
		g_autofree gchar *path = g_build_filename(dir, "style.css", NULL);

		structure_provider = gtk_css_provider_new();
		gtk_css_provider_load_from_string(structure_provider, structure_css);
		gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(structure_provider),
			GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
		palette_provider = gtk_css_provider_new();
		gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(palette_provider),
			GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
		if (g_file_get_contents(path, &user_css, NULL, NULL)) {
			user_provider = gtk_css_provider_new();
			gtk_css_provider_load_from_string(user_provider, user_css);
			gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(user_provider),
				GTK_STYLE_PROVIDER_PRIORITY_USER);
		}
	}

	adw_style_manager_set_color_scheme(adw_style_manager_get_default(),
		theme->dark ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_FORCE_LIGHT);
	css = g_string_new(NULL);
	for (i = 0; i < G_N_ELEMENTS(names); i++) {
		g_autofree gchar *value = css_color(*(guint32 *)G_STRUCT_MEMBER_P(theme, names[i].offset));

		g_string_append_printf(css, "@define-color %s %s;\n", names[i].name, value);
	}
	{
		/* the shade under a header bar, a touch off the background */
		g_autofree gchar *shade = css_color(mix(theme->background, theme->panel, 0.5));
		g_autofree gchar *accent_fg = css_color(theme->dark ? theme->panel : 0xffffff);

		g_string_append_printf(css, "@define-color headerbar_shade_color %s;\n", shade);
		g_string_append_printf(css, "@define-color accent_fg_color %s;\n", accent_fg);
	}
	gtk_css_provider_load_from_string(palette_provider, css->str);
}

/**
 * ticker_gtk_humanize:
 * @field: a field name ("dividend_yield", "pe_ttm")
 *
 * Returns: (transfer full): a label ("Dividend yield", "P/E (TTM)")
 */
gchar *
ticker_gtk_humanize(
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
	label = g_strdelimit(g_strdup(field), "_", ' ');
	if (label[0] != '\0')
		label[0] = g_ascii_toupper(label[0]);
	return label;
}

/**
 * ticker_gtk_field_is_change:
 * @field: a field name
 *
 * Returns: whether its sign means up or down (and is coloured so)
 */
gboolean
ticker_gtk_field_is_change(
	const gchar *field
){
	return field != NULL && (strstr(field, "change") != NULL || strstr(field, "growth") != NULL ||
		strstr(field, "move") != NULL || g_strcmp0(field, "cagr") == 0 ||
		g_strcmp0(field, "drawdown") == 0 || g_strcmp0(field, "best") == 0);
}

/**
 * ticker_gtk_window_of:
 * @widget: a widget in a libreticker window
 *
 * Returns: (transfer none) (nullable): its window
 */
TickerGtkWindow *
ticker_gtk_window_of(
	GtkWidget *widget
){
	GtkRoot *root;

	root = gtk_widget_get_root(widget);
	return root != NULL && TICKER_GTK_IS_WINDOW(root) ? TICKER_GTK_WINDOW(root) : NULL;
}
