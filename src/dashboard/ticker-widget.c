/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-widget.c - widgets and dashboards.
 *
 * A widget file:
 *
 *   id: income.monthly
 *   title: Monthly dividends per share
 *   description: What one share of each symbol paid, month by month.
 *   kind: chart                     # chart, table, stat, text
 *   size: [2, 1]                    # columns x rows on a 4-column grid
 *   params:
 *     symbols:
 *       default: [O, MAIN, STAG]
 *       description: The symbols to show
 *   formats:                        # how fields are shown
 *     income: money
 *   query: |
 *     dividends $symbols, from: "-2y"
 *     | summarize income = sum(amount), by: {month = start_of_month(pay_date), symbol}
 *     | chart stacked_bar, x: month, y: income, by: symbol
 *
 * A dashboard file:
 *
 *   id: income
 *   title: Income
 *   icon: wallet-symbolic
 *   params:
 *     symbols: { default: [O, MAIN, KO], description: The payers to follow }
 *   items:
 *     - widget: income.monthly
 *     - { widget: income.calendar, size: [2, 2] }
 *     - { widget: instrument.price, params: { symbol: KO } }
 *
 * A widget's parameter takes, in increasing precedence: its own default,
 * the dashboard's parameter of the same name, the item's value (where
 * "$name" names a dashboard parameter), and the caller's override.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <glib/gstdio.h>

#include "ticker.h"
#include "ticker-widget-private.h"
#include "../config/ticker-catalog-private.h"

G_DEFINE_ENUM_TYPE(TickerWidgetKind, ticker_widget_kind,
	G_DEFINE_ENUM_VALUE(TICKER_WIDGET_KIND_CHART, "chart"),
	G_DEFINE_ENUM_VALUE(TICKER_WIDGET_KIND_TABLE, "table"),
	G_DEFINE_ENUM_VALUE(TICKER_WIDGET_KIND_STAT, "stat"),
	G_DEFINE_ENUM_VALUE(TICKER_WIDGET_KIND_TEXT, "text"))

G_DEFINE_ENUM_TYPE(TickerValueFormat, ticker_value_format,
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_AUTO, "auto"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_MONEY, "money"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_PERCENT, "percent"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_RATIO, "ratio"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_NUMBER, "number"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_COMPACT, "compact"),
	G_DEFINE_ENUM_VALUE(TICKER_VALUE_FORMAT_DATE, "date"))

G_DEFINE_BOXED_TYPE(TickerWidget, ticker_widget, ticker_widget_ref, ticker_widget_unref)
G_DEFINE_BOXED_TYPE(TickerDashboard, ticker_dashboard, ticker_dashboard_ref, ticker_dashboard_unref)
G_DEFINE_BOXED_TYPE(TickerDashboardPanel, ticker_dashboard_panel, ticker_dashboard_panel_ref,
	ticker_dashboard_panel_unref)

/* ---------------------------------------------------------------------------
 * Value formats
 * ------------------------------------------------------------------------- */

/* @value with thousands separators and @places decimals */
static gchar *
grouped(
	gdouble value,
	guint   places
){
	TickerDecimal d;

	if (!ticker_decimal_from_double(value, &d, NULL))
		return g_strdup_printf("%.*f", (gint)places, value);
	return ticker_decimal_format(&d, places, TRUE);
}

/**
 * ticker_value_format:
 * @value: (nullable): a value
 * @format: how to show it
 *
 * A value as a table cell or tile shows it: money "$1,234.56", a
 * percentage "1.25%", a compact number "3.2B". A value that is not a
 * number is shown as ticker_format_value() shows it.
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_value_format(
	LqlValue          *value,
	TickerValueFormat  format
){
	gdouble number;

	if (value == NULL || lql_value_is_null(value))
		return g_strdup("");
	if (format == TICKER_VALUE_FORMAT_DATE ||
	    (lql_value_get_value_type(value) != LQL_VALUE_TYPE_INT &&
	     lql_value_get_value_type(value) != LQL_VALUE_TYPE_DOUBLE) ||
	    format == TICKER_VALUE_FORMAT_AUTO)
		return ticker_format_value(value);

	if (!lql_value_get_number(value, &number) || !isfinite(number))
		return ticker_format_value(value);
	switch (format) {
	case TICKER_VALUE_FORMAT_MONEY: {
		g_autofree gchar *text = grouped(fabs(number), 2);

		return g_strdup_printf("%s$%s", number < 0 ? "-" : "", text);
	}
	case TICKER_VALUE_FORMAT_PERCENT:
		return g_strdup_printf("%.2f%%", number);
	case TICKER_VALUE_FORMAT_RATIO:
		return g_strdup_printf("%.2f%%", number * 100.0);
	case TICKER_VALUE_FORMAT_NUMBER:
		return grouped(number, fabs(number - round(number)) < 1e-9 ? 0 : 2);
	case TICKER_VALUE_FORMAT_COMPACT: {
		static const struct { gdouble scale; const gchar *suffix; } units[] = {
			{ 1e12, "T" }, { 1e9, "B" }, { 1e6, "M" }, { 1e3, "K" }
		};
		guint i;

		for (i = 0; i < G_N_ELEMENTS(units); i++)
			if (fabs(number) >= units[i].scale)
				return g_strdup_printf("%.2f%s", number / units[i].scale, units[i].suffix);
		return grouped(number, 2);
	}
	case TICKER_VALUE_FORMAT_AUTO:
	case TICKER_VALUE_FORMAT_DATE:
		break;
	}
	return ticker_format_value(value);
}

/* ---------------------------------------------------------------------------
 * Reference counting
 * ------------------------------------------------------------------------- */

/**
 * ticker_widget_ref:
 * @self: a widget
 *
 * Returns: (transfer full): @self
 */
TickerWidget *
ticker_widget_ref(
	TickerWidget *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_widget_unref:
 * @self: (transfer full) (nullable): a widget
 *
 * Drops a reference.
 */
void
ticker_widget_unref(
	TickerWidget *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->id);
	g_free(self->title);
	g_free(self->description);
	g_free(self->query);
	g_free(self->origin);
	g_clear_pointer(&self->params, lql_record_unref);
	g_clear_pointer(&self->param_docs, lql_record_unref);
	g_clear_pointer(&self->param_choices, lql_record_unref);
	g_clear_pointer(&self->formats, lql_record_unref);
	g_free(self);
}

static void
dashboard_item_free(
	gpointer data
){
	TickerDashboardItem *item;

	item = data;
	g_free(item->widget);
	g_clear_pointer(&item->params, lql_record_unref);
	g_free(item);
}

/**
 * ticker_dashboard_ref:
 * @self: a dashboard
 *
 * Returns: (transfer full): @self
 */
TickerDashboard *
ticker_dashboard_ref(
	TickerDashboard *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_dashboard_unref:
 * @self: (transfer full) (nullable): a dashboard
 *
 * Drops a reference.
 */
void
ticker_dashboard_unref(
	TickerDashboard *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->id);
	g_free(self->title);
	g_free(self->description);
	g_free(self->icon);
	g_free(self->origin);
	g_clear_pointer(&self->params, lql_record_unref);
	g_clear_pointer(&self->param_docs, lql_record_unref);
	g_clear_pointer(&self->param_choices, lql_record_unref);
	g_ptr_array_unref(self->items);
	g_free(self);
}

/**
 * ticker_dashboard_get_n_items:
 * @self: a dashboard
 *
 * Returns: the number of widgets on it
 */
guint
ticker_dashboard_get_n_items(
	TickerDashboard *self
){
	g_return_val_if_fail(self != NULL, 0);

	return self->items->len;
}

/**
 * ticker_dashboard_get_item:
 * @self: a dashboard
 * @index: an index below ticker_dashboard_get_n_items()
 *
 * Returns: (transfer none): the item
 */
TickerDashboardItem *
ticker_dashboard_get_item(
	TickerDashboard *self,
	guint            index
){
	g_return_val_if_fail(self != NULL, NULL);
	g_return_val_if_fail(index < self->items->len, NULL);

	return g_ptr_array_index(self->items, index);
}

/**
 * ticker_dashboard_panel_new:
 * @widget_id: the widget's id
 * @widget: (nullable): the widget
 * @item: (nullable): where the dashboard places it; its size wins over
 *   the widget's own
 * @table: (nullable): the widget's rows
 * @error: (nullable): why there are no rows
 *
 * The size is the item's, else the widget's, else 1x1, clamped to the
 * four-column grid (1 to 4 each way), as the GTK dashboard places cards.
 *
 * Returns: (transfer full): a new panel
 */
TickerDashboardPanel *
ticker_dashboard_panel_new(
	const gchar         *widget_id,
	TickerWidget        *widget,
	TickerDashboardItem *item,
	LqlTable            *table,
	const gchar         *error
){
	TickerDashboardPanel *self;
	guint width;
	guint height;

	g_return_val_if_fail(widget_id != NULL, NULL);

	width = item != NULL && item->width != 0 ? item->width : (widget != NULL ? widget->width : 1);
	height = item != NULL && item->height != 0 ? item->height : (widget != NULL ? widget->height : 1);
	self = g_new0(TickerDashboardPanel, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->widget_id = g_strdup(widget_id);
	self->widget = widget != NULL ? ticker_widget_ref(widget) : NULL;
	self->width = CLAMP(width, 1, 4);
	self->height = CLAMP(height, 1, 4);
	self->table = table != NULL ? lql_table_ref(table) : NULL;
	self->error = g_strdup(error);
	return self;
}

/**
 * ticker_dashboard_panel_ref:
 * @self: a panel
 *
 * Returns: (transfer full): @self
 */
TickerDashboardPanel *
ticker_dashboard_panel_ref(
	TickerDashboardPanel *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_dashboard_panel_unref:
 * @self: (transfer full) (nullable): a panel
 *
 * Drops a reference.
 */
void
ticker_dashboard_panel_unref(
	TickerDashboardPanel *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->widget_id);
	g_clear_pointer(&self->widget, ticker_widget_unref);
	g_clear_pointer(&self->table, lql_table_unref);
	g_free(self->error);
	g_free(self);
}

/* ---------------------------------------------------------------------------
 * Loading
 * ------------------------------------------------------------------------- */

/* a YAML value as an LQL value: scalars typed like CLI parameters */
static LqlValue *
yaml_to_lql(
	YamlNode *node
){
	guint i;

	if (node == NULL)
		return lql_value_new_null();
	switch (yaml_node_get_node_type(node)) {
	case YAML_NODE_SCALAR: {
		const gchar *text = yaml_node_get_scalar(node);

		/* quoted text stays text: "2024" is a string, 2024 a number */
		if (yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_SINGLE_QUOTED ||
		    yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_DOUBLE_QUOTED ||
		    strchr(text, ',') != NULL)
			return lql_value_new_string(text);
		return ticker_lql_value_from_text(text);
	}
	case YAML_NODE_SEQUENCE: {
		g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
		YamlSequence *sequence = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(sequence); i++)
			g_ptr_array_add(items, yaml_to_lql(yaml_sequence_get_element(sequence, i)));
		return lql_value_new_array(items);
	}
	case YAML_NODE_MAPPING: {
		g_autoptr(LqlRecord) record = lql_record_new();
		YamlMapping *mapping = yaml_node_get_mapping(node);

		for (i = 0; i < yaml_mapping_get_size(mapping); i++)
			lql_record_take(record, yaml_mapping_get_key(mapping, i),
				yaml_to_lql(yaml_mapping_get_value(mapping, i)));
		return lql_value_new_record(record);
	}
	case YAML_NODE_NULL:
		break;
	}
	return lql_value_new_null();
}

/* a parameter's "choices:": a list of values, or of {value, label}
 * mappings; an array of records with "value" and "label" (a bare value is
 * its own label), or NULL with @error set */
static LqlValue *
read_choices(
	YamlNode     *node,
	const gchar  *name,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(GPtrArray) items = NULL;
	YamlSequence *list;
	guint i;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE ||
	    yaml_sequence_get_length(yaml_node_get_sequence(node)) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: the choices of parameter '%s' must be a non-empty list", origin, name);
		return NULL;
	}
	list = yaml_node_get_sequence(node);
	items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	for (i = 0; i < yaml_sequence_get_length(list); i++) {
		YamlNode *item = yaml_sequence_get_element(list, i);
		g_autoptr(LqlRecord) choice = lql_record_new();
		LqlValue *value;
		const gchar *label;

		if (yaml_node_get_node_type(item) == YAML_NODE_MAPPING) {
			YamlMapping *spec = yaml_node_get_mapping(item);

			if (!yaml_mapping_has_member(spec, "value")) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
					"%s: a choice of parameter '%s' has no 'value'", origin, name);
				return NULL;
			}
			value = yaml_to_lql(ticker_yaml_member(spec, "value"));
			label = ticker_yaml_string(spec, "label");
		} else {
			value = yaml_to_lql(item);
			label = NULL;
		}
		if (label != NULL) {
			lql_record_take(choice, "label", lql_value_new_string(label));
		} else {
			g_autofree gchar *text = lql_value_to_string(value);

			lql_record_take(choice, "label", lql_value_new_string(text));
		}
		lql_record_take(choice, "value", value);
		g_ptr_array_add(items, lql_value_new_record(choice));
	}
	return lql_value_new_array(items);
}

/*
 * read_params:
 * "params:" as defaults and descriptions. A parameter is either a value
 * (its default) or a mapping with default: and description:.
 */
static gboolean
read_params(
	YamlMapping  *root,
	LqlRecord   **params,
	LqlRecord   **docs,
	LqlRecord   **choices,
	const gchar  *origin,
	GError      **error
){
	YamlMapping *map;
	guint i;

	*params = lql_record_new();
	*docs = lql_record_new();
	*choices = lql_record_new();
	if (ticker_yaml_member(root, "params") == NULL)
		return TRUE;
	map = ticker_yaml_mapping(root, "params");
	if (map == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: 'params' must be a mapping", origin);
		return FALSE;
	}
	for (i = 0; i < yaml_mapping_get_size(map); i++) {
		const gchar *name = yaml_mapping_get_key(map, i);
		YamlNode *value = yaml_mapping_get_value(map, i);

		if (value != NULL && yaml_node_get_node_type(value) == YAML_NODE_MAPPING &&
		    (yaml_mapping_has_member(yaml_node_get_mapping(value), "default") ||
		     yaml_mapping_has_member(yaml_node_get_mapping(value), "description"))) {
			YamlMapping *spec = yaml_node_get_mapping(value);
			const gchar *about = ticker_yaml_string(spec, "description");

			lql_record_take(*params, name, yaml_to_lql(ticker_yaml_member(spec, "default")));
			if (about != NULL)
				lql_record_take(*docs, name, lql_value_new_string(about));
			if (yaml_mapping_has_member(spec, "choices")) {
				LqlValue *list = read_choices(ticker_yaml_member(spec, "choices"), name, origin, error);

				if (list == NULL)
					return FALSE;
				lql_record_take(*choices, name, list);
			}
		} else {
			lql_record_take(*params, name, yaml_to_lql(value));
		}
	}
	return TRUE;
}

/* "size: [W, H]" into @width and @height, each 1 to 4 */
static gboolean
read_size(
	YamlMapping  *root,
	guint        *width,
	guint        *height,
	const gchar  *origin,
	GError      **error
){
	g_auto(GStrv) size = NULL;
	guint64 w;
	guint64 h;

	if (ticker_yaml_member(root, "size") == NULL)
		return TRUE;
	size = ticker_yaml_strv(root, "size");
	if (size == NULL || g_strv_length(size) != 2 ||
	    !g_ascii_string_to_unsigned(size[0], 10, 1, 4, &w, NULL) ||
	    !g_ascii_string_to_unsigned(size[1], 10, 1, 4, &h, NULL)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: 'size' must be [columns, rows], each 1 to 4", origin);
		return FALSE;
	}
	*width = (guint)w;
	*height = (guint)h;
	return TRUE;
}

/* the widget in a document, or NULL with an error naming the key */
static gpointer
load_widget(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	g_autoptr(TickerWidget) widget = NULL;
	YamlMapping *formats;
	const gchar *id;
	const gchar *query;
	gint kind;
	guint i;

	id = ticker_yaml_string(root, "id");
	query = ticker_yaml_string(root, "query");
	if (id == NULL || !ticker_command_name_is_valid(id)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: a widget needs an 'id' of dotted lower-case words, e.g. income.monthly", origin);
		return NULL;
	}
	if (query == NULL || *query == '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: widget %s has no 'query'", origin, id);
		return NULL;
	}
	widget = g_new0(TickerWidget, 1);
	g_atomic_ref_count_init(&widget->ref_count);
	widget->id = g_strdup(id);
	widget->query = g_strdup(query);
	widget->title = g_strdup(ticker_yaml_string(root, "title") != NULL ?
		ticker_yaml_string(root, "title") : id);
	widget->description = g_strdup(ticker_yaml_string(root, "description"));
	widget->builtin = builtin;
	widget->origin = g_strdup(origin);
	widget->width = 1;
	widget->height = 1;

	kind = TICKER_WIDGET_KIND_TABLE;
	if (!ticker_yaml_enum(root, "kind", TICKER_TYPE_WIDGET_KIND, &kind, origin, error) &&
	    error != NULL && *error != NULL)
		return NULL;
	widget->kind = kind;
	if (!read_size(root, &widget->width, &widget->height, origin, error))
		return NULL;
	if (!read_params(root, &widget->params, &widget->param_docs, &widget->param_choices, origin, error))
		return NULL;

	formats = ticker_yaml_mapping(root, "formats");
	if (formats != NULL) {
		widget->formats = lql_record_new();
		for (i = 0; i < yaml_mapping_get_size(formats); i++) {
			const gchar *field = yaml_mapping_get_key(formats, i);
			gint format;

			if (!ticker_yaml_enum(formats, field, TICKER_TYPE_VALUE_FORMAT, &format, origin, error))
				return NULL;
			lql_record_take(widget->formats, field, lql_value_new_string(
				ticker_enum_to_nick(TICKER_TYPE_VALUE_FORMAT, format)));
		}
	}
	return g_steal_pointer(&widget);
}

/* the dashboard in a document, or NULL with an error naming the key */
static gpointer
load_dashboard(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	g_autoptr(TickerDashboard) dashboard = NULL;
	YamlSequence *items;
	const gchar *id;
	guint i;

	id = ticker_yaml_string(root, "id");
	if (id == NULL || *id == '\0' || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-.") != strlen(id)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: a dashboard needs an 'id' of lower-case letters, digits, '-', '_' and '.'", origin);
		return NULL;
	}
	dashboard = g_new0(TickerDashboard, 1);
	g_atomic_ref_count_init(&dashboard->ref_count);
	dashboard->id = g_strdup(id);
	dashboard->title = g_strdup(ticker_yaml_string(root, "title") != NULL ?
		ticker_yaml_string(root, "title") : id);
	dashboard->description = g_strdup(ticker_yaml_string(root, "description"));
	dashboard->icon = g_strdup(ticker_yaml_string(root, "icon"));
	dashboard->builtin = builtin;
	dashboard->origin = g_strdup(origin);
	dashboard->items = g_ptr_array_new_with_free_func(dashboard_item_free);
	if (!read_params(root, &dashboard->params, &dashboard->param_docs, &dashboard->param_choices, origin, error))
		return NULL;

	items = ticker_yaml_sequence(root, "items");
	if (items == NULL || yaml_sequence_get_length(items) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: dashboard %s has no 'items'",
			origin, id);
		return NULL;
	}
	for (i = 0; i < yaml_sequence_get_length(items); i++) {
		YamlNode *node = yaml_sequence_get_element(items, i);
		TickerDashboardItem *item;

		item = g_new0(TickerDashboardItem, 1);
		g_ptr_array_add(dashboard->items, item);
		if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR) {
			item->widget = g_strdup(yaml_node_get_scalar(node));
			continue;
		}
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING ||
		    ticker_yaml_string(yaml_node_get_mapping(node), "widget") == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: item %u needs 'widget: ID'", origin, i + 1);
			return NULL;
		}
		item->widget = g_strdup(ticker_yaml_string(yaml_node_get_mapping(node), "widget"));
		if (!read_size(yaml_node_get_mapping(node), &item->width, &item->height, origin, error))
			return NULL;
		if (ticker_yaml_member(yaml_node_get_mapping(node), "params") != NULL) {
			LqlValue *value = yaml_to_lql(ticker_yaml_member(yaml_node_get_mapping(node), "params"));

			if (lql_value_get_value_type(value) != LQL_VALUE_TYPE_RECORD) {
				lql_value_unref(value);
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
					"%s: item %u's 'params' must be a mapping", origin, i + 1);
				return NULL;
			}
			item->params = lql_record_ref(lql_value_get_record(value));
			lql_value_unref(value);
		}
	}
	return g_steal_pointer(&dashboard);
}

static const gchar *
widget_name(
	gpointer item
){
	return ((TickerWidget *)item)->id;
}

static const gchar *
dashboard_name(
	gpointer item
){
	return ((TickerDashboard *)item)->id;
}

/**
 * ticker_widgets_load: (skip)
 * @user_dir: (nullable): the person's widgets directory
 * @problems: (nullable): receives a message per broken file
 *
 * Returns: (transfer full) (element-type TickerWidget): every widget
 */
GPtrArray *
ticker_widgets_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("widgets", user_dir, load_widget, widget_name,
		(GDestroyNotify)ticker_widget_unref, problems);
}

/**
 * ticker_dashboards_load: (skip)
 * @user_dir: (nullable): the person's dashboards directory
 * @problems: (nullable): receives a message per broken file
 *
 * Returns: (transfer full) (element-type TickerDashboard): every dashboard
 */
GPtrArray *
ticker_dashboards_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("dashboards", user_dir, load_dashboard, dashboard_name,
		(GDestroyNotify)ticker_dashboard_unref, problems);
}

/* ---------------------------------------------------------------------------
 * Formats, export, binding, running
 * ------------------------------------------------------------------------- */

/**
 * ticker_widget_get_format:
 * @self: a widget
 * @field: a field of its result
 *
 * Returns: how @field is shown
 */
TickerValueFormat
ticker_widget_get_format(
	TickerWidget *self,
	const gchar  *field
){
	LqlValue *value;
	gint format;

	g_return_val_if_fail(self != NULL, TICKER_VALUE_FORMAT_AUTO);

	value = self->formats != NULL ? lql_record_get(self->formats, field) : NULL;
	if (value == NULL || !ticker_enum_from_nick(TICKER_TYPE_VALUE_FORMAT, lql_value_get_string(value),
			&format))
		return TICKER_VALUE_FORMAT_AUTO;
	return format;
}

/* a value as YAML: JSON is valid YAML flow, and keeps types */
static void
append_yaml_value(
	GString  *out,
	LqlValue *value
){
	g_autofree gchar *json = NULL;

	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_TIMESTAMP) {
		g_autofree gchar *date = ticker_format_value(value);

		g_string_append(out, date);
		return;
	}
	/* a double in its shortest form that reads back exactly: 95.45, not
	 * 95.450000000000003 */
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_DOUBLE && isfinite(lql_value_get_double(value))) {
		gdouble number = lql_value_get_double(value);
		gchar text[G_ASCII_DTOSTR_BUF_SIZE];
		gchar format[8];
		gint digits;

		/* the fewest significant digits that give the same double back */
		for (digits = 1; digits <= 17; digits++) {
			g_snprintf(format, sizeof format, "%%.%dg", digits);
			g_ascii_formatd(text, sizeof text, format, number);
			if (g_ascii_strtod(text, NULL) == number)
				break;
		}
		g_string_append(out, text);
		/* stays a double when read back: 80.0, not 80 */
		if (strpbrk(text, ".eEn") == NULL)
			g_string_append(out, ".0");
		return;
	}
	json = lql_value_to_json(value);
	g_string_append(out, json);
}

static void append_yaml_string(GString *out, const gchar *text);

/* "params:" with each parameter's default, description and choices */
static void
append_yaml_params(
	GString   *out,
	LqlRecord *params,
	LqlRecord *docs,
	LqlRecord *choices
){
	guint i;

	if (lql_record_get_n_fields(params) == 0)
		return;
	g_string_append(out, "params:\n");
	for (i = 0; i < lql_record_get_n_fields(params); i++) {
		const gchar *name = lql_record_get_field_name(params, i);
		LqlValue *doc = docs != NULL ? lql_record_get(docs, name) : NULL;
		LqlValue *list = choices != NULL ? lql_record_get(choices, name) : NULL;

		g_string_append_printf(out, "  %s:\n    default: ", name);
		append_yaml_value(out, lql_record_get_field_value(params, i));
		g_string_append_c(out, '\n');
		if (doc != NULL) {
			g_string_append(out, "    description: ");
			append_yaml_string(out, lql_value_get_string(doc));
			g_string_append_c(out, '\n');
		}
		if (list != NULL && lql_value_get_value_type(list) == LQL_VALUE_TYPE_ARRAY) {
			GPtrArray *items = lql_value_get_array(list);
			guint j;

			g_string_append(out, "    choices:\n");
			for (j = 0; j < items->len; j++) {
				LqlRecord *choice = lql_value_get_record(g_ptr_array_index(items, j));

				g_string_append(out, "      - { value: ");
				append_yaml_value(out, lql_record_get(choice, "value"));
				g_string_append(out, ", label: ");
				append_yaml_string(out, lql_value_get_string(lql_record_get(choice, "label")));
				g_string_append(out, " }\n");
			}
		}
	}
}

/* @text as a YAML double-quoted scalar (JSON's escaping is YAML's) */
static void
append_yaml_string(
	GString     *out,
	const gchar *text
){
	g_autoptr(LqlValue) value = lql_value_new_string(text);
	g_autofree gchar *json = lql_value_to_json(value);

	g_string_append(out, json);
}

/**
 * ticker_widget_to_yaml:
 * @self: a widget
 *
 * The widget as a YAML file, ready to be saved as the person's own copy
 * and edited (the GTK client's "Duplicate as custom").
 *
 * Returns: (transfer full): the YAML text
 */
gchar *
ticker_widget_to_yaml(
	TickerWidget *self
){
	g_auto(GStrv) lines = NULL;
	GString *out;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new("# SPDX-License-Identifier: AGPL-3.0-or-later\n");
	g_string_append_printf(out, "id: %s\ntitle: ", self->id);
	append_yaml_string(out, self->title);
	if (self->description != NULL) {
		g_string_append(out, "\ndescription: ");
		append_yaml_string(out, self->description);
	}
	g_string_append_printf(out, "\nkind: %s\n", ticker_enum_to_nick(TICKER_TYPE_WIDGET_KIND, self->kind));
	g_string_append_printf(out, "size: [%u, %u]\n", self->width, self->height);
	append_yaml_params(out, self->params, self->param_docs, self->param_choices);
	if (self->formats != NULL && lql_record_get_n_fields(self->formats) > 0) {
		g_string_append(out, "formats:\n");
		for (i = 0; i < lql_record_get_n_fields(self->formats); i++)
			g_string_append_printf(out, "  %s: %s\n", lql_record_get_field_name(self->formats, i),
				lql_value_get_string(lql_record_get_field_value(self->formats, i)));
	}
	g_string_append(out, "query: |\n");
	lines = g_strsplit(self->query, "\n", -1);
	for (i = 0; lines[i] != NULL; i++) {
		if (lines[i + 1] == NULL && lines[i][0] == '\0')
			break;
		g_string_append_printf(out, "  %s\n", lines[i]);
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_widget_bind_params:
 * @widget: a widget
 * @dashboard: (nullable): the dashboard it is shown on
 * @item: (nullable): its place on @dashboard
 * @overrides: (nullable): values that win over everything else
 *
 * The values of @widget's parameters: its defaults, overridden by the
 * dashboard's parameters of the same name, then the item's (a string
 * "$name" in an item stands for the dashboard's parameter name), then
 * @overrides. Only the widget's declared parameters are bound.
 *
 * Returns: (transfer full): the parameters
 */
LqlRecord *
ticker_widget_bind_params(
	TickerWidget        *widget,
	TickerDashboard     *dashboard,
	TickerDashboardItem *item,
	LqlRecord           *overrides
){
	LqlRecord *bound;
	guint i;

	g_return_val_if_fail(widget != NULL, NULL);

	bound = lql_record_new();
	for (i = 0; i < lql_record_get_n_fields(widget->params); i++) {
		const gchar *name = lql_record_get_field_name(widget->params, i);
		LqlValue *value = lql_record_get_field_value(widget->params, i);
		LqlValue *found;

		if (dashboard != NULL && (found = lql_record_get(dashboard->params, name)) != NULL)
			value = found;
		if (item != NULL && item->params != NULL && (found = lql_record_get(item->params, name)) != NULL) {
			value = found;
			if (lql_value_get_value_type(found) == LQL_VALUE_TYPE_STRING &&
			    lql_value_get_string(found)[0] == '$' && dashboard != NULL &&
			    lql_record_get(dashboard->params, lql_value_get_string(found) + 1) != NULL)
				value = lql_record_get(dashboard->params, lql_value_get_string(found) + 1);
		}
		if (overrides != NULL && (found = lql_record_get(overrides, name)) != NULL)
			value = found;
		lql_record_set(bound, name, value);
	}
	return bound;
}

/**
 * ticker_widget_run_async:
 * @context: a context
 * @widget: a widget
 * @params: (nullable): its bound parameters (ticker_widget_bind_params());
 *   %NULL uses its defaults
 * @cancellable: (nullable): a cancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Runs a widget's query.
 */
void
ticker_widget_run_async(
	TickerContext       *context,
	TickerWidget        *widget,
	LqlRecord           *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_CONTEXT(context));
	g_return_if_fail(widget != NULL);

	ticker_lql_run_async(context, widget->query, params != NULL ? params : widget->params,
		cancellable, callback, user_data);
}

/**
 * ticker_widget_run_finish:
 * @context: a context
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the widget's result
 */
LqlTable *
ticker_widget_run_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
){
	return ticker_lql_run_finish(context, result, error);
}

/* ---------------------------------------------------------------------------
 * Your own widgets and dashboards
 * ------------------------------------------------------------------------- */

/* the root mapping of a YAML document */
static YamlNode *
parse_document(
	const gchar   *yaml,
	const gchar   *origin,
	const gchar   *what,
	YamlMapping  **map,
	GError       **error
){
	YamlNode *root = ticker_yaml_load_data(yaml, -1, origin, error);

	if (root == NULL)
		return NULL;
	*map = ticker_yaml_as_mapping(root, origin, what, error);
	if (*map == NULL) {
		yaml_node_unref(root);
		return NULL;
	}
	return root;
}

/**
 * ticker_widget_new:
 * @id: its id (dotted lower-case words)
 * @kind: how it shows its result
 * @query: its LQL
 *
 * A widget of the person's, titled by its id, one cell in size, with no
 * parameters or formats yet (set @params and @formats before sharing it).
 *
 * Returns: (transfer full): the widget
 */
TickerWidget *
ticker_widget_new(
	const gchar      *id,
	TickerWidgetKind  kind,
	const gchar      *query
){
	TickerWidget *widget;

	g_return_val_if_fail(id != NULL && query != NULL, NULL);

	widget = g_new0(TickerWidget, 1);
	g_atomic_ref_count_init(&widget->ref_count);
	widget->id = g_strdup(id);
	widget->title = g_strdup(id);
	widget->kind = kind;
	widget->query = g_strdup(query);
	widget->width = 1;
	widget->height = 1;
	widget->params = lql_record_new();
	widget->param_docs = lql_record_new();
	widget->param_choices = lql_record_new();
	widget->formats = lql_record_new();
	widget->origin = g_strdup("(unsaved)");
	return widget;
}

/**
 * ticker_widget_new_from_yaml:
 * @yaml: a widget in YAML (see docs/user/dashboards.org)
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Returns: (transfer full) (nullable): the widget (not built in)
 */
TickerWidget *
ticker_widget_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlNode) root = NULL;
	YamlMapping *map = NULL;

	g_return_val_if_fail(yaml != NULL && origin != NULL, NULL);

	root = parse_document(yaml, origin, "a widget", &map, error);
	return root != NULL ? load_widget(map, origin, FALSE, error) : NULL;
}

/**
 * ticker_dashboard_new_from_yaml:
 * @yaml: a dashboard in YAML (see docs/user/dashboards.org)
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Returns: (transfer full) (nullable): the dashboard (not built in)
 */
TickerDashboard *
ticker_dashboard_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlNode) root = NULL;
	YamlMapping *map = NULL;

	g_return_val_if_fail(yaml != NULL && origin != NULL, NULL);

	root = parse_document(yaml, origin, "a dashboard", &map, error);
	return root != NULL ? load_dashboard(map, origin, FALSE, error) : NULL;
}

/**
 * ticker_dashboard_to_yaml:
 * @self: a dashboard
 *
 * The dashboard as a YAML file, as ticker_widget_to_yaml() writes a widget.
 *
 * Returns: (transfer full): the YAML text
 */
gchar *
ticker_dashboard_to_yaml(
	TickerDashboard *self
){
	GString *out;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new("# SPDX-License-Identifier: AGPL-3.0-or-later\n");
	g_string_append_printf(out, "id: %s\ntitle: ", self->id);
	append_yaml_string(out, self->title);
	g_string_append_c(out, '\n');
	if (self->description != NULL) {
		g_string_append(out, "description: ");
		append_yaml_string(out, self->description);
		g_string_append_c(out, '\n');
	}
	if (self->icon != NULL)
		g_string_append_printf(out, "icon: %s\n", self->icon);
	append_yaml_params(out, self->params, self->param_docs, self->param_choices);
	g_string_append(out, "items:\n");
	for (i = 0; i < self->items->len; i++) {
		TickerDashboardItem *item = g_ptr_array_index(self->items, i);
		guint j;

		if (item->params == NULL && item->width == 0 && item->height == 0) {
			g_string_append_printf(out, "  - %s\n", item->widget);
			continue;
		}
		g_string_append_printf(out, "  - widget: %s\n", item->widget);
		if (item->width > 0 && item->height > 0)
			g_string_append_printf(out, "    size: [%u, %u]\n", item->width, item->height);
		if (item->params != NULL && lql_record_get_n_fields(item->params) > 0) {
			g_string_append(out, "    params:\n");
			for (j = 0; j < lql_record_get_n_fields(item->params); j++) {
				g_string_append_printf(out, "      %s: ", lql_record_get_field_name(item->params, j));
				append_yaml_value(out, lql_record_get_field_value(item->params, j));
				g_string_append_c(out, '\n');
			}
		}
	}
	return g_string_free(out, FALSE);
}

/* the directory of the person's own @kind ("widgets"), made when missing */
static gchar *
own_dir(
	TickerContext  *context,
	const gchar    *kind,
	GError        **error
){
	g_autofree gchar *config_dir = g_path_get_dirname(ticker_config_get_path(ticker_context_get_config(context)));
	gchar *dir = g_build_filename(config_dir, kind, NULL);

	if (g_mkdir_with_parents(dir, 0700) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		g_free(dir);
		return NULL;
	}
	return dir;
}

/* writes @yaml as <kind>/<id>.yaml and reloads the catalogues */
static gchar *
write_own(
	TickerContext  *context,
	const gchar    *kind,
	const gchar    *id,
	const gchar    *yaml,
	GError        **error
){
	g_autofree gchar *dir = own_dir(context, kind, error);
	g_autofree gchar *file = NULL;
	gchar *path;

	if (dir == NULL)
		return NULL;
	file = g_strdup_printf("%s.yaml", id);
	path = g_build_filename(dir, file, NULL);
	if (!g_file_set_contents(path, yaml, -1, error)) {
		g_free(path);
		return NULL;
	}
	ticker_context_reload_catalogs(context);
	return path;
}

/* sets the person's file @origin aside as <origin>.deleted (reversible)
 * and reloads the catalogues */
static gboolean
set_aside(
	TickerContext  *context,
	const gchar    *origin,
	GError        **error
){
	g_autofree gchar *aside = g_strconcat(origin, ".deleted", NULL);

	if (g_rename(origin, aside) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "cannot set %s aside: %s", origin, g_strerror(errno));
		return FALSE;
	}
	ticker_context_reload_catalogs(context);
	return TRUE;
}

/**
 * ticker_context_save_widget:
 * @context: a context
 * @yaml: the widget in YAML
 * @replace: whether a widget with its id may be replaced (a built-in one is
 *   then hidden by the person's)
 * @error: return location for an error
 *
 * Checks a widget -- its fields and its query's syntax -- and saves it as
 * the person's own, ~/.config/libreticker/widgets/ID.yaml.
 *
 * Returns: (transfer full) (nullable): the file written
 */
gchar *
ticker_context_save_widget(
	TickerContext  *context,
	const gchar    *yaml,
	gboolean        replace,
	GError        **error
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerWidget) existing = NULL;
	g_autoptr(LqlPipeline) pipeline = NULL;
	GError *cause = NULL;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);
	g_return_val_if_fail(yaml != NULL, NULL);

	widget = ticker_widget_new_from_yaml(yaml, "the widget", error);
	if (widget == NULL)
		return NULL;
	pipeline = lql_parse(widget->query, &cause);
	if (pipeline == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_QUERY, "widget %s: %s", widget->id, cause->message);
		g_error_free(cause);
		return NULL;
	}
	if (widget->kind == TICKER_WIDGET_KIND_CHART && strstr(widget->query, "chart") == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"widget %s is a chart: its query must end in a chart stage (| chart line, x: ..., y: ...)", widget->id);
		return NULL;
	}
	existing = ticker_context_lookup_widget(context, widget->id);
	if (existing != NULL && !replace) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "a widget '%s' exists already%s", widget->id,
			existing->builtin ? " (built in: replacing it shows yours instead)" : "");
		return NULL;
	}
	return write_own(context, "widgets", widget->id, yaml, error);
}

/**
 * ticker_context_delete_widget:
 * @context: a context
 * @id: one of the person's widgets
 * @error: return location for an error
 *
 * Sets the person's widget file aside (renamed to .yaml.deleted, so it can
 * be brought back). A built-in widget cannot be deleted; deleting the
 * person's copy of one brings the built-in back.
 *
 * Returns: whether it was set aside
 */
gboolean
ticker_context_delete_widget(
	TickerContext  *context,
	const gchar    *id,
	GError        **error
){
	g_autoptr(TickerWidget) widget = NULL;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), FALSE);
	g_return_val_if_fail(id != NULL, FALSE);

	widget = ticker_context_lookup_widget(context, id);
	if (widget == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no widget '%s'", id);
		return FALSE;
	}
	if (widget->builtin) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' ships with libreticker and cannot be deleted", id);
		return FALSE;
	}
	return set_aside(context, widget->origin, error);
}

/**
 * ticker_context_save_dashboard:
 * @context: a context
 * @yaml: the dashboard in YAML
 * @replace: whether a dashboard with its id may be replaced
 * @error: return location for an error
 *
 * Checks a dashboard -- its fields, and that every widget it names exists
 * -- and saves it as ~/.config/libreticker/dashboards/ID.yaml.
 *
 * Returns: (transfer full) (nullable): the file written
 */
gchar *
ticker_context_save_dashboard(
	TickerContext  *context,
	const gchar    *yaml,
	gboolean        replace,
	GError        **error
){
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autoptr(TickerDashboard) existing = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);
	g_return_val_if_fail(yaml != NULL, NULL);

	dashboard = ticker_dashboard_new_from_yaml(yaml, "the dashboard", error);
	if (dashboard == NULL)
		return NULL;
	for (i = 0; i < dashboard->items->len; i++) {
		TickerDashboardItem *item = g_ptr_array_index(dashboard->items, i);
		g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(context, item->widget);

		if (widget == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "dashboard %s names no widget '%s'",
				dashboard->id, item->widget);
			return NULL;
		}
	}
	existing = ticker_context_lookup_dashboard(context, dashboard->id);
	if (existing != NULL && !replace) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "a dashboard '%s' exists already%s", dashboard->id,
			existing->builtin ? " (built in: replacing it shows yours instead)" : "");
		return NULL;
	}
	return write_own(context, "dashboards", dashboard->id, yaml, error);
}

/**
 * ticker_context_delete_dashboard:
 * @context: a context
 * @id: one of the person's dashboards
 * @error: return location for an error
 *
 * Sets the person's dashboard file aside (renamed to .yaml.deleted).
 *
 * Returns: whether it was set aside
 */
gboolean
ticker_context_delete_dashboard(
	TickerContext  *context,
	const gchar    *id,
	GError        **error
){
	g_autoptr(TickerDashboard) dashboard = NULL;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), FALSE);
	g_return_val_if_fail(id != NULL, FALSE);

	dashboard = ticker_context_lookup_dashboard(context, id);
	if (dashboard == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no dashboard '%s'", id);
		return FALSE;
	}
	if (dashboard->builtin) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' ships with libreticker and cannot be deleted", id);
		return FALSE;
	}
	return set_aside(context, dashboard->origin, error);
}
