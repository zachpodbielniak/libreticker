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

#include <math.h>
#include <string.h>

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
	const gchar  *origin,
	GError      **error
){
	YamlMapping *map;
	guint i;

	*params = lql_record_new();
	*docs = lql_record_new();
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
	if (!read_params(root, &widget->params, &widget->param_docs, origin, error))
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
	if (!read_params(root, &dashboard->params, &dashboard->param_docs, origin, error))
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
	json = lql_value_to_json(value);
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
	g_string_append_printf(out, "id: %s\n", self->id);
	g_string_append_printf(out, "title: \"%s\"\n", self->title);
	if (self->description != NULL)
		g_string_append_printf(out, "description: \"%s\"\n", self->description);
	g_string_append_printf(out, "kind: %s\n", ticker_enum_to_nick(TICKER_TYPE_WIDGET_KIND, self->kind));
	g_string_append_printf(out, "size: [%u, %u]\n", self->width, self->height);
	if (lql_record_get_n_fields(self->params) > 0) {
		g_string_append(out, "params:\n");
		for (i = 0; i < lql_record_get_n_fields(self->params); i++) {
			const gchar *name = lql_record_get_field_name(self->params, i);
			LqlValue *doc = lql_record_get(self->param_docs, name);

			g_string_append_printf(out, "  %s:\n    default: ", name);
			append_yaml_value(out, lql_record_get_field_value(self->params, i));
			g_string_append_c(out, '\n');
			if (doc != NULL)
				g_string_append_printf(out, "    description: \"%s\"\n", lql_value_get_string(doc));
		}
	}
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
