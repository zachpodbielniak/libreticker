/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk.h - the GTK 4 client's private declarations.
 *
 * The client is a shell over libticker: every number it shows comes from
 * a command (widget.run, query.run, ...) run through the context, and
 * every colour from the active TickerTheme. Nothing here decides
 * anything about money.
 */

#ifndef TICKER_GTK_H
#define TICKER_GTK_H

#include <adwaita.h>
#include <gtk/gtk.h>

#include <ticker.h>

G_BEGIN_DECLS

/* ---------------------------------------------------------------------------
 * The chart: an LQL chart drawn natively with GtkSnapshot
 * ------------------------------------------------------------------------- */

#define TICKER_GTK_TYPE_CHART (ticker_gtk_chart_get_type())
G_DECLARE_FINAL_TYPE(TickerGtkChart, ticker_gtk_chart, TICKER_GTK, CHART, GtkWidget)

TickerGtkChart *
ticker_gtk_chart_new(
	void
);

gboolean
ticker_gtk_chart_set_table(
	TickerGtkChart  *self,
	LqlTable        *table,
	GError         **error
);

void
ticker_gtk_chart_set_theme(
	TickerGtkChart *self,
	TickerTheme    *theme
);

/* ---------------------------------------------------------------------------
 * A widget card on a dashboard
 * ------------------------------------------------------------------------- */

#define TICKER_GTK_TYPE_CARD (ticker_gtk_card_get_type())
G_DECLARE_FINAL_TYPE(TickerGtkCard, ticker_gtk_card, TICKER_GTK, CARD, GtkBox)

TickerGtkCard *
ticker_gtk_card_new(
	TickerContext   *context,
	TickerWidget    *widget,
	TickerDashboard *dashboard,
	gint             item,
	LqlRecord       *overrides
);

void
ticker_gtk_card_refresh(
	TickerGtkCard *self
);

guint
ticker_gtk_choice_index(
	LqlValue *choices,
	LqlValue *value
);

void
ticker_gtk_card_set_overrides(
	TickerGtkCard *self,
	LqlRecord     *overrides
);

void
ticker_gtk_card_set_theme(
	TickerGtkCard *self,
	TickerTheme   *theme
);

gboolean
ticker_gtk_card_is_loading(
	TickerGtkCard *self
);

TickerWidget *
ticker_gtk_card_get_widget(
	TickerGtkCard *self
);

/* shows a result table: chart, table, tiles or text by @kind */
GtkWidget *
ticker_gtk_result_view_new(
	LqlTable         *table,
	TickerWidgetKind  kind,
	TickerWidget     *widget,
	TickerTheme      *theme
);

/* ---------------------------------------------------------------------------
 * Pages
 * ------------------------------------------------------------------------- */

#define TICKER_GTK_TYPE_DASHBOARD_PAGE (ticker_gtk_dashboard_page_get_type())
G_DECLARE_FINAL_TYPE(TickerGtkDashboardPage, ticker_gtk_dashboard_page, TICKER_GTK,
	DASHBOARD_PAGE, GtkBox)

TickerGtkDashboardPage *
ticker_gtk_dashboard_page_new(
	TickerContext   *context,
	TickerDashboard *dashboard,
	TickerTheme     *theme
);

TickerGtkDashboardPage *
ticker_gtk_gallery_page_new(
	TickerContext *context,
	TickerTheme   *theme
);

void
ticker_gtk_dashboard_page_refresh(
	TickerGtkDashboardPage *self
);

void
ticker_gtk_dashboard_page_set_theme(
	TickerGtkDashboardPage *self,
	TickerTheme            *theme
);

void
ticker_gtk_dashboard_page_set_param(
	TickerGtkDashboardPage *self,
	const gchar            *name,
	const gchar            *text
);

guint
ticker_gtk_dashboard_page_count_loading(
	TickerGtkDashboardPage *self
);

GtkWidget *
ticker_gtk_query_page_new(
	TickerContext *context,
	TickerTheme   *theme
);

GtkWidget *
ticker_gtk_import_page_new(
	TickerContext *context
);

void
ticker_gtk_import_page_open(
	GtkWidget   *page,
	const gchar *path
);

gboolean
ticker_gtk_import_page_is_busy(
	GtkWidget *page
);

GtkWidget *
ticker_gtk_screens_page_new(
	TickerContext *context,
	TickerTheme   *theme
);

void
ticker_gtk_screens_page_open(
	GtkWidget   *root,
	const gchar *screen
);

gboolean
ticker_gtk_screens_page_is_busy(
	GtkWidget *root
);

GtkWidget *
ticker_gtk_widget_editor_new(
	TickerContext *context,
	TickerTheme   *theme,
	TickerWidget  *base,
	const gchar   *id
);

gboolean
ticker_gtk_widget_editor_is_busy(
	GtkWidget *page
);

GtkWidget *
ticker_gtk_dashboard_editor_new(
	TickerContext   *context,
	TickerDashboard *base,
	const gchar     *id
);

GtkWidget *
ticker_gtk_lookup_page_new(
	TickerContext *context
);

void
ticker_gtk_lookup_page_search(
	GtkWidget   *page,
	const gchar *text
);

gboolean
ticker_gtk_lookup_page_is_busy(
	GtkWidget *page
);

/* ---------------------------------------------------------------------------
 * The window
 * ------------------------------------------------------------------------- */

#define TICKER_GTK_TYPE_WINDOW (ticker_gtk_window_get_type())
G_DECLARE_FINAL_TYPE(TickerGtkWindow, ticker_gtk_window, TICKER_GTK, WINDOW, AdwApplicationWindow)

TickerGtkWindow *
ticker_gtk_window_new(
	AdwApplication *application,
	TickerContext  *context,
	const gchar    *page
);

gboolean
ticker_gtk_window_show_page(
	TickerGtkWindow *self,
	const gchar     *page
);

void
ticker_gtk_window_show_query(
	TickerGtkWindow *self,
	TickerWidget    *widget
);

void
ticker_gtk_window_toast(
	TickerGtkWindow *self,
	const gchar     *message
);

void
ticker_gtk_window_set_theme(
	TickerGtkWindow *self,
	const gchar     *name
);

guint
ticker_gtk_window_count_loading(
	TickerGtkWindow *self
);

void
ticker_gtk_window_set_page_param(
	TickerGtkWindow *self,
	const gchar     *name,
	const gchar     *value
);

void
ticker_gtk_window_lookup(
	TickerGtkWindow *self,
	const gchar     *text
);

void
ticker_gtk_window_import(
	TickerGtkWindow *self,
	const gchar     *path
);

/* ---------------------------------------------------------------------------
 * Style and helpers
 * ------------------------------------------------------------------------- */

void
ticker_gtk_style_apply(
	TickerTheme *theme
);

void
ticker_gtk_rgba(
	guint32  color,
	gdouble  alpha,
	GdkRGBA *rgba
);

gchar *
ticker_gtk_humanize(
	const gchar *field
);

gboolean
ticker_gtk_field_is_change(
	const gchar *field
);

GtkWidget *
ticker_gtk_chat_page_new(
	TickerContext *context
);

gboolean
ticker_gtk_chat_page_is_busy(
	GtkWidget *root
);

void
ticker_gtk_chat_page_send(
	GtkWidget   *root,
	const gchar *text
);

void
ticker_gtk_chat_page_show_session(
	GtkWidget *root,
	gint64     session
);

GdkTexture *
ticker_gtk_window_get_previous_page_shot(
	TickerGtkWindow  *self,
	const gchar     **title
);

TickerGtkWindow *
ticker_gtk_window_of(
	GtkWidget *widget
);

G_END_DECLS

#endif /* TICKER_GTK_H */
