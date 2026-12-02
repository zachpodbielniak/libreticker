/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-dashboard.c - a dashboard: its title, its parameters, and
 * its widgets as cards on a four-column grid.
 *
 * The parameters bar has an entry per dashboard parameter (a list is
 * comma-separated). Pressing Enter gives the edited values to every card,
 * which runs again with them; the values the dashboard file declares
 * stay the defaults. The widget gallery is the same page without a
 * dashboard: every widget with its own defaults, to browse and copy.
 */

#include <string.h>

#include "ticker-gtk.h"

#define GRID_COLUMNS   (4)
#define ROW_HEIGHT     (236)
#define GRID_SPACING   (16)

struct _TickerGtkDashboardPage
{
	GtkBox parent_instance;

	TickerContext   *context;
	TickerDashboard *dashboard;   /* NULL for the gallery */
	TickerTheme     *theme;
	LqlRecord       *overrides;   /* edited parameters */
	GPtrArray       *cards;       /* TickerGtkCard, borrowed from the grid */
	GHashTable      *entries;     /* parameter name -> GtkEntry */
	GtkWidget       *grid;
};

G_DEFINE_FINAL_TYPE(TickerGtkDashboardPage, ticker_gtk_dashboard_page, GTK_TYPE_BOX)

static void
ticker_gtk_dashboard_page_dispose(
	GObject *object
){
	TickerGtkDashboardPage *self = TICKER_GTK_DASHBOARD_PAGE(object);

	g_clear_object(&self->context);
	g_clear_pointer(&self->dashboard, ticker_dashboard_unref);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	g_clear_pointer(&self->overrides, lql_record_unref);
	g_clear_pointer(&self->cards, g_ptr_array_unref);
	g_clear_pointer(&self->entries, g_hash_table_unref);

	G_OBJECT_CLASS(ticker_gtk_dashboard_page_parent_class)->dispose(object);
}

static void
ticker_gtk_dashboard_page_class_init(
	TickerGtkDashboardPageClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_gtk_dashboard_page_dispose;
}

static void
ticker_gtk_dashboard_page_init(
	TickerGtkDashboardPage *self
){
	self->cards = g_ptr_array_new();
	self->entries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->overrides = lql_record_new();
}

/* a parameter value as the entry shows it: lists comma-separated */
static gchar *
entry_text(
	LqlValue *value
){
	if (value != NULL && lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);
		GString *out = g_string_new(NULL);
		guint i;

		for (i = 0; i < items->len; i++) {
			g_autofree gchar *item = ticker_format_value(g_ptr_array_index(items, i));

			g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", item);
		}
		return g_string_free(out, FALSE);
	}
	return value != NULL ? ticker_format_value(value) : g_strdup("");
}

/* gives the edited parameters to every card */
static void
apply_overrides(
	TickerGtkDashboardPage *self
){
	guint i;

	for (i = 0; i < self->cards->len; i++)
		ticker_gtk_card_set_overrides(g_ptr_array_index(self->cards, i), self->overrides);
}

static void
on_param_activate(
	GtkEntry *entry,
	gpointer  user_data
){
	TickerGtkDashboardPage *self = user_data;
	const gchar *name;

	name = g_object_get_data(G_OBJECT(entry), "ticker-param");
	ticker_gtk_dashboard_page_set_param(self, name, gtk_editable_get_text(GTK_EDITABLE(entry)));
}

/* a choice picked in the bar: the page's parameter takes its value */
static void
on_param_chosen(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	TickerGtkDashboardPage *self = user_data;
	g_autofree gchar *text = NULL;
	const gchar *name;
	LqlValue *choices;
	guint selected;

	(void)pspec;
	name = g_object_get_data(object, "ticker-param");
	choices = lql_record_get(self->dashboard->param_choices, name);
	selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
	if (choices == NULL || selected >= lql_value_get_array(choices)->len)
		return;
	text = entry_text(lql_record_get(lql_value_get_record(g_ptr_array_index(lql_value_get_array(choices), selected)),
		"value"));
	ticker_gtk_dashboard_page_set_param(self, name, text);
}

/* opens the page the button names */
static void
on_open_editor(
	GtkButton *button,
	gpointer   user_data
){
	TickerGtkWindow *window = ticker_gtk_window_of(GTK_WIDGET(button));

	(void)user_data;
	if (window != NULL)
		ticker_gtk_window_show_page(window, g_object_get_data(G_OBJECT(button), "ticker-page"));
}

/* the page's heading: title, description, and the parameters */
static GtkWidget *
header_new(
	TickerGtkDashboardPage *self,
	const gchar            *title,
	const gchar            *description
){
	GtkWidget *box;
	GtkWidget *label;
	guint i;

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_set_margin_start(box, 4);
	gtk_widget_set_margin_bottom(box, 6);
	{
		/* the title, and the editor's door: edit this dashboard, or a new widget */
		GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *button;

		label = gtk_label_new(title);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_widget_set_hexpand(label, TRUE);
		gtk_widget_add_css_class(label, "ticker-page-title");
		gtk_box_append(GTK_BOX(line), label);
		button = gtk_button_new_with_label(self->dashboard != NULL ?
			(self->dashboard->builtin ? "Customize…" : "Edit…") : "New widget…");
		gtk_widget_add_css_class(button, "pill");
		gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
		g_object_set_data_full(G_OBJECT(button), "ticker-page", self->dashboard != NULL ?
			g_strdup_printf("edit-dashboard:%s", self->dashboard->id) : g_strdup("new-widget"), g_free);
		g_signal_connect(button, "clicked", G_CALLBACK(on_open_editor), NULL);
		gtk_box_append(GTK_BOX(line), button);
		gtk_box_append(GTK_BOX(box), line);
	}
	if (description != NULL) {
		label = gtk_label_new(description);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_label_set_wrap(GTK_LABEL(label), TRUE);
		gtk_widget_add_css_class(label, "ticker-page-subtitle");
		gtk_box_append(GTK_BOX(box), label);
	}
	if (self->dashboard == NULL || lql_record_get_n_fields(self->dashboard->params) == 0)
		return box;

	/* one entry per parameter, under its description */
	{
		/* a flow box: the entries wrap onto more rows rather than widen the window */
		GtkWidget *params = gtk_flow_box_new();

		gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(params), GTK_SELECTION_NONE);
		gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(params), 8);
		gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(params), 12);
		gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(params), 8);
		gtk_widget_set_margin_top(params, 10);
		for (i = 0; i < lql_record_get_n_fields(self->dashboard->params); i++) {
			const gchar *name = lql_record_get_field_name(self->dashboard->params, i);
			LqlValue *doc = lql_record_get(self->dashboard->param_docs, name);
			g_autofree gchar *text = entry_text(lql_record_get_field_value(self->dashboard->params, i));
			g_autofree gchar *human = ticker_gtk_humanize(name);
			GtkWidget *entry;
			GtkWidget *group;
			GtkWidget *caption;
			LqlValue *choices;

			group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
			caption = gtk_label_new(doc != NULL ? lql_value_get_string(doc) : human);
			gtk_label_set_xalign(GTK_LABEL(caption), 0);
			gtk_widget_add_css_class(caption, "caption");
			gtk_widget_add_css_class(caption, "dim-label");
			choices = self->dashboard->param_choices != NULL ?
				lql_record_get(self->dashboard->param_choices, name) : NULL;
			if (choices != NULL) {
				/* listed choices: a drop-down of their labels */
				g_autoptr(GtkStringList) labels = gtk_string_list_new(NULL);
				GPtrArray *items = lql_value_get_array(choices);
				guint place;
				guint j;

				for (j = 0; j < items->len; j++)
					gtk_string_list_append(labels, lql_value_get_string(lql_record_get(
						lql_value_get_record(g_ptr_array_index(items, j)), "label")));
				entry = gtk_drop_down_new(G_LIST_MODEL(g_steal_pointer(&labels)), NULL);
				place = ticker_gtk_choice_index(choices, lql_record_get_field_value(self->dashboard->params, i));
				if (place != GTK_INVALID_LIST_POSITION)
					gtk_drop_down_set_selected(GTK_DROP_DOWN(entry), place);
				gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, human, -1);
				g_object_set_data_full(G_OBJECT(entry), "ticker-param", g_strdup(name), g_free);
				g_signal_connect(entry, "notify::selected", G_CALLBACK(on_param_chosen), self);
			} else {
				entry = gtk_entry_new();
				gtk_editable_set_text(GTK_EDITABLE(entry), text);
				gtk_entry_set_placeholder_text(GTK_ENTRY(entry), human);
				gtk_widget_set_tooltip_text(entry, "Press Enter to apply");
				gtk_editable_set_width_chars(GTK_EDITABLE(entry),
					lql_value_get_value_type(lql_record_get_field_value(self->dashboard->params, i)) ==
						LQL_VALUE_TYPE_ARRAY ? 36 : 12);
				g_object_set_data_full(G_OBJECT(entry), "ticker-param", g_strdup(name), g_free);
				g_signal_connect(entry, "activate", G_CALLBACK(on_param_activate), self);
			}
			g_hash_table_insert(self->entries, g_strdup(name), entry);
			gtk_box_append(GTK_BOX(group), caption);
			gtk_box_append(GTK_BOX(group), entry);
			gtk_widget_set_halign(group, GTK_ALIGN_START);
			gtk_flow_box_append(GTK_FLOW_BOX(params), group);
		}
		gtk_box_append(GTK_BOX(box), params);
	}
	return box;
}

/* places @card at the next free cell wide enough for it */
static void
place(
	GtkGrid   *grid,
	GtkWidget *card,
	guint      width,
	guint      height,
	guint     *column,
	guint     *row,
	guint     *row_height
){
	width = CLAMP(width, 1, GRID_COLUMNS);
	height = CLAMP(height, 1, 4);
	if (*column + width > GRID_COLUMNS) {
		*row += *row_height;
		*column = 0;
		*row_height = 0;
	}
	gtk_widget_set_size_request(card, -1, (gint)(height * ROW_HEIGHT + (height - 1) * GRID_SPACING));
	gtk_grid_attach(grid, card, (gint)*column, (gint)*row, (gint)width, (gint)height);
	*column += width;
	*row_height = MAX(*row_height, height);
}

/* the scrolled grid of cards inside the page */
static void
build(
	TickerGtkDashboardPage *self,
	const gchar            *title,
	const gchar            *description,
	GPtrArray              *widgets    /* the gallery's, or NULL */
){
	GtkWidget *scrolled;
	GtkWidget *content;
	guint column;
	guint row;
	guint row_height;
	guint i;

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(content, 22);
	gtk_widget_set_margin_end(content, 22);
	gtk_widget_set_margin_top(content, 18);
	gtk_widget_set_margin_bottom(content, 22);
	gtk_box_append(GTK_BOX(content), header_new(self, title, description));

	self->grid = gtk_grid_new();
	gtk_grid_set_column_homogeneous(GTK_GRID(self->grid), TRUE);
	gtk_grid_set_column_spacing(GTK_GRID(self->grid), GRID_SPACING);
	gtk_grid_set_row_spacing(GTK_GRID(self->grid), GRID_SPACING);
	gtk_box_append(GTK_BOX(content), self->grid);

	column = 0;
	row = 0;
	row_height = 0;
	if (self->dashboard != NULL) {
		for (i = 0; i < ticker_dashboard_get_n_items(self->dashboard); i++) {
			TickerDashboardItem *item = ticker_dashboard_get_item(self->dashboard, i);
			g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(self->context, item->widget);
			TickerGtkCard *card;

			if (widget == NULL)
				continue;
			card = ticker_gtk_card_new(self->context, widget, self->dashboard, (gint)i, NULL);
			ticker_gtk_card_set_theme(card, self->theme);
			g_ptr_array_add(self->cards, card);
			place(GTK_GRID(self->grid), GTK_WIDGET(card), item->width != 0 ? item->width : widget->width,
				item->height != 0 ? item->height : widget->height, &column, &row, &row_height);
		}
	} else {
		for (i = 0; i < widgets->len; i++) {
			TickerWidget *widget = g_ptr_array_index(widgets, i);
			TickerGtkCard *card = ticker_gtk_card_new(self->context, widget, NULL, -1, NULL);

			ticker_gtk_card_set_theme(card, self->theme);
			g_ptr_array_add(self->cards, card);
			/* the gallery shows every widget at its own size, at most two rows */
			place(GTK_GRID(self->grid), GTK_WIDGET(card), widget->width, MIN(widget->height, 2u),
				&column, &row, &row_height);
		}
	}

	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), content);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(self), scrolled);
}

/**
 * ticker_gtk_dashboard_page_new:
 * @context: the context
 * @dashboard: the dashboard
 * @theme: the theme
 *
 * Returns: (transfer floating): the page; its cards start loading at once
 */
TickerGtkDashboardPage *
ticker_gtk_dashboard_page_new(
	TickerContext   *context,
	TickerDashboard *dashboard,
	TickerTheme     *theme
){
	TickerGtkDashboardPage *self;

	self = g_object_new(TICKER_GTK_TYPE_DASHBOARD_PAGE, "orientation", GTK_ORIENTATION_VERTICAL, NULL);
	self->context = g_object_ref(context);
	self->dashboard = ticker_dashboard_ref(dashboard);
	self->theme = theme != NULL ? ticker_theme_ref(theme) : NULL;
	build(self, dashboard->title, dashboard->description, NULL);
	return self;
}

/**
 * ticker_gtk_gallery_page_new:
 * @context: the context
 * @theme: the theme
 *
 * Returns: (transfer floating): every widget, live, to browse and copy
 */
TickerGtkDashboardPage *
ticker_gtk_gallery_page_new(
	TickerContext *context,
	TickerTheme   *theme
){
	TickerGtkDashboardPage *self;
	g_autoptr(GPtrArray) widgets = NULL;

	self = g_object_new(TICKER_GTK_TYPE_DASHBOARD_PAGE, "orientation", GTK_ORIENTATION_VERTICAL, NULL);
	self->context = g_object_ref(context);
	self->theme = theme != NULL ? ticker_theme_ref(theme) : NULL;
	widgets = ticker_context_list_widgets(context);
	build(self, "Widgets",
		"Every widget, built in or yours, running with its own defaults. Each one is an LQL query: "
		"open its menu to see it, copy it, or duplicate it as your own.", widgets);
	return self;
}

/**
 * ticker_gtk_dashboard_page_refresh:
 * @self: a page
 *
 * Runs every card again.
 */
void
ticker_gtk_dashboard_page_refresh(
	TickerGtkDashboardPage *self
){
	guint i;

	g_return_if_fail(TICKER_GTK_IS_DASHBOARD_PAGE(self));

	for (i = 0; i < self->cards->len; i++)
		ticker_gtk_card_refresh(g_ptr_array_index(self->cards, i));
}

/**
 * ticker_gtk_dashboard_page_set_theme:
 * @self: a page
 * @theme: the theme
 *
 * Redraws every card in @theme.
 */
void
ticker_gtk_dashboard_page_set_theme(
	TickerGtkDashboardPage *self,
	TickerTheme            *theme
){
	guint i;

	g_return_if_fail(TICKER_GTK_IS_DASHBOARD_PAGE(self));

	if (theme != NULL)
		ticker_theme_ref(theme);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	self->theme = theme;
	for (i = 0; i < self->cards->len; i++)
		ticker_gtk_card_set_theme(g_ptr_array_index(self->cards, i), theme);
}

/**
 * ticker_gtk_dashboard_page_set_param:
 * @self: a page
 * @name: a dashboard parameter
 * @text: its value as text (lists comma-separated)
 *
 * Sets a parameter, updates its entry and runs every card again.
 */
void
ticker_gtk_dashboard_page_set_param(
	TickerGtkDashboardPage *self,
	const gchar            *name,
	const gchar            *text
){
	GtkWidget *entry;
	LqlValue *declared;
	LqlValue *value;

	g_return_if_fail(TICKER_GTK_IS_DASHBOARD_PAGE(self));

	if (self->dashboard == NULL || name == NULL || text == NULL)
		return;
	declared = lql_record_get(self->dashboard->params, name);
	if (declared == NULL)
		return;
	/* a list parameter stays a list even with one element */
	if (lql_value_get_value_type(declared) == LQL_VALUE_TYPE_ARRAY && strchr(text, ',') == NULL) {
		g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
		g_autofree gchar *trimmed = g_strstrip(g_strdup(text));

		if (*trimmed != '\0')
			g_ptr_array_add(items, lql_value_new_string(trimmed));
		value = lql_value_new_array(items);
	} else {
		value = ticker_lql_value_from_text(text);
	}
	lql_record_take(self->overrides, name, value);
	entry = g_hash_table_lookup(self->entries, name);
	if (entry != NULL && GTK_IS_DROP_DOWN(entry)) {
		guint place = ticker_gtk_choice_index(lql_record_get(self->dashboard->param_choices, name), value);

		/* a value outside the choices still applies; the drop-down keeps its place */
		if (place != GTK_INVALID_LIST_POSITION && place != gtk_drop_down_get_selected(GTK_DROP_DOWN(entry))) {
			g_signal_handlers_block_by_func(entry, on_param_chosen, self);
			gtk_drop_down_set_selected(GTK_DROP_DOWN(entry), place);
			g_signal_handlers_unblock_by_func(entry, on_param_chosen, self);
		}
	} else if (entry != NULL && g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(entry)), text) != 0) {
		gtk_editable_set_text(GTK_EDITABLE(entry), text);
	}
	apply_overrides(self);
}

/**
 * ticker_gtk_dashboard_page_count_loading:
 * @self: a page
 *
 * Returns: how many cards are still running
 */
guint
ticker_gtk_dashboard_page_count_loading(
	TickerGtkDashboardPage *self
){
	guint count;
	guint i;

	g_return_val_if_fail(TICKER_GTK_IS_DASHBOARD_PAGE(self), 0);

	count = 0;
	for (i = 0; i < self->cards->len; i++)
		if (ticker_gtk_card_is_loading(g_ptr_array_index(self->cards, i)))
			count++;
	return count;
}
