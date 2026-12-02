/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-card.c - one widget on a dashboard, and the views of a
 * result table.
 *
 * A card runs its widget through the widget.run command (with its
 * dashboard and place, so parameters bind exactly as on the command
 * line), and shows the result as the widget's kind says: a native chart,
 * a sortable table, headline tiles or text. Its menu shows and copies the
 * LQL, duplicates the widget as the person's own, refreshes, and exports
 * the rows as CSV. A card owns a cancellable: a refresh or the card's
 * destruction cancels a run still in flight, and a late result is never
 * shown.
 */

#include <math.h>
#include <string.h>

#include "ticker-gtk.h"

/* ---------------------------------------------------------------------------
 * A row of a result table, for GtkColumnView
 * ------------------------------------------------------------------------- */

#define TICKER_GTK_TYPE_ROW (ticker_gtk_row_get_type())
G_DECLARE_FINAL_TYPE(TickerGtkRow, ticker_gtk_row, TICKER_GTK, ROW, GObject)

struct _TickerGtkRow
{
	GObject    parent_instance;
	LqlRecord *record;
};

G_DEFINE_FINAL_TYPE(TickerGtkRow, ticker_gtk_row, G_TYPE_OBJECT)

static void
ticker_gtk_row_finalize(
	GObject *object
){
	g_clear_pointer(&TICKER_GTK_ROW(object)->record, lql_record_unref);

	G_OBJECT_CLASS(ticker_gtk_row_parent_class)->finalize(object);
}

static void
ticker_gtk_row_class_init(
	TickerGtkRowClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_gtk_row_finalize;
}

static void
ticker_gtk_row_init(
	TickerGtkRow *self
){
	(void)self;
}

/* what one column shows: its field, format, alignment */
typedef struct
{
	gchar             *field;
	TickerValueFormat  format;
	gboolean           numeric;
	gboolean           change;
	gboolean           first;      /* the expanding, ellipsized column */
} ColumnInfo;

static void
column_info_free(
	gpointer data
){
	ColumnInfo *info = data;

	g_free(info->field);
	g_free(info);
}

static void
cell_setup(
	GtkSignalListItemFactory *factory,
	GtkListItem              *item,
	gpointer                  user_data
){
	ColumnInfo *info = user_data;
	GtkWidget *label;

	(void)factory;
	label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(label), info->numeric ? 1.0f : 0.0f);
	/* only the expanding first column gives way; dates and numbers stay whole */
	if (info->first)
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(label, "ticker-num");
	gtk_list_item_set_child(item, label);
}

static void
cell_bind(
	GtkSignalListItemFactory *factory,
	GtkListItem              *item,
	gpointer                  user_data
){
	ColumnInfo *info = user_data;
	TickerGtkRow *row;
	LqlValue *value;
	GtkWidget *label;
	g_autofree gchar *text = NULL;
	gdouble number;

	(void)factory;
	row = gtk_list_item_get_item(item);
	label = gtk_list_item_get_child(item);
	value = lql_record_get(row->record, info->field);
	text = ticker_value_format(value, info->format);
	gtk_label_set_text(GTK_LABEL(label), text);
	gtk_widget_remove_css_class(label, "ticker-gain");
	gtk_widget_remove_css_class(label, "ticker-loss");
	if (info->change && value != NULL && lql_value_get_number(value, &number) && number != 0)
		gtk_widget_add_css_class(label, number > 0 ? "ticker-gain" : "ticker-loss");
}

/* orders rows by one field, LQL's comparison (NULLs first) */
static gint
compare_rows(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	const gchar *field = user_data;
	LqlValue *x = lql_record_get(((TickerGtkRow *)a)->record, field);
	LqlValue *y = lql_record_get(((TickerGtkRow *)b)->record, field);

	if (x == NULL || y == NULL)
		return x == y ? 0 : (x == NULL ? -1 : 1);
	return lql_value_compare(x, y);
}

/* a table as a sortable GtkColumnView */
static GtkWidget *
table_view_new(
	LqlTable     *table,
	TickerWidget *widget
){
	g_autoptr(GListStore) store = NULL;
	g_autoptr(GtkSortListModel) sorted = NULL;
	g_autoptr(GtkNoSelection) selection = NULL;
	GtkWidget *view;
	GtkWidget *scrolled;
	guint i;

	store = g_list_store_new(TICKER_GTK_TYPE_ROW);
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		TickerGtkRow *row = g_object_new(TICKER_GTK_TYPE_ROW, NULL);

		row->record = lql_record_ref(lql_table_get_row(table, i));
		g_list_store_append(store, row);
		g_object_unref(row);
	}
	view = gtk_column_view_new(NULL);
	sorted = gtk_sort_list_model_new(G_LIST_MODEL(g_object_ref(store)),
		g_object_ref(gtk_column_view_get_sorter(GTK_COLUMN_VIEW(view))));
	/* each constructor takes the reference it is given; the view takes its own */
	selection = gtk_no_selection_new(G_LIST_MODEL(g_object_ref(sorted)));
	gtk_column_view_set_model(GTK_COLUMN_VIEW(view), GTK_SELECTION_MODEL(selection));
	gtk_column_view_set_show_row_separators(GTK_COLUMN_VIEW(view), FALSE);
	gtk_widget_add_css_class(view, "ticker-table");
	gtk_widget_add_css_class(view, "data-table");

	for (i = 0; i < lql_table_get_n_columns(table); i++) {
		LqlColumn *column = lql_table_get_column(table, i);
		ColumnInfo *info = g_new0(ColumnInfo, 1);
		GtkListItemFactory *factory;
		GtkColumnViewColumn *view_column;
		g_autofree gchar *title = NULL;
		GtkSorter *sorter;

		info->field = g_strdup(lql_column_get_name(column));
		info->format = widget != NULL ? ticker_widget_get_format(widget, info->field) : TICKER_VALUE_FORMAT_AUTO;
		info->numeric = lql_column_get_column_type(column) == LQL_VALUE_TYPE_INT ||
			lql_column_get_column_type(column) == LQL_VALUE_TYPE_DOUBLE;
		info->change = info->numeric && ticker_gtk_field_is_change(info->field);
		info->first = i == 0 && lql_column_get_column_type(column) == LQL_VALUE_TYPE_STRING;
		factory = gtk_signal_list_item_factory_new();
		g_signal_connect(factory, "setup", G_CALLBACK(cell_setup), info);
		g_signal_connect(factory, "bind", G_CALLBACK(cell_bind), info);
		/* the factory owns the column's information */
		g_object_set_data_full(G_OBJECT(factory), "ticker-column", info, column_info_free);
		title = ticker_gtk_humanize(info->field);
		view_column = gtk_column_view_column_new(title, factory);
		gtk_column_view_column_set_expand(view_column, info->first);
		gtk_column_view_column_set_resizable(view_column, TRUE);
		sorter = GTK_SORTER(gtk_custom_sorter_new(compare_rows, g_strdup(info->field), g_free));
		gtk_column_view_column_set_sorter(view_column, sorter);
		g_object_unref(sorter);
		gtk_column_view_append_column(GTK_COLUMN_VIEW(view), view_column);
		g_object_unref(view_column);
	}
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), view);
	gtk_widget_set_vexpand(scrolled, TRUE);
	return scrolled;
}

/* the first row's fields as tiles: label, big value, change chip */
static GtkWidget *
tiles_view_new(
	LqlTable     *table,
	TickerWidget *widget
){
	LqlRecord *row;
	GtkWidget *box;
	guint i;

	/* a flow box wraps tiles onto a second line in a narrow card */
	box = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(box), GTK_SELECTION_NONE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(box), 6);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(box), 8);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(box), 8);
	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	if (lql_table_get_n_rows(table) == 0)
		return box;
	row = lql_table_get_row(table, 0);
	for (i = 0; i < lql_record_get_n_fields(row); i++) {
		const gchar *field = lql_record_get_field_name(row, i);
		LqlValue *value = lql_record_get_field_value(row, i);
		g_autofree gchar *change_field = g_strdup_printf("%s_change", field);
		g_autofree gchar *label_text = NULL;
		g_autofree gchar *value_text = NULL;
		LqlValue *change;
		GtkWidget *tile;
		GtkWidget *label;
		GtkWidget *shown;
		GtkWidget *line;
		gdouble number;

		/* a NAME_change field belongs to NAME's tile */
		if (g_str_has_suffix(field, "_change") && i > 0)
			continue;
		tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_widget_add_css_class(tile, "ticker-tile");
		gtk_widget_set_hexpand(tile, TRUE);
		label_text = ticker_gtk_humanize(field);
		label = gtk_label_new(label_text);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_widget_add_css_class(label, "ticker-tile-label");
		gtk_box_append(GTK_BOX(tile), label);

		line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		value_text = ticker_value_format(value, ticker_widget_get_format(widget, field));
		shown = gtk_label_new(value_text);
		gtk_label_set_xalign(GTK_LABEL(shown), 0);
		gtk_widget_add_css_class(shown, "ticker-tile-value");
		if (ticker_gtk_field_is_change(field) && lql_value_get_number(value, &number) && number != 0)
			gtk_widget_add_css_class(shown, number > 0 ? "ticker-gain" : "ticker-loss");
		gtk_box_append(GTK_BOX(line), shown);

		change = lql_record_get(row, change_field);
		if (change != NULL && lql_value_get_number(change, &number)) {
			g_autofree gchar *chip_text = NULL;
			g_autofree gchar *formatted = ticker_value_format(change, ticker_widget_get_format(widget, change_field));
			GtkWidget *chip;

			chip_text = g_strdup_printf("%s %s", number >= 0 ? "▲" : "▼", formatted[0] == '-' ? formatted + 1 : formatted);
			chip = gtk_label_new(chip_text);
			gtk_widget_set_valign(chip, GTK_ALIGN_CENTER);
			gtk_widget_add_css_class(chip, "ticker-chip");
			gtk_widget_add_css_class(chip, number >= 0 ? "ticker-gain" : "ticker-loss");
			gtk_box_append(GTK_BOX(line), chip);
		}
		gtk_box_append(GTK_BOX(tile), line);
		gtk_flow_box_append(GTK_FLOW_BOX(box), tile);
	}
	return box;
}

/**
 * ticker_gtk_result_view_new:
 * @table: a result
 * @kind: how to show it
 * @widget: (nullable): the widget it came from (formats)
 * @theme: (nullable): colours for charts
 *
 * Returns: (transfer floating): a view of @table
 */
GtkWidget *
ticker_gtk_result_view_new(
	LqlTable         *table,
	TickerWidgetKind  kind,
	TickerWidget     *widget,
	TickerTheme      *theme
){
	switch (kind) {
	case TICKER_WIDGET_KIND_CHART:
		if (lql_table_get_chart(table) != NULL) {
			TickerGtkChart *chart = ticker_gtk_chart_new();
			g_autoptr(GError) error = NULL;

			ticker_gtk_chart_set_theme(chart, theme);
			if (ticker_gtk_chart_set_table(chart, table, &error))
				return GTK_WIDGET(chart);
			g_object_ref_sink(chart);
			g_object_unref(chart);
		}
		return table_view_new(table, widget);
	case TICKER_WIDGET_KIND_STAT:
		return tiles_view_new(table, widget);
	case TICKER_WIDGET_KIND_TEXT: {
		GtkWidget *label;
		g_autofree gchar *text = NULL;

		if (lql_table_get_n_rows(table) > 0 && lql_record_get_n_fields(lql_table_get_row(table, 0)) > 0)
			text = ticker_format_value(lql_record_get_field_value(lql_table_get_row(table, 0), 0));
		label = gtk_label_new(text);
		gtk_label_set_wrap(GTK_LABEL(label), TRUE);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_label_set_selectable(GTK_LABEL(label), TRUE);
		return label;
	}
	case TICKER_WIDGET_KIND_TABLE:
		break;
	}
	return table_view_new(table, widget);
}

/* ---------------------------------------------------------------------------
 * The card
 * ------------------------------------------------------------------------- */

struct _TickerGtkCard
{
	GtkBox parent_instance;

	TickerContext   *context;
	TickerWidget    *widget;
	TickerDashboard *dashboard;
	gint             item;
	LqlRecord       *overrides;
	LqlRecord       *picked;     /* values chosen in the card's drop-downs */
	GHashTable      *choosers;   /* parameter name -> its GtkDropDown */
	TickerTheme     *theme;
	GCancellable    *cancellable;
	LqlTable        *table;      /* the last result */
	gboolean         loading;
	guint            queued;     /* the idle that runs the widget soon, or 0 */

	GtkWidget *title;
	GtkWidget *subtitle;
	GtkWidget *spinner;
	GtkWidget *body;            /* a bin holding the current view */
};

G_DEFINE_FINAL_TYPE(TickerGtkCard, ticker_gtk_card, GTK_TYPE_BOX)

/* a parameter value as command-line text: lists comma-separated */
static gchar *
param_text(
	LqlValue *value
){
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);
		GString *out = g_string_new(NULL);
		guint i;

		for (i = 0; i < items->len; i++) {
			g_autofree gchar *item = ticker_format_value(g_ptr_array_index(items, i));

			g_string_append_printf(out, "%s%s", i > 0 ? "," : "", item);
		}
		return g_string_free(out, FALSE);
	}
	return ticker_format_value(value);
}

static void
show_body(
	TickerGtkCard *self,
	GtkWidget     *view
){
	GtkWidget *old;

	while ((old = gtk_widget_get_first_child(self->body)) != NULL)
		gtk_box_remove(GTK_BOX(self->body), old);
	gtk_widget_set_vexpand(view, TRUE);
	gtk_box_append(GTK_BOX(self->body), view);
}

static void
show_status(
	TickerGtkCard *self,
	const gchar   *icon,
	const gchar   *text
){
	GtkWidget *box;
	GtkWidget *image;
	GtkWidget *label;

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
	image = gtk_image_new_from_icon_name(icon);
	gtk_image_set_pixel_size(GTK_IMAGE(image), 32);
	gtk_widget_add_css_class(image, "dim-label");
	label = gtk_label_new(text);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
	gtk_label_set_max_width_chars(GTK_LABEL(label), 48);
	gtk_widget_add_css_class(label, "dim-label");
	gtk_box_append(GTK_BOX(box), image);
	gtk_box_append(GTK_BOX(box), label);
	show_body(self, box);
}

static void
set_loading(
	TickerGtkCard *self,
	gboolean       loading
){
	self->loading = loading;
	gtk_widget_set_visible(self->spinner, loading);
}

/* runs the widget from the main loop, once */
static gboolean
run_queued(
	gpointer user_data
){
	TickerGtkCard *self = user_data;

	self->queued = 0;
	ticker_gtk_card_refresh(self);
	return G_SOURCE_REMOVE;
}

/* runs the widget soon rather than now: parameters set straight after
 * (a page opened with --param, several changed together) make one run, not
 * a run started and cancelled for each. The card shows as loading meanwhile. */
static void
queue_refresh(
	TickerGtkCard *self
){
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	set_loading(self, TRUE);
	if (self->queued == 0)
		self->queued = g_idle_add(run_queued, self);
}

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerGtkCard) self = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GDateTime) now = NULL;
	g_autofree gchar *when = NULL;
	LqlTable *table;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	/* cancelled: a newer run (or the card's end) took over */
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	set_loading(self, FALSE);
	if (answer == NULL) {
		show_status(self, "dialog-warning-symbolic", error->message);
		gtk_label_set_text(GTK_LABEL(self->subtitle), "failed");
		return;
	}
	table = ticker_command_result_get_table(answer);
	g_clear_pointer(&self->table, lql_table_unref);
	self->table = lql_table_ref(table);
	if (lql_table_get_n_rows(table) == 0) {
		show_status(self, "folder-open-symbolic", "Nothing to show yet");
	} else {
		show_body(self, ticker_gtk_result_view_new(table, self->widget->kind, self->widget, self->theme));
	}
	now = g_date_time_new_now_local();
	when = g_date_time_format(now, "updated %H:%M");
	gtk_label_set_text(GTK_LABEL(self->subtitle), when);
}

/**
 * ticker_gtk_card_refresh:
 * @self: a card
 *
 * Runs the widget again; a run still in flight is cancelled.
 */
void
ticker_gtk_card_refresh(
	TickerGtkCard *self
){
	g_autoptr(TickerCommandRequest) request = NULL;
	guint i;

	g_return_if_fail(TICKER_GTK_IS_CARD(self));

	g_clear_handle_id(&self->queued, g_source_remove);
	g_cancellable_cancel(self->cancellable);
	g_clear_object(&self->cancellable);
	self->cancellable = g_cancellable_new();

	request = ticker_command_request_new("widget.run");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "widget", self->widget->id);
	if (self->dashboard != NULL) {
		ticker_command_request_set_text(request, "dashboard", self->dashboard->id);
		ticker_command_request_set_int(request, "item", self->item);
	}
	/* the page's parameters, then what the card's drop-downs chose (the
	 * card's own choice wins over the page's) */
	for (i = 0; self->overrides != NULL && i < lql_record_get_n_fields(self->overrides); i++) {
		const gchar *name = lql_record_get_field_name(self->overrides, i);
		g_autofree gchar *value = NULL;
		g_autofree gchar *param = NULL;

		if (lql_record_get(self->picked, name) != NULL)
			continue;
		value = param_text(lql_record_get_field_value(self->overrides, i));
		param = g_strdup_printf("%s=%s", name, value);
		ticker_command_request_append_text(request, "param", param);
	}
	for (i = 0; i < lql_record_get_n_fields(self->picked); i++) {
		g_autofree gchar *value = param_text(lql_record_get_field_value(self->picked, i));
		g_autofree gchar *param = g_strdup_printf("%s=%s", lql_record_get_field_name(self->picked, i), value);

		ticker_command_request_append_text(request, "param", param);
	}
	set_loading(self, TRUE);
	gtk_label_set_text(GTK_LABEL(self->subtitle), "loading…");
	ticker_context_invoke_async(self->context, request, self->cancellable, run_done, g_object_ref(self));
}

/* ---------------------------------------------------------------------------
 * Parameters with choices: a drop-down in the header
 * ------------------------------------------------------------------------- */

/* @value as a number: a number, or text that is one ("95.45") */
static gboolean
value_number(
	LqlValue *value,
	gdouble  *out
){
	g_autofree gchar *text = NULL;
	gchar *end;

	if (lql_value_get_number(value, out))
		return TRUE;
	if (lql_value_get_value_type(value) != LQL_VALUE_TYPE_STRING)
		return FALSE;
	text = g_strstrip(g_strdup(lql_value_get_string(value)));
	*out = g_ascii_strtod(text, &end);
	return *text != '\0' && *end == '\0';
}

/* whether two parameter values say the same: as numbers when both are
 * (95.45 and "95.45"), else as text */
static gboolean
same_value(
	LqlValue *a,
	LqlValue *b
){
	g_autofree gchar *x = NULL;
	g_autofree gchar *y = NULL;
	gdouble p;
	gdouble q;

	if (a == NULL || b == NULL)
		return FALSE;
	if (value_number(a, &p) && value_number(b, &q))
		return p == q;
	x = lql_value_to_string(a);
	y = lql_value_to_string(b);
	return g_strcmp0(x, y) == 0;
}

/**
 * ticker_gtk_choice_index:
 * @choices: a parameter's choices (an array of records with "value")
 * @value: (nullable): a value
 *
 * Returns: the place of the choice whose value is @value (as numbers when
 *   both are), or %GTK_INVALID_LIST_POSITION
 */
guint
ticker_gtk_choice_index(
	LqlValue *choices,
	LqlValue *value
){
	GPtrArray *items;
	guint i;

	if (choices == NULL || value == NULL || lql_value_get_value_type(choices) != LQL_VALUE_TYPE_ARRAY)
		return GTK_INVALID_LIST_POSITION;
	items = lql_value_get_array(choices);
	for (i = 0; i < items->len; i++)
		if (same_value(value, lql_record_get(lql_value_get_record(g_ptr_array_index(items, i)), "value")))
			return i;
	return GTK_INVALID_LIST_POSITION;
}

/* a choice picked: the card runs again with it */
static void
on_choice_selected(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	TickerGtkCard *self = user_data;
	LqlValue *choices;
	LqlRecord *choice;
	const gchar *name;
	guint selected;

	(void)pspec;
	name = g_object_get_data(object, "ticker-param");
	choices = lql_record_get(self->widget->param_choices, name);
	selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
	if (choices == NULL || selected >= lql_value_get_array(choices)->len)
		return;
	choice = lql_value_get_record(g_ptr_array_index(lql_value_get_array(choices), selected));
	if (same_value(lql_record_get(self->picked, name), lql_record_get(choice, "value")))
		return;
	lql_record_set(self->picked, name, lql_record_get(choice, "value"));
	ticker_gtk_card_refresh(self);
}

/* one drop-down per parameter of the widget that lists choices, showing
 * the value in effect (the page's, else the widget's default) */
static void
add_choice_dropdowns(
	TickerGtkCard *self,
	GtkWidget     *header
){
	guint i;

	for (i = 0; self->widget->param_choices != NULL && i < lql_record_get_n_fields(self->widget->param_choices);
	     i++) {
		const gchar *name = lql_record_get_field_name(self->widget->param_choices, i);
		GPtrArray *items = lql_value_get_array(lql_record_get_field_value(self->widget->param_choices, i));
		g_autoptr(GtkStringList) labels = gtk_string_list_new(NULL);
		LqlValue *current;
		LqlValue *doc;
		GtkWidget *dropdown;
		guint selected;
		guint j;

		current = self->overrides != NULL ? lql_record_get(self->overrides, name) : NULL;
		if (current == NULL)
			current = lql_record_get(self->widget->params, name);
		selected = ticker_gtk_choice_index(lql_record_get_field_value(self->widget->param_choices, i), current);
		for (j = 0; j < items->len; j++) {
			LqlRecord *choice = lql_value_get_record(g_ptr_array_index(items, j));

			gtk_string_list_append(labels, lql_value_get_string(lql_record_get(choice, "label")));
		}
		dropdown = gtk_drop_down_new(G_LIST_MODEL(g_steal_pointer(&labels)), NULL);
		if (selected != GTK_INVALID_LIST_POSITION)
			gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), selected);
		g_object_set_data_full(G_OBJECT(dropdown), "ticker-param", g_strdup(name), g_free);
		doc = lql_record_get(self->widget->param_docs, name);
		gtk_widget_set_tooltip_text(dropdown, doc != NULL ? lql_value_get_string(doc) : name);
		gtk_widget_set_valign(dropdown, GTK_ALIGN_START);
		gtk_widget_add_css_class(dropdown, "flat");
		gtk_widget_add_css_class(dropdown, "ticker-card-choice");
		gtk_accessible_update_property(GTK_ACCESSIBLE(dropdown), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
		g_signal_connect(dropdown, "notify::selected", G_CALLBACK(on_choice_selected), self);
		g_hash_table_insert(self->choosers, g_strdup(name), dropdown);
		gtk_box_append(GTK_BOX(header), dropdown);
	}
}

/* ---------------------------------------------------------------------------
 * The menu
 * ------------------------------------------------------------------------- */

static void
action_show_query(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkCard *self = user_data;
	TickerGtkWindow *window = ticker_gtk_window_of(GTK_WIDGET(self));

	(void)action;
	(void)parameter;
	if (window != NULL)
		ticker_gtk_window_show_query(window, self->widget);
}

static void
action_copy_query(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkCard *self = user_data;
	TickerGtkWindow *window = ticker_gtk_window_of(GTK_WIDGET(self));

	(void)action;
	(void)parameter;
	gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(self)), self->widget->query);
	if (window != NULL)
		ticker_gtk_window_toast(window, "Query copied");
}

/* opens the widget editor: on the person's own widget, or on a copy of a
 * built-in one (saved only when they choose Save) */
static void
action_duplicate(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkCard *self = user_data;
	TickerGtkWindow *window = ticker_gtk_window_of(GTK_WIDGET(self));
	g_autofree gchar *page = NULL;

	(void)action;
	(void)parameter;
	if (window == NULL)
		return;
	page = g_strdup_printf("edit-widget:%s", self->widget->id);
	ticker_gtk_window_show_page(window, page);
}

static void
action_refresh(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	(void)action;
	(void)parameter;
	ticker_gtk_card_refresh(user_data);
}

static void
export_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerGtkCard) self = user_data;
	g_autoptr(GFile) file = NULL;
	g_autoptr(TickerCommandResult) shown = NULL;
	g_autofree gchar *csv = NULL;
	g_autoptr(GError) error = NULL;
	TickerGtkWindow *window;

	file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, NULL);
	if (file == NULL || self->table == NULL)
		return;
	shown = ticker_command_result_new_table(self->table);
	csv = ticker_command_result_format(shown, TICKER_OUTPUT_FORMAT_CSV);
	window = ticker_gtk_window_of(GTK_WIDGET(self));
	if (!g_file_replace_contents(file, csv, strlen(csv), NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL,
			&error)) {
		if (window != NULL)
			ticker_gtk_window_toast(window, error->message);
		return;
	}
	if (window != NULL)
		ticker_gtk_window_toast(window, "Exported");
}

static void
action_export(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkCard *self = user_data;
	g_autoptr(GtkFileDialog) dialog = NULL;
	g_autofree gchar *name = NULL;

	(void)action;
	(void)parameter;
	if (self->table == NULL)
		return;
	dialog = gtk_file_dialog_new();
	name = g_strdup_printf("%s.csv", self->widget->id);
	gtk_file_dialog_set_initial_name(dialog, name);
	gtk_file_dialog_save(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(self))), NULL, export_done,
		g_object_ref(self));
}

static const GActionEntry card_actions[] = {
	{ "show-query", action_show_query, NULL, NULL, NULL, { 0 } },
	{ "copy-query", action_copy_query, NULL, NULL, NULL, { 0 } },
	{ "duplicate", action_duplicate, NULL, NULL, NULL, { 0 } },
	{ "refresh", action_refresh, NULL, NULL, NULL, { 0 } },
	{ "export", action_export, NULL, NULL, NULL, { 0 } }
};

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_gtk_card_dispose(
	GObject *object
){
	TickerGtkCard *self = TICKER_GTK_CARD(object);

	g_clear_handle_id(&self->queued, g_source_remove);
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	g_clear_object(&self->cancellable);
	g_clear_object(&self->context);
	g_clear_pointer(&self->widget, ticker_widget_unref);
	g_clear_pointer(&self->dashboard, ticker_dashboard_unref);
	g_clear_pointer(&self->overrides, lql_record_unref);
	g_clear_pointer(&self->picked, lql_record_unref);
	g_clear_pointer(&self->choosers, g_hash_table_unref);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	g_clear_pointer(&self->table, lql_table_unref);

	G_OBJECT_CLASS(ticker_gtk_card_parent_class)->dispose(object);
}

static void
ticker_gtk_card_class_init(
	TickerGtkCardClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_gtk_card_dispose;
}

static void
ticker_gtk_card_init(
	TickerGtkCard *self
){
	(void)self;
}

/**
 * ticker_gtk_card_new:
 * @context: the context
 * @widget: the widget to show
 * @dashboard: (nullable): the dashboard it is on
 * @item: its place on @dashboard, or -1
 * @overrides: (nullable): parameter values that win over the dashboard's
 *
 * Returns: (transfer floating): a card; it runs its widget at once
 */
TickerGtkCard *
ticker_gtk_card_new(
	TickerContext   *context,
	TickerWidget    *widget,
	TickerDashboard *dashboard,
	gint             item,
	LqlRecord       *overrides
){
	TickerGtkCard *self;
	g_autoptr(GSimpleActionGroup) actions = NULL;
	g_autoptr(GMenu) menu = NULL;
	GtkWidget *header;
	GtkWidget *titles;
	GtkWidget *button;

	self = g_object_new(TICKER_GTK_TYPE_CARD, "orientation", GTK_ORIENTATION_VERTICAL, "spacing", 8, NULL);
	gtk_widget_add_css_class(GTK_WIDGET(self), "ticker-card");
	self->context = g_object_ref(context);
	self->widget = ticker_widget_ref(widget);
	self->dashboard = dashboard != NULL ? ticker_dashboard_ref(dashboard) : NULL;
	self->item = item;
	self->overrides = overrides != NULL ? lql_record_ref(overrides) : NULL;
	self->picked = lql_record_new();
	self->choosers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	if (widget->description != NULL)
		gtk_widget_set_tooltip_text(GTK_WIDGET(self), widget->description);

	/* header: title, when updated, a spinner and the menu */
	header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_hexpand(titles, TRUE);
	self->title = gtk_label_new(widget->title);
	gtk_label_set_xalign(GTK_LABEL(self->title), 0);
	gtk_label_set_ellipsize(GTK_LABEL(self->title), PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(self->title, "ticker-card-title");
	self->subtitle = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(self->subtitle), 0);
	gtk_widget_add_css_class(self->subtitle, "ticker-card-subtitle");
	gtk_box_append(GTK_BOX(titles), self->title);
	gtk_box_append(GTK_BOX(titles), self->subtitle);
	gtk_box_append(GTK_BOX(header), titles);
	self->spinner = adw_spinner_new();
	gtk_widget_set_visible(self->spinner, FALSE);
	gtk_box_append(GTK_BOX(header), self->spinner);
	add_choice_dropdowns(self, header);

	menu = g_menu_new();
	g_menu_append(menu, "Show LQL", "card.show-query");
	g_menu_append(menu, "Copy LQL", "card.copy-query");
	g_menu_append(menu, widget->builtin ? "Duplicate as custom widget…" : "Edit widget…", "card.duplicate");
	g_menu_append(menu, "Refresh", "card.refresh");
	g_menu_append(menu, "Export CSV…", "card.export");
	button = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(button), "view-more-symbolic");
	gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(button), G_MENU_MODEL(menu));
	gtk_widget_add_css_class(button, "flat");
	gtk_widget_set_valign(button, GTK_ALIGN_START);
	gtk_box_append(GTK_BOX(header), button);
	gtk_box_append(GTK_BOX(self), header);

	actions = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(actions), card_actions, G_N_ELEMENTS(card_actions), self);
	gtk_widget_insert_action_group(GTK_WIDGET(self), "card", G_ACTION_GROUP(actions));

	self->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(self->body, TRUE);
	gtk_box_append(GTK_BOX(self), self->body);

	queue_refresh(self);
	return self;
}

/**
 * ticker_gtk_card_set_overrides:
 * @self: a card
 * @overrides: (nullable): new parameter values
 *
 * Changes the card's parameters and runs it again.
 */
void
ticker_gtk_card_set_overrides(
	TickerGtkCard *self,
	LqlRecord     *overrides
){
	guint i;

	g_return_if_fail(TICKER_GTK_IS_CARD(self));

	/* a parameter the page changes takes over from the card's own pick
	 * (the page sends every edited parameter each time; only one whose
	 * value moved counts), and the card's drop-down shows it */
	for (i = 0; overrides != NULL && i < lql_record_get_n_fields(overrides); i++) {
		const gchar *name = lql_record_get_field_name(overrides, i);
		LqlValue *value = lql_record_get_field_value(overrides, i);
		LqlValue *before = self->overrides != NULL ? lql_record_get(self->overrides, name) : NULL;
		GtkWidget *dropdown = g_hash_table_lookup(self->choosers, name);
		guint place;

		if (before != NULL && same_value(before, value))
			continue;
		if (lql_record_get(self->picked, name) != NULL)
			lql_record_set(self->picked, name, value);
		if (dropdown == NULL)
			continue;
		place = ticker_gtk_choice_index(lql_record_get(self->widget->param_choices, name), value);
		if (place != GTK_INVALID_LIST_POSITION && place != gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown))) {
			g_signal_handlers_block_by_func(dropdown, on_choice_selected, self);
			gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), place);
			g_signal_handlers_unblock_by_func(dropdown, on_choice_selected, self);
		}
	}
	if (overrides != NULL)
		lql_record_ref(overrides);
	g_clear_pointer(&self->overrides, lql_record_unref);
	self->overrides = overrides;
	queue_refresh(self);
}

/**
 * ticker_gtk_card_set_theme:
 * @self: a card
 * @theme: the theme
 *
 * Redraws the card's view in @theme (charts carry their own colours).
 */
void
ticker_gtk_card_set_theme(
	TickerGtkCard *self,
	TickerTheme   *theme
){
	GtkWidget *child;

	g_return_if_fail(TICKER_GTK_IS_CARD(self));

	if (theme != NULL)
		ticker_theme_ref(theme);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	self->theme = theme;
	child = gtk_widget_get_first_child(self->body);
	if (child != NULL && TICKER_GTK_IS_CHART(child))
		ticker_gtk_chart_set_theme(TICKER_GTK_CHART(child), theme);
}

/**
 * ticker_gtk_card_is_loading:
 * @self: a card
 *
 * Returns: whether a run is in flight
 */
gboolean
ticker_gtk_card_is_loading(
	TickerGtkCard *self
){
	g_return_val_if_fail(TICKER_GTK_IS_CARD(self), FALSE);

	return self->loading;
}

/**
 * ticker_gtk_card_get_widget:
 * @self: a card
 *
 * Returns: (transfer none): the widget it shows
 */
TickerWidget *
ticker_gtk_card_get_widget(
	TickerGtkCard *self
){
	g_return_val_if_fail(TICKER_GTK_IS_CARD(self), NULL);

	return self->widget;
}
