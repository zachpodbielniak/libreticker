/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-window.c - the libreticker window.
 *
 *   ┌──────────────┬────────────────────────────────────────┬───────────┐
 *   │ libreticker  │ header: title · refresh · palette · LQL │           │
 *   │              ├────────────────────────────────────────┤ inspector │
 *   │ DASHBOARDS   │ banner (demo data)                      │  (the     │
 *   │  Market      │                                         │  widget's │
 *   │  Income      │ the page: a dashboard, the widget       │  LQL)     │
 *   │  Instrument  │ gallery, the query page, appearance     │           │
 *   │ EXPLORE      │                                         │           │
 *   │  Widgets     │                                         │           │
 *   │  Query       │                                         │           │
 *   │ SETTINGS     │                                         │           │
 *   │  Appearance  │                                         │           │
 *   └──────────────┴────────────────────────────────────────┴───────────┘
 *
 * Pages are built the first time they are shown. Ctrl+K opens a palette
 * over pages, dashboards, widgets and themes. Every page's content comes
 * from commands; the window only arranges it and keeps the theme.
 */

#include <string.h>

#include "ticker-gtk.h"

struct _TickerGtkWindow
{
	AdwApplicationWindow parent_instance;

	TickerContext *context;
	TickerTheme   *theme;
	GHashTable    *pages;          /* page name -> GtkWidget, built on demand */
	gchar         *current;

	GtkWidget *split;
	GtkWidget *sidebar;
	GtkWidget *stack;
	GtkWidget *title;
	GtkWidget *toasts;
	GtkWidget *inspector_split;
	GtkWidget *inspector_title;
	GtkWidget *inspector_about;
	GtkWidget *inspector_query;
	GtkWidget *inspector_toggle;
	TickerWidget *inspected;
	gulong     event_handler;
	GdkTexture *previous_shot;    /* the page shown before Chat, pictured on leaving it */
	gchar      *previous_title;
};

G_DEFINE_FINAL_TYPE(TickerGtkWindow, ticker_gtk_window, ADW_TYPE_APPLICATION_WINDOW)

/* ---------------------------------------------------------------------------
 * Pages
 * ------------------------------------------------------------------------- */

static GtkWidget *appearance_page_new(TickerGtkWindow *self);

/* the page for @name, built on first use; NULL for an unknown name */
static GtkWidget *
ensure_page(
	TickerGtkWindow *self,
	const gchar     *name
){
	GtkWidget *page;

	page = g_hash_table_lookup(self->pages, name);
	if (page != NULL)
		return page;
	if (g_str_has_prefix(name, "dashboard:")) {
		g_autoptr(TickerDashboard) dashboard = ticker_context_lookup_dashboard(self->context, name + 10);

		if (dashboard == NULL)
			return NULL;
		page = GTK_WIDGET(ticker_gtk_dashboard_page_new(self->context, dashboard, self->theme));
	} else if (strcmp(name, "widgets") == 0) {
		page = GTK_WIDGET(ticker_gtk_gallery_page_new(self->context, self->theme));
	} else if (strcmp(name, "import") == 0) {
		page = ticker_gtk_import_page_new(self->context);
	} else if (strcmp(name, "lookup") == 0) {
		page = ticker_gtk_lookup_page_new(self->context);
	} else if (strcmp(name, "query") == 0) {
		page = ticker_gtk_query_page_new(self->context, self->theme);
	} else if (strcmp(name, "screens") == 0) {
		page = ticker_gtk_screens_page_new(self->context, self->theme);
	} else if (strcmp(name, "chat") == 0) {
		page = ticker_gtk_chat_page_new(self->context);
	} else if (strcmp(name, "new-widget") == 0) {
		page = ticker_gtk_widget_editor_new(self->context, self->theme, NULL, "my.widget");
	} else if (g_str_has_prefix(name, "edit-widget:")) {
		g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(self->context, name + 12);
		g_autofree gchar *id = NULL;

		if (widget == NULL)
			return NULL;
		/* a built-in widget is edited as the person's copy, my.<name> */
		if (widget->builtin) {
			const gchar *dot = strrchr(widget->id, '.');

			id = g_strdup_printf("my.%s", dot != NULL ? dot + 1 : widget->id);
		} else
			id = g_strdup(widget->id);
		page = ticker_gtk_widget_editor_new(self->context, self->theme, widget, id);
	} else if (strcmp(name, "new-dashboard") == 0) {
		page = ticker_gtk_dashboard_editor_new(self->context, NULL, "my-dashboard");
	} else if (g_str_has_prefix(name, "edit-dashboard:")) {
		g_autoptr(TickerDashboard) dashboard = ticker_context_lookup_dashboard(self->context, name + 15);
		g_autofree gchar *id = NULL;

		if (dashboard == NULL)
			return NULL;
		id = dashboard->builtin ? g_strdup_printf("my-%s", dashboard->id) : g_strdup(dashboard->id);
		page = ticker_gtk_dashboard_editor_new(self->context, dashboard, id);
	} else if (strcmp(name, "appearance") == 0) {
		page = appearance_page_new(self);
	} else {
		return NULL;
	}
	gtk_stack_add_named(GTK_STACK(self->stack), page, name);
	g_hash_table_insert(self->pages, g_strdup(name), page);
	return page;
}

/* whether @name is an editor page */
static gboolean
is_editor(
	const gchar *name
){
	return strcmp(name, "new-widget") == 0 || strcmp(name, "new-dashboard") == 0 ||
	       g_str_has_prefix(name, "edit-widget:") || g_str_has_prefix(name, "edit-dashboard:");
}

/* the title shown in the header for a page */
static gchar *
page_title(
	TickerGtkWindow *self,
	const gchar     *name
){
	if (g_str_has_prefix(name, "dashboard:")) {
		g_autoptr(TickerDashboard) dashboard = ticker_context_lookup_dashboard(self->context, name + 10);

		return g_strdup(dashboard != NULL ? dashboard->title : name);
	}
	if (strcmp(name, "widgets") == 0)
		return g_strdup("Widgets");
	if (strcmp(name, "lookup") == 0)
		return g_strdup("Lookup");
	if (strcmp(name, "import") == 0)
		return g_strdup("Import");
	if (strcmp(name, "query") == 0)
		return g_strdup("Query");
	if (strcmp(name, "screens") == 0)
		return g_strdup("Screens");
	if (strcmp(name, "chat") == 0)
		return g_strdup("Chat");
	if (strcmp(name, "new-widget") == 0 || g_str_has_prefix(name, "edit-widget:"))
		return g_strdup("Widget editor");
	if (strcmp(name, "new-dashboard") == 0 || g_str_has_prefix(name, "edit-dashboard:"))
		return g_strdup("Dashboard editor");
	return g_strdup("Appearance");
}

/* selects the sidebar row of @name, without re-entering */
static void
select_row(
	TickerGtkWindow *self,
	const gchar     *name
){
	GtkListBoxRow *row;
	gint i;

	for (i = 0; (row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->sidebar), i)) != NULL; i++) {
		if (g_strcmp0(g_object_get_data(G_OBJECT(row), "ticker-page"), name) == 0) {
			if (gtk_list_box_get_selected_row(GTK_LIST_BOX(self->sidebar)) != row)
				gtk_list_box_select_row(GTK_LIST_BOX(self->sidebar), row);
			return;
		}
	}
	/* a page without a row of its own (an editor): nothing is selected */
	gtk_list_box_unselect_all(GTK_LIST_BOX(self->sidebar));
}

/* the visible page, drawn now into previous_shot (and its title) */
static void
picture_current_page(
	TickerGtkWindow *self
){
	GtkWidget *child = gtk_stack_get_visible_child(GTK_STACK(self->stack));
	g_autoptr(GskRenderNode) node = NULL;
	GtkSnapshot *snapshot;
	GskRenderer *renderer;
	gint width;
	gint height;

	if (child == NULL || !gtk_widget_get_mapped(child) || gtk_widget_get_native(child) == NULL)
		return;
	width = gtk_widget_get_width(child);
	height = gtk_widget_get_height(child);
	if (width <= 0 || height <= 0)
		return;
	snapshot = gtk_snapshot_new();
	gtk_widget_snapshot_child(self->stack, child, snapshot);
	node = gtk_snapshot_free_to_node(snapshot);
	renderer = gtk_native_get_renderer(gtk_widget_get_native(child));
	if (node == NULL || renderer == NULL)
		return;
	g_clear_object(&self->previous_shot);
	self->previous_shot = gsk_renderer_render_texture(renderer, node,
		&GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
	g_free(self->previous_title);
	self->previous_title = page_title(self, self->current);
	g_strdelimit(self->previous_title, " /", '-');
}

/**
 * ticker_gtk_window_get_previous_page_shot:
 * @self: the window
 * @title: (out) (optional) (transfer none): that page's title
 *
 * Returns: (transfer none) (nullable): a picture of the page shown before
 *   the Chat page, taken when it was left
 */
GdkTexture *
ticker_gtk_window_get_previous_page_shot(
	TickerGtkWindow  *self,
	const gchar     **title
){
	g_return_val_if_fail(TICKER_GTK_IS_WINDOW(self), NULL);

	if (title != NULL)
		*title = self->previous_title;
	return self->previous_shot;
}

/**
 * ticker_gtk_window_show_page:
 * @self: the window
 * @page: "dashboard:ID", "lookup", "widgets", "screens" (or "screens:NAME"),
 *   "query", "chat" (or "chat:SESSION"), "import",
 *   "appearance", "new-widget", "edit-widget:ID", "new-dashboard" or
 *   "edit-dashboard:ID"
 *
 * An editor page is built afresh each time it is shown, from what is
 * saved now.
 *
 * Returns: %FALSE for an unknown page
 */
gboolean
ticker_gtk_window_show_page(
	TickerGtkWindow *self,
	const gchar     *page
){
	g_autofree gchar *title = NULL;
	GtkWidget *widget;

	g_return_val_if_fail(TICKER_GTK_IS_WINDOW(self), FALSE);

	/* screens:NAME: the Screens page with that screen chosen */
	if (g_str_has_prefix(page, "screens:")) {
		if (!ticker_gtk_window_show_page(self, "screens"))
			return FALSE;
		ticker_gtk_screens_page_open(g_hash_table_lookup(self->pages, "screens"), page + 8);
		return TRUE;
	}

	/* chat:ID: the Chat page with that session shown */
	if (g_str_has_prefix(page, "chat:")) {
		if (!ticker_gtk_window_show_page(self, "chat"))
			return FALSE;
		ticker_gtk_chat_page_show_session(g_hash_table_lookup(self->pages, "chat"), g_ascii_strtoll(page + 5, NULL, 10));
		return TRUE;
	}

	/* editors always start from what is saved */
	if (is_editor(page) && g_hash_table_contains(self->pages, page)) {
		gtk_stack_remove(GTK_STACK(self->stack), g_hash_table_lookup(self->pages, page));
		g_hash_table_remove(self->pages, page);
	}
	widget = ensure_page(self, page);
	if (widget == NULL)
		return FALSE;
	/* going to the chat: a picture of the page left, to attach */
	if (strcmp(page, "chat") == 0 && self->current != NULL && strcmp(self->current, "chat") != 0)
		picture_current_page(self);
	gtk_stack_set_visible_child(GTK_STACK(self->stack), widget);
	g_free(self->current);
	self->current = g_strdup(page);
	title = page_title(self, page);
	adw_window_title_set_title(ADW_WINDOW_TITLE(self->title), title);
	select_row(self, page);
	if (adw_overlay_split_view_get_collapsed(ADW_OVERLAY_SPLIT_VIEW(self->split)))
		adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(self->split), FALSE);
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * The sidebar
 * ------------------------------------------------------------------------- */

static void
add_section(
	GtkWidget   *list,
	const gchar *title
){
	GtkWidget *row;
	GtkWidget *label;

	label = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "ticker-section");
	row = gtk_list_box_row_new();
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), label);
	gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
	gtk_list_box_append(GTK_LIST_BOX(list), row);
}

static void
add_entry(
	GtkWidget   *list,
	const gchar *icon,
	const gchar *title,
	const gchar *page
){
	GtkWidget *row;
	GtkWidget *box;
	GtkWidget *image;
	GtkWidget *label;

	box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	image = gtk_image_new_from_icon_name(icon != NULL ? icon : "view-grid-symbolic");
	label = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_box_append(GTK_BOX(box), image);
	gtk_box_append(GTK_BOX(box), label);
	row = gtk_list_box_row_new();
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data_full(G_OBJECT(row), "ticker-page", g_strdup(page), g_free);
	gtk_list_box_append(GTK_LIST_BOX(list), row);
}

static void
on_row_selected(
	GtkListBox    *list,
	GtkListBoxRow *row,
	gpointer       user_data
){
	TickerGtkWindow *self = user_data;
	const gchar *page;

	(void)list;
	if (row == NULL)
		return;
	page = g_object_get_data(G_OBJECT(row), "ticker-page");
	if (page != NULL && g_strcmp0(page, self->current) != 0)
		ticker_gtk_window_show_page(self, page);
}

static void
fill_sidebar(
	TickerGtkWindow *self
){
	g_autoptr(GPtrArray) dashboards = NULL;
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(self->sidebar)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(self->sidebar), child);
	add_section(self->sidebar, "DASHBOARDS");
	dashboards = ticker_context_list_dashboards(self->context);
	/* the market overview first, then the others as their files order them */
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);
		g_autofree gchar *page = g_strdup_printf("dashboard:%s", dashboard->id);

		if (strcmp(dashboard->id, "overview") == 0)
			add_entry(self->sidebar, dashboard->icon, dashboard->title, page);
	}
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);
		g_autofree gchar *page = g_strdup_printf("dashboard:%s", dashboard->id);

		if (strcmp(dashboard->id, "overview") != 0)
			add_entry(self->sidebar, dashboard->icon, dashboard->title, page);
	}
	add_entry(self->sidebar, "list-add-symbolic", "New dashboard", "new-dashboard");
	add_section(self->sidebar, "EXPLORE");
	add_entry(self->sidebar, "view-app-grid-symbolic", "Widgets", "widgets");
	add_entry(self->sidebar, "edit-find-symbolic", "Screens", "screens");
	add_entry(self->sidebar, "system-search-symbolic", "Lookup", "lookup");
	add_entry(self->sidebar, "utilities-terminal-symbolic", "Query", "query");
	add_entry(self->sidebar, "user-available-symbolic", "Chat", "chat");
	add_section(self->sidebar, "ACCOUNTS");
	add_entry(self->sidebar, "document-open-symbolic", "Import", "import");
	add_section(self->sidebar, "SETTINGS");
	add_entry(self->sidebar, "applications-graphics-symbolic", "Appearance", "appearance");
}

/* ---------------------------------------------------------------------------
 * The inspector: a widget's LQL
 * ------------------------------------------------------------------------- */

/**
 * ticker_gtk_window_show_query:
 * @self: the window
 * @widget: a widget
 *
 * Opens the inspector on @widget's query.
 */
void
ticker_gtk_window_show_query(
	TickerGtkWindow *self,
	TickerWidget    *widget
){
	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	if (widget != NULL)
		ticker_widget_ref(widget);
	g_clear_pointer(&self->inspected, ticker_widget_unref);
	g_clear_object(&self->previous_shot);
	g_clear_pointer(&self->previous_title, g_free);
	self->inspected = widget;
	if (widget == NULL)
		return;
	gtk_label_set_text(GTK_LABEL(self->inspector_title), widget->title);
	gtk_label_set_text(GTK_LABEL(self->inspector_about), widget->description != NULL ? widget->description : "");
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->inspector_query)), widget->query, -1);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->inspector_toggle), TRUE);
}

static void
on_inspector_copy(
	GtkButton *button,
	gpointer   user_data
){
	TickerGtkWindow *self = user_data;

	(void)button;
	if (self->inspected == NULL)
		return;
	gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(self)), self->inspected->query);
	ticker_gtk_window_toast(self, "Query copied");
}

static GtkWidget *
inspector_new(
	TickerGtkWindow *self
){
	GtkWidget *box;
	GtkWidget *heading;
	GtkWidget *scrolled;
	GtkWidget *button;
	GtkWidget *hint;

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_add_css_class(box, "ticker-inspector");
	gtk_widget_set_margin_start(box, 16);
	gtk_widget_set_margin_end(box, 16);
	gtk_widget_set_margin_top(box, 16);
	gtk_widget_set_margin_bottom(box, 16);
	heading = gtk_label_new("LQL");
	gtk_label_set_xalign(GTK_LABEL(heading), 0);
	gtk_widget_add_css_class(heading, "ticker-section");
	gtk_widget_set_margin_start(heading, 0);
	gtk_box_append(GTK_BOX(box), heading);
	self->inspector_title = gtk_label_new("Pick a widget");
	gtk_label_set_xalign(GTK_LABEL(self->inspector_title), 0);
	gtk_label_set_wrap(GTK_LABEL(self->inspector_title), TRUE);
	gtk_widget_add_css_class(self->inspector_title, "title-3");
	gtk_box_append(GTK_BOX(box), self->inspector_title);
	self->inspector_about = gtk_label_new("Open a widget's menu and choose Show LQL to read its query here.");
	gtk_label_set_xalign(GTK_LABEL(self->inspector_about), 0);
	gtk_label_set_wrap(GTK_LABEL(self->inspector_about), TRUE);
	gtk_widget_add_css_class(self->inspector_about, "dim-label");
	gtk_box_append(GTK_BOX(box), self->inspector_about);

	self->inspector_query = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(self->inspector_query), FALSE);
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(self->inspector_query), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(self->inspector_query), GTK_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(self->inspector_query, "ticker-code");
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), self->inspector_query);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(box), scrolled);

	button = gtk_button_new_with_label("Copy query");
	gtk_widget_add_css_class(button, "pill");
	g_signal_connect(button, "clicked", G_CALLBACK(on_inspector_copy), self);
	gtk_box_append(GTK_BOX(box), button);
	hint = gtk_label_new("Paste it into the Query page, `libreticker query run`, or a widget file of "
		"your own in ~/.config/libreticker/widgets/.");
	gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
	gtk_label_set_xalign(GTK_LABEL(hint), 0);
	gtk_widget_add_css_class(hint, "caption");
	gtk_widget_add_css_class(hint, "dim-label");
	gtk_box_append(GTK_BOX(box), hint);
	return box;
}

/* ---------------------------------------------------------------------------
 * Appearance
 * ------------------------------------------------------------------------- */

static void
on_theme_selected(
	AdwComboRow *row,
	GParamSpec  *pspec,
	gpointer     user_data
){
	TickerGtkWindow *self = user_data;
	g_autoptr(GPtrArray) themes = NULL;
	guint index;

	(void)pspec;
	index = adw_combo_row_get_selected(row);
	themes = ticker_context_list_themes(self->context);
	if (index < themes->len)
		ticker_gtk_window_set_theme(self, ((TickerTheme *)g_ptr_array_index(themes, index))->name);
}

static GtkWidget *
appearance_page_new(
	TickerGtkWindow *self
){
	g_autoptr(GPtrArray) themes = NULL;
	g_autoptr(GtkStringList) names = NULL;
	GtkWidget *page;
	GtkWidget *group;
	GtkWidget *row;
	guint selected;
	guint i;

	page = adw_preferences_page_new();
	group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Theme");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(group),
		"Colours for the window, the tables and every chart. Add your own as "
		"~/.config/libreticker/themes/NAME.yaml.");
	names = gtk_string_list_new(NULL);
	themes = ticker_context_list_themes(self->context);
	selected = 0;
	for (i = 0; i < themes->len; i++) {
		TickerTheme *theme = g_ptr_array_index(themes, i);

		gtk_string_list_append(names, theme->label);
		if (self->theme != NULL && g_strcmp0(theme->name, self->theme->name) == 0)
			selected = i;
	}
	row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Theme");
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(names));
	adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
	g_signal_connect(row, "notify::selected", G_CALLBACK(on_theme_selected), self);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));

	group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Data");
	row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Database");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), ticker_store_get_path(ticker_context_get_store(self->context)));
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Demo market");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
		ticker_config_get_demo(ticker_context_get_config(self->context)) ?
		"On: synthetic data is served first (demo: false in config.yaml turns it off)" : "Off");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));
	return page;
}

/* remembers the theme for the next start, in gtk.yaml beside config.yaml */
static void
save_theme(
	TickerGtkWindow *self
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;

	dir = g_path_get_dirname(ticker_config_get_path(ticker_context_get_config(self->context)));
	if (g_mkdir_with_parents(dir, 0700) != 0)
		return;
	path = g_build_filename(dir, "gtk.yaml", NULL);
	text = g_strdup_printf("# the GTK client's own settings\ntheme: %s\n", self->theme->name);
	g_file_set_contents(path, text, -1, NULL);
}

/**
 * ticker_gtk_window_set_theme:
 * @self: the window
 * @name: a theme name
 *
 * Switches every page, card and chart to the theme, at once.
 */
void
ticker_gtk_window_set_theme(
	TickerGtkWindow *self,
	const gchar     *name
){
	TickerTheme *theme;
	GHashTableIter iter;
	gpointer page;

	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	theme = ticker_context_lookup_theme(self->context, name);
	if (theme == NULL)
		return;
	g_clear_pointer(&self->theme, ticker_theme_unref);
	self->theme = theme;
	ticker_config_set_theme(ticker_context_get_config(self->context), name);
	ticker_gtk_style_apply(theme);
	g_hash_table_iter_init(&iter, self->pages);
	while (g_hash_table_iter_next(&iter, NULL, &page))
		if (TICKER_GTK_IS_DASHBOARD_PAGE(page))
			ticker_gtk_dashboard_page_set_theme(page, theme);
	/* the query page builds its views with the theme: rebuild it lazily */
	if (g_hash_table_contains(self->pages, "query") && g_strcmp0(self->current, "query") != 0) {
		gtk_stack_remove(GTK_STACK(self->stack), g_hash_table_lookup(self->pages, "query"));
		g_hash_table_remove(self->pages, "query");
	}
	save_theme(self);
}

/* ---------------------------------------------------------------------------
 * The palette (Ctrl+K)
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerGtkWindow *window;
	GtkWidget       *dialog;
	GtkWidget       *list;
} Palette;

static void
palette_add(
	Palette     *palette,
	const gchar *icon,
	const gchar *title,
	const gchar *kind,
	const gchar *target
){
	GtkWidget *row;

	row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), kind);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name(icon));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
	g_object_set_data_full(G_OBJECT(row), "ticker-target", g_strdup(target), g_free);
	g_object_set_data_full(G_OBJECT(row), "ticker-haystack", g_utf8_casefold(title, -1), g_free);
	gtk_list_box_append(GTK_LIST_BOX(palette->list), row);
}

static void
on_palette_activated(
	GtkListBox    *list,
	GtkListBoxRow *row,
	gpointer       user_data
){
	Palette *palette = user_data;
	const gchar *target;

	(void)list;
	target = g_object_get_data(G_OBJECT(row), "ticker-target");
	if (g_str_has_prefix(target, "theme:")) {
		ticker_gtk_window_set_theme(palette->window, target + 6);
	} else if (g_str_has_prefix(target, "widget:")) {
		g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(palette->window->context, target + 7);

		ticker_gtk_window_show_query(palette->window, widget);
	} else {
		ticker_gtk_window_show_page(palette->window, target);
	}
	adw_dialog_close(ADW_DIALOG(palette->dialog));
}

static void
on_palette_search(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	Palette *palette = user_data;
	g_autofree gchar *needle = g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(entry)), -1);
	GtkListBoxRow *row;
	GtkListBoxRow *first;
	gint i;

	first = NULL;
	for (i = 0; (row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(palette->list), i)) != NULL; i++) {
		const gchar *haystack = g_object_get_data(G_OBJECT(row), "ticker-haystack");
		gboolean match = *needle == '\0' || strstr(haystack, needle) != NULL;

		gtk_widget_set_visible(GTK_WIDGET(row), match);
		if (match && first == NULL)
			first = row;
	}
	if (first != NULL)
		gtk_list_box_select_row(GTK_LIST_BOX(palette->list), first);
}

static void
on_palette_enter(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	Palette *palette = user_data;
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette->list));

	(void)entry;
	if (row != NULL)
		on_palette_activated(GTK_LIST_BOX(palette->list), row, palette);
}

static void
open_palette(
	TickerGtkWindow *self
){
	g_autoptr(GPtrArray) dashboards = NULL;
	g_autoptr(GPtrArray) widgets = NULL;
	g_autoptr(GPtrArray) themes = NULL;
	Palette *palette;
	GtkWidget *box;
	GtkWidget *search;
	GtkWidget *scrolled;
	guint i;

	palette = g_new0(Palette, 1);
	palette->window = self;
	palette->dialog = GTK_WIDGET(adw_dialog_new());
	adw_dialog_set_title(ADW_DIALOG(palette->dialog), "Go to");
	adw_dialog_set_content_width(ADW_DIALOG(palette->dialog), 520);
	adw_dialog_set_content_height(ADW_DIALOG(palette->dialog), 520);
	g_object_set_data_full(G_OBJECT(palette->dialog), "ticker-palette", palette, g_free);

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);
	search = gtk_search_entry_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Dashboards, widgets, pages, themes…");
	gtk_box_append(GTK_BOX(box), search);
	palette->list = gtk_list_box_new();
	gtk_widget_add_css_class(palette->list, "boxed-list");
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), palette->list);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(box), scrolled);
	adw_dialog_set_child(ADW_DIALOG(palette->dialog), box);

	dashboards = ticker_context_list_dashboards(self->context);
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);
		g_autofree gchar *target = g_strdup_printf("dashboard:%s", dashboard->id);

		palette_add(palette, dashboard->icon != NULL ? dashboard->icon : "view-grid-symbolic",
			dashboard->title, "Dashboard", target);
	}
	palette_add(palette, "view-app-grid-symbolic", "Widgets", "Page", "widgets");
	palette_add(palette, "system-search-symbolic", "Lookup", "Page", "lookup");
	palette_add(palette, "edit-find-symbolic", "Screens", "Page", "screens");
	palette_add(palette, "list-add-symbolic", "New widget", "Editor", "new-widget");
	palette_add(palette, "list-add-symbolic", "New dashboard", "Editor", "new-dashboard");
	palette_add(palette, "document-open-symbolic", "Import", "Page", "import");
	palette_add(palette, "utilities-terminal-symbolic", "Query", "Page", "query");
	palette_add(palette, "user-available-symbolic", "Chat", "Page", "chat");
	palette_add(palette, "applications-graphics-symbolic", "Appearance", "Page", "appearance");
	widgets = ticker_context_list_widgets(self->context);
	for (i = 0; i < widgets->len; i++) {
		TickerWidget *widget = g_ptr_array_index(widgets, i);
		g_autofree gchar *target = g_strdup_printf("widget:%s", widget->id);
		g_autofree gchar *kind = g_strdup_printf("Widget %s · show its LQL", widget->id);

		palette_add(palette, "text-x-generic-symbolic", widget->title, kind, target);
	}
	themes = ticker_context_list_themes(self->context);
	for (i = 0; i < themes->len; i++) {
		TickerTheme *theme = g_ptr_array_index(themes, i);
		g_autofree gchar *target = g_strdup_printf("theme:%s", theme->name);

		palette_add(palette, "applications-graphics-symbolic", theme->label, "Theme", target);
	}
	g_signal_connect(palette->list, "row-activated", G_CALLBACK(on_palette_activated), palette);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_palette_search), palette);
	g_signal_connect(search, "activate", G_CALLBACK(on_palette_enter), palette);
	adw_dialog_present(ADW_DIALOG(palette->dialog), GTK_WIDGET(self));
	gtk_widget_grab_focus(search);
}

/* ---------------------------------------------------------------------------
 * Actions
 * ------------------------------------------------------------------------- */

static void
action_palette(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	(void)action;
	(void)parameter;
	open_palette(user_data);
}

static void
action_refresh(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkWindow *self = user_data;
	GtkWidget *page;

	(void)action;
	(void)parameter;
	page = self->current != NULL ? g_hash_table_lookup(self->pages, self->current) : NULL;
	if (page != NULL && TICKER_GTK_IS_DASHBOARD_PAGE(page))
		ticker_gtk_dashboard_page_refresh(TICKER_GTK_DASHBOARD_PAGE(page));
}

static void
action_sidebar(
	GSimpleAction *action,
	GVariant      *parameter,
	gpointer       user_data
){
	TickerGtkWindow *self = user_data;
	AdwOverlaySplitView *split = ADW_OVERLAY_SPLIT_VIEW(self->split);

	(void)action;
	(void)parameter;
	adw_overlay_split_view_set_show_sidebar(split, !adw_overlay_split_view_get_show_sidebar(split));
}

static const GActionEntry window_actions[] = {
	{ "palette", action_palette, NULL, NULL, NULL, { 0 } },
	{ "refresh", action_refresh, NULL, NULL, NULL, { 0 } },
	{ "sidebar", action_sidebar, NULL, NULL, NULL, { 0 } }
};

/* an alert fired: a toast with its message. Catalogue changes (a widget
 * or dashboard saved or deleted): the sidebar
 * lists the dashboards again, and every page built from the catalogues
 * but not shown is dropped, to be built again from what is saved now */
static void
on_context_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	TickerGtkWindow *self = user_data;
	g_autoptr(GPtrArray) stale = NULL;
	GHashTableIter iter;
	gpointer name;
	gpointer page;
	guint i;

	(void)context;
	/* an alert that fired here (alert check) says so */
	if (event->kind == TICKER_EVENT_ALERT_FIRED && event->detail != NULL) {
		ticker_gtk_window_toast(self, event->detail);
		return;
	}
	if (event->kind != TICKER_EVENT_DATA_CHANGED || g_strcmp0(event->detail, "catalogs") != 0)
		return;
	stale = g_ptr_array_new_with_free_func(g_free);
	g_hash_table_iter_init(&iter, self->pages);
	while (g_hash_table_iter_next(&iter, &name, &page))
		if (g_strcmp0(name, self->current) != 0 &&
		    (g_strcmp0(name, "widgets") == 0 || g_str_has_prefix(name, "dashboard:") || is_editor(name)))
			g_ptr_array_add(stale, g_strdup(name));
	for (i = 0; i < stale->len; i++) {
		gtk_stack_remove(GTK_STACK(self->stack), g_hash_table_lookup(self->pages, g_ptr_array_index(stale, i)));
		g_hash_table_remove(self->pages, g_ptr_array_index(stale, i));
	}
	fill_sidebar(self);
	if (self->current != NULL)
		select_row(self, self->current);
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_gtk_window_dispose(
	GObject *object
){
	TickerGtkWindow *self = TICKER_GTK_WINDOW(object);

	if (self->context != NULL && self->event_handler != 0)
		g_signal_handler_disconnect(self->context, self->event_handler);
	self->event_handler = 0;
	g_clear_object(&self->context);
	g_clear_pointer(&self->theme, ticker_theme_unref);
	g_clear_pointer(&self->pages, g_hash_table_unref);
	g_clear_pointer(&self->current, g_free);
	g_clear_pointer(&self->inspected, ticker_widget_unref);

	G_OBJECT_CLASS(ticker_gtk_window_parent_class)->dispose(object);
}

static void
ticker_gtk_window_class_init(
	TickerGtkWindowClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_gtk_window_dispose;
}

static void
ticker_gtk_window_init(
	TickerGtkWindow *self
){
	self->pages = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

/**
 * ticker_gtk_window_new:
 * @application: the application
 * @context: the context everything comes from
 * @page: (nullable): the page to open on (see ticker_gtk_window_show_page());
 *   %NULL, or a page that does not exist, for the first dashboard
 *
 * Only the page opened on is built, so a window asked to open on one page
 * does not load the first dashboard's data on the way.
 *
 * Returns: (transfer full): the window
 */
TickerGtkWindow *
ticker_gtk_window_new(
	AdwApplication *application,
	TickerContext  *context,
	const gchar    *page
){
	TickerGtkWindow *self;
	GtkWidget *sidebar_view;
	GtkWidget *sidebar_header;
	GtkWidget *brand;
	GtkWidget *scrolled;
	GtkWidget *content_view;
	GtkWidget *header;
	GtkWidget *button;
	GtkWidget *banner;
	GtkWidget *body;
	AdwBreakpoint *breakpoint;
	g_autoptr(GSimpleActionGroup) actions = NULL;

	self = g_object_new(TICKER_GTK_TYPE_WINDOW, "application", application,
		"default-width", 1440, "default-height", 920, "title", "libreticker", NULL);
	gtk_widget_add_css_class(GTK_WIDGET(self), "ticker-window");
	self->context = g_object_ref(context);
	self->theme = ticker_context_get_theme(context);
	ticker_gtk_style_apply(self->theme);

	/* the sidebar: brand, then the page list */
	sidebar_view = adw_toolbar_view_new();
	gtk_widget_add_css_class(sidebar_view, "ticker-sidebar");
	sidebar_header = adw_header_bar_new();
	brand = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(brand), "<span>libre</span><span weight=\"heavy\">ticker</span>");
	gtk_widget_add_css_class(brand, "ticker-brand");
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(sidebar_header), brand);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(sidebar_view), sidebar_header);
	self->sidebar = gtk_list_box_new();
	gtk_widget_add_css_class(self->sidebar, "navigation-sidebar");
	g_signal_connect(self->sidebar, "row-selected", G_CALLBACK(on_row_selected), self);
	fill_sidebar(self);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), self->sidebar);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(sidebar_view), scrolled);

	/* the content: header, banner, toasts over the pages, inspector */
	content_view = adw_toolbar_view_new();
	header = adw_header_bar_new();
	self->title = adw_window_title_new("libreticker", NULL);
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), self->title);
	button = gtk_button_new_from_icon_name("sidebar-show-symbolic");
	gtk_widget_set_tooltip_text(button, "Show the sidebar (F9)");
	gtk_actionable_set_action_name(GTK_ACTIONABLE(button), "win.sidebar");
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), button);
	self->inspector_toggle = gtk_toggle_button_new();
	gtk_button_set_icon_name(GTK_BUTTON(self->inspector_toggle), "text-x-generic-symbolic");
	gtk_widget_set_tooltip_text(self->inspector_toggle, "The selected widget's LQL");
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), self->inspector_toggle);
	button = gtk_button_new_from_icon_name("system-search-symbolic");
	gtk_widget_set_tooltip_text(button, "Go to… (Ctrl+K)");
	gtk_actionable_set_action_name(GTK_ACTIONABLE(button), "win.palette");
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), button);
	button = gtk_button_new_from_icon_name("view-refresh-symbolic");
	gtk_widget_set_tooltip_text(button, "Refresh (Ctrl+R)");
	gtk_actionable_set_action_name(GTK_ACTIONABLE(button), "win.refresh");
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), button);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content_view), header);

	banner = adw_banner_new("Demo market: every number here is synthetic, not real market data");
	adw_banner_set_revealed(ADW_BANNER(banner), ticker_config_get_demo(ticker_context_get_config(context)));
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content_view), banner);

	self->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(self->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	self->inspector_split = adw_overlay_split_view_new();
	adw_overlay_split_view_set_sidebar_position(ADW_OVERLAY_SPLIT_VIEW(self->inspector_split), GTK_PACK_END);
	adw_overlay_split_view_set_content(ADW_OVERLAY_SPLIT_VIEW(self->inspector_split), self->stack);
	adw_overlay_split_view_set_sidebar(ADW_OVERLAY_SPLIT_VIEW(self->inspector_split), inspector_new(self));
	adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(self->inspector_split), FALSE);
	adw_overlay_split_view_set_sidebar_width_fraction(ADW_OVERLAY_SPLIT_VIEW(self->inspector_split), 0.28);
	g_object_bind_property(self->inspector_toggle, "active", self->inspector_split, "show-sidebar",
		G_BINDING_BIDIRECTIONAL | G_BINDING_SYNC_CREATE);
	self->toasts = adw_toast_overlay_new();
	adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(self->toasts), self->inspector_split);
	body = self->toasts;
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(content_view), body);

	self->split = adw_overlay_split_view_new();
	adw_overlay_split_view_set_sidebar(ADW_OVERLAY_SPLIT_VIEW(self->split), sidebar_view);
	adw_overlay_split_view_set_content(ADW_OVERLAY_SPLIT_VIEW(self->split), content_view);
	adw_overlay_split_view_set_max_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(self->split), 250);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(self), self->split);

	/* narrow windows fold the sidebar and the inspector away */
	breakpoint = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 900sp"));
	{
		GValue yes = G_VALUE_INIT;

		g_value_init(&yes, G_TYPE_BOOLEAN);
		g_value_set_boolean(&yes, TRUE);
		adw_breakpoint_add_setter(breakpoint, G_OBJECT(self->split), "collapsed", &yes);
		adw_breakpoint_add_setter(breakpoint, G_OBJECT(self->inspector_split), "collapsed", &yes);
		g_value_unset(&yes);
	}
	adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(self), breakpoint);

	actions = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(actions), window_actions, G_N_ELEMENTS(window_actions), self);
	gtk_widget_insert_action_group(GTK_WIDGET(self), "win", G_ACTION_GROUP(actions));
	self->event_handler = g_signal_connect(context, "event", G_CALLBACK(on_context_event), self);

	if (page == NULL || !ticker_gtk_window_show_page(self, page)) {
		if (page != NULL)
			g_printerr("libreticker-gtk: there is no page '%s'\n", page);
		ticker_gtk_window_show_page(self, "dashboard:overview");
	}

	/* a theme, widget or dashboard file of the user's that did not load
	 * is said once, not dropped silently */
	{
		g_autoptr(GPtrArray) widgets = ticker_context_list_widgets(context);
		g_autoptr(GPtrArray) themes = ticker_context_list_themes(context);
		GPtrArray *problems = ticker_context_get_catalog_problems(context);
		guint i;

		for (i = 0; i < problems->len; i++)
			g_printerr("libreticker-gtk: %s\n", (const gchar *)g_ptr_array_index(problems, i));
		if (problems->len > 0) {
			g_autofree gchar *message = g_strdup_printf(
				"%u of your files did not load: 'libreticker widget list' says why", problems->len);

			ticker_gtk_window_toast(self, message);
		}
	}
	return self;
}

/**
 * ticker_gtk_window_toast:
 * @self: the window
 * @message: what to say
 *
 * Shows a short message over the page.
 */
void
ticker_gtk_window_toast(
	TickerGtkWindow *self,
	const gchar     *message
){
	AdwToast *toast;

	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	toast = adw_toast_new(message);
	adw_toast_set_timeout(toast, 4);
	adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(self->toasts), toast);
}

/**
 * ticker_gtk_window_count_loading:
 * @self: the window
 *
 * Returns: how many cards (and searches) of the pages built so far are
 *   still running
 */
guint
ticker_gtk_window_count_loading(
	TickerGtkWindow *self
){
	GHashTableIter iter;
	gpointer name;
	gpointer page;
	guint count;

	g_return_val_if_fail(TICKER_GTK_IS_WINDOW(self), 0);

	/* every page built so far, shown or not: a hidden page still loading
	 * relays out the window, and a picture taken then is empty */
	count = 0;
	g_hash_table_iter_init(&iter, self->pages);
	while (g_hash_table_iter_next(&iter, &name, &page)) {
		if (g_strcmp0(name, "lookup") == 0)
			count += ticker_gtk_lookup_page_is_busy(page) ? 1 : 0;
		else if (g_strcmp0(name, "import") == 0)
			count += ticker_gtk_import_page_is_busy(page) ? 1 : 0;
		else if (g_strcmp0(name, "screens") == 0)
			count += ticker_gtk_screens_page_is_busy(page) ? 1 : 0;
		else if (g_strcmp0(name, "chat") == 0)
			count += ticker_gtk_chat_page_is_busy(page) ? 1 : 0;
		else if (g_strcmp0(name, "new-widget") == 0 || g_str_has_prefix(name, "edit-widget:"))
			count += ticker_gtk_widget_editor_is_busy(page) ? 1 : 0;
		else if (TICKER_GTK_IS_DASHBOARD_PAGE(page))
			count += ticker_gtk_dashboard_page_count_loading(TICKER_GTK_DASHBOARD_PAGE(page));
	}
	return count;
}

/**
 * ticker_gtk_window_import:
 * @self: the window
 * @path: a broker's export
 *
 * Opens the Import page showing what importing @path would do (--import).
 */
void
ticker_gtk_window_import(
	TickerGtkWindow *self,
	const gchar     *path
){
	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	if (ticker_gtk_window_show_page(self, "import"))
		ticker_gtk_import_page_open(g_hash_table_lookup(self->pages, "import"), path);
}

/**
 * ticker_gtk_window_lookup:
 * @self: the window
 * @text: what to search for
 *
 * Opens the Lookup page searching for @text (the --search option).
 */
void
ticker_gtk_window_lookup(
	TickerGtkWindow *self,
	const gchar     *text
){
	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	if (ticker_gtk_window_show_page(self, "lookup"))
		ticker_gtk_lookup_page_search(g_hash_table_lookup(self->pages, "lookup"), text);
}

/**
 * ticker_gtk_window_set_page_param:
 * @self: the window
 * @name: a parameter of the current dashboard
 * @value: its value as text
 *
 * Sets a parameter of the dashboard on show (the --param option).
 */
void
ticker_gtk_window_set_page_param(
	TickerGtkWindow *self,
	const gchar     *name,
	const gchar     *value
){
	GtkWidget *page;

	g_return_if_fail(TICKER_GTK_IS_WINDOW(self));

	page = self->current != NULL ? g_hash_table_lookup(self->pages, self->current) : NULL;
	if (page != NULL && TICKER_GTK_IS_DASHBOARD_PAGE(page))
		ticker_gtk_dashboard_page_set_param(TICKER_GTK_DASHBOARD_PAGE(page), name, value);
	/* the Chat page: send=TEXT sends it, as if typed */
	else if (page != NULL && g_strcmp0(self->current, "chat") == 0 && g_strcmp0(name, "send") == 0)
		ticker_gtk_chat_page_send(page, value);
}
