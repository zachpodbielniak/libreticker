/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-widget.h - widgets and dashboards: LQL queries with a title and
 * a place on a grid.
 *
 * A widget is one LQL query plus how to show its result (a chart, a
 * table, a headline number) and the parameters it takes ($symbol,
 * $symbols). A dashboard is a grid of widgets with parameters of its own
 * that flow into them. Both are YAML: the built-in ones ship in the
 * library, a person's own live in $XDG_CONFIG_HOME/libreticker/widgets/
 * and dashboards/, and any built-in's query can be read, copied and
 * changed. See docs/user/dashboards.org.
 */

#ifndef TICKER_WIDGET_H
#define TICKER_WIDGET_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>
#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerWidgetKind:
 * @TICKER_WIDGET_KIND_CHART: the query's chart (it ends in a chart stage)
 * @TICKER_WIDGET_KIND_TABLE: the rows as a table
 * @TICKER_WIDGET_KIND_STAT: headline numbers: the first row's fields, each
 *   a tile (a field named NAME_change beside NAME is its change)
 * @TICKER_WIDGET_KIND_TEXT: the first field of the first row as text
 *
 * How a widget shows its result.
 */
typedef enum
{
	TICKER_WIDGET_KIND_CHART = 0,
	TICKER_WIDGET_KIND_TABLE,
	TICKER_WIDGET_KIND_STAT,
	TICKER_WIDGET_KIND_TEXT
} TickerWidgetKind;

GType
ticker_widget_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_WIDGET_KIND (ticker_widget_kind_get_type())

/**
 * TickerValueFormat:
 * @TICKER_VALUE_FORMAT_AUTO: as the value's type suggests
 * @TICKER_VALUE_FORMAT_MONEY: an amount, two decimals and grouping
 * @TICKER_VALUE_FORMAT_PERCENT: a percentage already scaled ("1.25" is 1.25%)
 * @TICKER_VALUE_FORMAT_RATIO: a fraction shown as a percentage (0.0125 is 1.25%)
 * @TICKER_VALUE_FORMAT_NUMBER: a plain number with grouping
 * @TICKER_VALUE_FORMAT_COMPACT: a large number abbreviated (1.2B)
 * @TICKER_VALUE_FORMAT_DATE: a date
 *
 * How a field's values are shown in tables and tiles.
 */
typedef enum
{
	TICKER_VALUE_FORMAT_AUTO = 0,
	TICKER_VALUE_FORMAT_MONEY,
	TICKER_VALUE_FORMAT_PERCENT,
	TICKER_VALUE_FORMAT_RATIO,
	TICKER_VALUE_FORMAT_NUMBER,
	TICKER_VALUE_FORMAT_COMPACT,
	TICKER_VALUE_FORMAT_DATE
} TickerValueFormat;

GType
ticker_value_format_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_VALUE_FORMAT (ticker_value_format_get_type())

gchar *
ticker_value_format(
	LqlValue          *value,
	TickerValueFormat  format
);

/**
 * TickerWidget:
 * @id: the unique dotted id ("income.monthly")
 * @title: the heading shown above it
 * @description: (nullable): what it shows, for tooltips and the gallery
 * @kind: how the result is shown
 * @query: the LQL query
 * @width: grid columns it spans (1 to 4)
 * @height: grid rows it spans (1 to 4)
 * @params: the parameters it takes, a record of name to default value
 * @param_docs: what each parameter means, a record of name to text
 * @formats: (nullable): how fields are shown, a record of field name to
 *   format nick ("money", "percent", ...)
 * @builtin: whether it ships with libreticker
 * @origin: the file or resource it was read from
 * @param_choices: the values a parameter offers, when it lists them: a
 *   record of name to an array of records with "value" and "label";
 *   clients show them as a drop-down (other values are still accepted)
 *
 * A widget definition. Treat it as immutable.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar            *id;
	gchar            *title;
	gchar            *description;
	TickerWidgetKind  kind;
	gchar            *query;
	guint             width;
	guint             height;
	LqlRecord        *params;
	LqlRecord        *param_docs;
	LqlRecord        *formats;
	gboolean          builtin;
	gchar            *origin;
	LqlRecord        *param_choices;
} TickerWidget;

GType
ticker_widget_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_WIDGET (ticker_widget_get_type())

TickerWidget *
ticker_widget_ref(
	TickerWidget *self
);

void
ticker_widget_unref(
	TickerWidget *self
);

TickerValueFormat
ticker_widget_get_format(
	TickerWidget *self,
	const gchar  *field
);

gchar *
ticker_widget_to_yaml(
	TickerWidget *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerWidget, ticker_widget_unref)

/**
 * TickerDashboardItem:
 * @widget: the widget's id
 * @params: (nullable): values for its parameters that override the
 *   dashboard's and the widget's own
 * @width: columns, or 0 for the widget's own width
 * @height: rows, or 0 for the widget's own height
 *
 * One widget placed on a dashboard.
 */
typedef struct
{
	gchar     *widget;
	LqlRecord *params;
	guint      width;
	guint      height;
} TickerDashboardItem;

/**
 * TickerDashboard:
 * @id: the unique id ("income")
 * @title: the name shown in navigation
 * @description: (nullable): what it is for
 * @icon: (nullable): a symbolic icon name for clients
 * @params: the dashboard's parameters, name to default value; they flow
 *   into every widget with a parameter of the same name
 * @param_docs: what each parameter means
 * @items: (element-type TickerDashboardItem): the widgets, in reading order
 * @builtin: whether it ships with libreticker
 * @origin: the file or resource it was read from
 * @param_choices: the values a parameter offers, as for #TickerWidget
 *
 * A dashboard definition. Treat it as immutable.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar     *id;
	gchar     *title;
	gchar     *description;
	gchar     *icon;
	LqlRecord *params;
	LqlRecord *param_docs;
	GPtrArray *items;
	gboolean   builtin;
	gchar     *origin;
	LqlRecord *param_choices;
} TickerDashboard;

GType
ticker_dashboard_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DASHBOARD (ticker_dashboard_get_type())

TickerDashboard *
ticker_dashboard_ref(
	TickerDashboard *self
);

void
ticker_dashboard_unref(
	TickerDashboard *self
);

guint
ticker_dashboard_get_n_items(
	TickerDashboard *self
);

TickerDashboardItem *
ticker_dashboard_get_item(
	TickerDashboard *self,
	guint            index
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerDashboard, ticker_dashboard_unref)

/**
 * TickerDashboardPanel:
 * @widget_id: the widget's id, as the dashboard names it
 * @widget: (nullable): the widget, or %NULL when there is no widget of
 *   that id
 * @width: the columns it spans on the four-column grid, 1 to 4
 * @height: the rows it spans, 1 to 4
 * @table: (nullable): its rows (with the chart, when its query has one),
 *   or %NULL when it failed
 * @error: (nullable): why it has no rows
 *
 * One widget of a dashboard after it ran: what a client needs to draw
 * the dashboard without running it again. dashboard.run attaches one per
 * item to its result (ticker_command_result_get_panels()). Treat it as
 * immutable.
 */
struct _TickerDashboardPanel
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar        *widget_id;
	TickerWidget *widget;
	guint         width;
	guint         height;
	LqlTable     *table;
	gchar        *error;
};

GType
ticker_dashboard_panel_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DASHBOARD_PANEL (ticker_dashboard_panel_get_type())

TickerDashboardPanel *
ticker_dashboard_panel_new(
	const gchar         *widget_id,
	TickerWidget        *widget,
	TickerDashboardItem *item,
	LqlTable            *table,
	const gchar         *error
);

TickerDashboardPanel *
ticker_dashboard_panel_ref(
	TickerDashboardPanel *self
);

void
ticker_dashboard_panel_unref(
	TickerDashboardPanel *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerDashboardPanel, ticker_dashboard_panel_unref)

/* catalogues, through the context */

GPtrArray *
ticker_context_list_widgets(
	TickerContext *context
);

TickerWidget *
ticker_context_lookup_widget(
	TickerContext *context,
	const gchar   *id
);

GPtrArray *
ticker_context_list_dashboards(
	TickerContext *context
);

TickerDashboard *
ticker_context_lookup_dashboard(
	TickerContext *context,
	const gchar   *id
);

TickerWidget *
ticker_widget_new(
	const gchar      *id,
	TickerWidgetKind  kind,
	const gchar      *query
);

TickerWidget *
ticker_widget_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
);

TickerDashboard *
ticker_dashboard_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
);

gchar *
ticker_dashboard_to_yaml(
	TickerDashboard *self
);

gchar *
ticker_context_save_widget(
	TickerContext  *context,
	const gchar    *yaml,
	gboolean        replace,
	GError        **error
);

gboolean
ticker_context_delete_widget(
	TickerContext  *context,
	const gchar    *id,
	GError        **error
);

gchar *
ticker_context_save_dashboard(
	TickerContext  *context,
	const gchar    *yaml,
	gboolean        replace,
	GError        **error
);

gboolean
ticker_context_delete_dashboard(
	TickerContext  *context,
	const gchar    *id,
	GError        **error
);

void
ticker_context_reload_catalogs(
	TickerContext *context
);

/* running */

LqlRecord *
ticker_widget_bind_params(
	TickerWidget        *widget,
	TickerDashboard     *dashboard,
	TickerDashboardItem *item,
	LqlRecord           *overrides
);

void
ticker_widget_run_async(
	TickerContext       *context,
	TickerWidget        *widget,
	LqlRecord           *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

LqlTable *
ticker_widget_run_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
);

G_END_DECLS

#endif /* TICKER_WIDGET_H */
