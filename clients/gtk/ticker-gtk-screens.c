/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-screens.c - the Screens page: the saved LQL screens on the
 * left, the chosen one's query and its result on the right.
 *
 * The list comes from the screens LQL source (query.run "screens"), a run
 * from query.run, saving from screen.save and deleting from screen.delete:
 * what `libreticker screen ...` does. Choosing a screen runs it; Ctrl+Enter
 * runs the query as edited.
 */

#include <string.h>

#include "ticker-gtk.h"

typedef struct
{
	TickerContext *context;
	TickerTheme   *theme;
	GtkWidget     *root;
	GtkWidget     *list;
	AdwEntryRow   *name;
	AdwEntryRow   *description;
	GtkWidget     *query;
	GtkWidget     *result;
	GtkWidget     *status;
	GtkWidget     *spinner;
	GtkWidget     *delete;
	gboolean       builtin;
	gchar         *wanted;       /* the screen to choose once the list is in */
	guint          loading;
	GCancellable  *cancellable;
} ScreensPage;

static void run_screen(ScreensPage *page);
static void load_list(ScreensPage *page);

static void
screens_page_free(
	gpointer data
){
	ScreensPage *page = data;

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	g_clear_object(&page->context);
	g_clear_pointer(&page->theme, ticker_theme_unref);
	g_free(page->wanted);
	g_free(page);
}

static gchar *
query_text(
	ScreensPage *page
){
	GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->query));
	GtkTextIter start;
	GtkTextIter end;

	gtk_text_buffer_get_bounds(buffer, &start, &end);
	return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static void
show_result(
	ScreensPage *page,
	GtkWidget   *view
){
	GtkWidget *old;

	while ((old = gtk_widget_get_first_child(page->result)) != NULL)
		gtk_box_remove(GTK_BOX(page->result), old);
	gtk_widget_set_vexpand(view, TRUE);
	gtk_box_append(GTK_BOX(page->result), view);
}

static void
toast(
	ScreensPage *page,
	const gchar *message
){
	TickerGtkWindow *window = ticker_gtk_window_of(page->root);

	if (window != NULL)
		ticker_gtk_window_toast(window, message);
}

/* ---------------------------------------------------------------------------
 * Running
 * ------------------------------------------------------------------------- */

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	ScreensPage *page = g_object_get_data(G_OBJECT(root), "ticker-screens");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (page != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		page->loading--;
		gtk_widget_set_visible(page->spinner, page->loading > 0);
		if (answer == NULL) {
			GtkWidget *label = gtk_label_new(error->message);

			gtk_label_set_xalign(GTK_LABEL(label), 0);
			gtk_label_set_yalign(GTK_LABEL(label), 0);
			gtk_label_set_wrap(GTK_LABEL(label), TRUE);
			gtk_label_set_selectable(GTK_LABEL(label), TRUE);
			gtk_widget_add_css_class(label, "ticker-code");
			gtk_widget_add_css_class(label, "ticker-loss");
			show_result(page, label);
			gtk_label_set_text(GTK_LABEL(page->status), "failed");
		} else {
			LqlTable *table = ticker_command_result_get_table(answer);
			g_autofree gchar *count = g_strdup_printf("%u match%s", lql_table_get_n_rows(table),
				lql_table_get_n_rows(table) == 1 ? "" : "es");

			gtk_label_set_text(GTK_LABEL(page->status), count);
			if (lql_table_get_n_rows(table) == 0 && lql_table_get_chart(table) == NULL) {
				GtkWidget *empty = adw_status_page_new();

				adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "edit-find-symbolic");
				adw_status_page_set_title(ADW_STATUS_PAGE(empty), "Nothing matches");
				adw_status_page_set_description(ADW_STATUS_PAGE(empty),
					"Screens read tags: run \"libreticker tag classify\" (or classify from Lookup) for the "
					"symbols you follow, or loosen the filters.");
				show_result(page, empty);
			} else
				show_result(page, ticker_gtk_result_view_new(table, lql_table_get_chart(table) != NULL ?
					TICKER_WIDGET_KIND_CHART : TICKER_WIDGET_KIND_TABLE, NULL, page->theme));
		}
	} else if (page != NULL)
		page->loading--;
	g_object_unref(root);
}

static void
run_screen(
	ScreensPage *page
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *text = query_text(page);

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	page->cancellable = g_cancellable_new();
	request = ticker_command_request_new("query.run");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "query", text);
	page->loading++;
	gtk_widget_set_visible(page->spinner, TRUE);
	gtk_label_set_text(GTK_LABEL(page->status), "running…");
	ticker_context_invoke_async(page->context, request, page->cancellable, run_done, g_object_ref(page->root));
}

static void
on_run(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	run_screen(user_data);
}

static gboolean
on_run_shortcut(
	GtkWidget *widget,
	GVariant  *args,
	gpointer   user_data
){
	(void)widget;
	(void)args;
	run_screen(user_data);
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * The list
 * ------------------------------------------------------------------------- */

static void
on_row_selected(
	GtkListBox    *list,
	GtkListBoxRow *row,
	gpointer       user_data
){
	ScreensPage *page = user_data;
	const gchar *query;

	(void)list;
	if (row == NULL)
		return;
	query = g_object_get_data(G_OBJECT(row), "ticker-query");
	page->builtin = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "ticker-builtin"));
	gtk_editable_set_text(GTK_EDITABLE(page->name), g_object_get_data(G_OBJECT(row), "ticker-screen"));
	gtk_editable_set_text(GTK_EDITABLE(page->description),
		g_object_get_data(G_OBJECT(row), "ticker-description") != NULL ?
		g_object_get_data(G_OBJECT(row), "ticker-description") : "");
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->query)), query, -1);
	gtk_widget_set_visible(page->delete, !page->builtin);
	run_screen(page);
}

/* the text of a field of @row, or NULL */
static const gchar *
row_text(
	LqlRecord   *row,
	const gchar *field
){
	LqlValue *value = lql_record_get(row, field);

	return value != NULL && lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING ?
		lql_value_get_string(value) : NULL;
}

static void
list_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	ScreensPage *page = g_object_get_data(G_OBJECT(root), "ticker-screens");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	GtkListBoxRow *chosen = NULL;
	GtkWidget *child;
	LqlTable *table;
	guint i;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (page == NULL) {
		g_object_unref(root);
		return;
	}
	page->loading--;
	gtk_widget_set_visible(page->spinner, page->loading > 0);
	if (answer == NULL) {
		toast(page, error->message);
		g_object_unref(root);
		return;
	}
	while ((child = gtk_widget_get_first_child(page->list)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(page->list), child);
	table = ticker_command_result_get_table(answer);
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		LqlRecord *row = lql_table_get_row(table, i);
		const gchar *name = row_text(row, "screen");
		const gchar *description = row_text(row, "description");
		LqlValue *builtin = lql_record_get(row, "builtin");
		gboolean is_builtin = builtin != NULL && lql_value_get_boolean(builtin);
		GtkWidget *entry = adw_action_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(entry), name);
		if (description != NULL) {
			adw_action_row_set_subtitle(ADW_ACTION_ROW(entry), description);
			adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(entry), 2);
		}
		if (!is_builtin) {
			GtkWidget *tag = gtk_label_new("yours");

			gtk_widget_add_css_class(tag, "ticker-pill");
			gtk_widget_set_valign(tag, GTK_ALIGN_CENTER);
			adw_action_row_add_suffix(ADW_ACTION_ROW(entry), tag);
		}
		g_object_set_data_full(G_OBJECT(entry), "ticker-screen", g_strdup(name), g_free);
		g_object_set_data_full(G_OBJECT(entry), "ticker-description", g_strdup(description), g_free);
		g_object_set_data_full(G_OBJECT(entry), "ticker-query", g_strdup(row_text(row, "query")), g_free);
		g_object_set_data(G_OBJECT(entry), "ticker-builtin", GINT_TO_POINTER(is_builtin));
		gtk_list_box_append(GTK_LIST_BOX(page->list), entry);
		if (chosen == NULL || g_strcmp0(name, page->wanted) == 0)
			chosen = GTK_LIST_BOX_ROW(entry);
	}
	if (chosen != NULL)
		gtk_list_box_select_row(GTK_LIST_BOX(page->list), chosen);
	g_object_unref(root);
}

static void
load_list(
	ScreensPage *page
){
	g_autoptr(TickerCommandRequest) request = ticker_command_request_new("query.run");

	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "query", "screens");
	page->loading++;
	gtk_widget_set_visible(page->spinner, TRUE);
	ticker_context_invoke_async(page->context, request, NULL, list_done, g_object_ref(page->root));
}

/* ---------------------------------------------------------------------------
 * Saving and deleting
 * ------------------------------------------------------------------------- */

static void
changed_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	ScreensPage *page = g_object_get_data(G_OBJECT(root), "ticker-screens");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (page != NULL) {
		toast(page, answer != NULL ? ticker_command_result_get_text(answer) : error->message);
		if (answer != NULL)
			load_list(page);
	}
	g_object_unref(root);
}

static void
on_save(
	GtkButton *button,
	gpointer   user_data
){
	ScreensPage *page = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *text = query_text(page);
	const gchar *description = gtk_editable_get_text(GTK_EDITABLE(page->description));

	(void)button;
	g_free(page->wanted);
	page->wanted = g_strdup(gtk_editable_get_text(GTK_EDITABLE(page->name)));
	request = ticker_command_request_new("screen.save");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "screen", page->wanted);
	ticker_command_request_set_text(request, "query", text);
	if (*description != '\0')
		ticker_command_request_set_text(request, "description", description);
	ticker_context_invoke_async(page->context, request, NULL, changed_done, g_object_ref(page->root));
}

static void
on_delete_response(
	AdwAlertDialog *dialog,
	const gchar    *response,
	gpointer        user_data
){
	ScreensPage *page = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;

	(void)dialog;
	if (g_strcmp0(response, "delete") != 0)
		return;
	g_clear_pointer(&page->wanted, g_free);
	request = ticker_command_request_new("screen.delete");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "screen", gtk_editable_get_text(GTK_EDITABLE(page->name)));
	ticker_command_request_set_confirmed(request, TRUE);
	ticker_context_invoke_async(page->context, request, NULL, changed_done, g_object_ref(page->root));
}

static void
on_delete(
	GtkButton *button,
	gpointer   user_data
){
	ScreensPage *page = user_data;
	AdwDialog *dialog;

	(void)button;
	dialog = adw_alert_dialog_new("Delete this screen?", "A saved screen is gone once deleted; built-in ones stay.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
	g_signal_connect(dialog, "response", G_CALLBACK(on_delete_response), page);
	adw_dialog_present(dialog, page->root);
}

/* ---------------------------------------------------------------------------
 * The page
 * ------------------------------------------------------------------------- */

/**
 * ticker_gtk_screens_page_new:
 * @context: the context
 * @theme: (nullable): the theme for charts
 *
 * Returns: (transfer floating): the Screens page
 */
GtkWidget *
ticker_gtk_screens_page_new(
	TickerContext *context,
	TickerTheme   *theme
){
	ScreensPage *page;
	GtkWidget *columns;
	GtkWidget *left;
	GtkWidget *right;
	GtkWidget *scrolled;
	GtkWidget *form;
	GtkWidget *bar;
	GtkWidget *button;
	GtkWidget *card;
	GtkShortcutController *shortcuts;
	GtkWidget *label;

	page = g_new0(ScreensPage, 1);
	page->context = g_object_ref(context);
	page->theme = theme != NULL ? ticker_theme_ref(theme) : NULL;
	page->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(page->root, 22);
	gtk_widget_set_margin_end(page->root, 22);
	gtk_widget_set_margin_top(page->root, 18);
	gtk_widget_set_margin_bottom(page->root, 22);
	g_object_set_data_full(G_OBJECT(page->root), "ticker-screens", page, screens_page_free);

	label = gtk_label_new("Screens");
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "ticker-page-title");
	gtk_box_append(GTK_BOX(page->root), label);
	label = gtk_label_new("Saved LQL queries that find securities. Market sources choose their symbols with "
		"tag:, watchlist:, portfolio: and held: TRUE; change a query, run it with Ctrl+Enter, save it as yours.");
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_widget_add_css_class(label, "ticker-page-subtitle");
	gtk_box_append(GTK_BOX(page->root), label);

	columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_widget_set_vexpand(columns, TRUE);
	gtk_box_append(GTK_BOX(page->root), columns);

	/* the screens */
	left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_size_request(left, 300, -1);
	page->list = gtk_list_box_new();
	gtk_widget_add_css_class(page->list, "boxed-list");
	g_signal_connect(page->list, "row-selected", G_CALLBACK(on_row_selected), page);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), page->list);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(left), scrolled);
	gtk_box_append(GTK_BOX(columns), left);

	/* the chosen one */
	right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_hexpand(right, TRUE);
	form = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(form), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(form, "boxed-list");
	page->name = ADW_ENTRY_ROW(adw_entry_row_new());
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(page->name), "Name");
	gtk_list_box_append(GTK_LIST_BOX(form), GTK_WIDGET(page->name));
	page->description = ADW_ENTRY_ROW(adw_entry_row_new());
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(page->description), "Description");
	gtk_list_box_append(GTK_LIST_BOX(form), GTK_WIDGET(page->description));
	gtk_box_append(GTK_BOX(right), form);
	page->query = gtk_text_view_new();
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(page->query), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(page->query), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(page->query), 8);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(page->query), 8);
	gtk_widget_add_css_class(page->query, "ticker-code");
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), page->query);
	gtk_widget_set_size_request(scrolled, -1, 130);
	gtk_widget_add_css_class(scrolled, "ticker-card");
	gtk_box_append(GTK_BOX(right), scrolled);

	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	button = gtk_button_new_with_label("Run");
	gtk_widget_add_css_class(button, "pill");
	gtk_widget_add_css_class(button, "suggested-action");
	g_signal_connect(button, "clicked", G_CALLBACK(on_run), page);
	gtk_box_append(GTK_BOX(bar), button);
	button = gtk_button_new_with_label("Save");
	gtk_widget_add_css_class(button, "pill");
	g_signal_connect(button, "clicked", G_CALLBACK(on_save), page);
	gtk_box_append(GTK_BOX(bar), button);
	page->delete = gtk_button_new_with_label("Delete");
	gtk_widget_add_css_class(page->delete, "pill");
	gtk_widget_add_css_class(page->delete, "destructive-action");
	gtk_widget_set_visible(page->delete, FALSE);
	g_signal_connect(page->delete, "clicked", G_CALLBACK(on_delete), page);
	gtk_box_append(GTK_BOX(bar), page->delete);
	page->spinner = adw_spinner_new();
	gtk_widget_set_visible(page->spinner, FALSE);
	gtk_box_append(GTK_BOX(bar), page->spinner);
	page->status = gtk_label_new("");
	gtk_widget_add_css_class(page->status, "dim-label");
	gtk_box_append(GTK_BOX(bar), page->status);
	gtk_box_append(GTK_BOX(right), bar);

	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(card, "ticker-card");
	gtk_widget_set_vexpand(card, TRUE);
	page->result = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(page->result, TRUE);
	gtk_box_append(GTK_BOX(card), page->result);
	gtk_box_append(GTK_BOX(right), card);
	gtk_box_append(GTK_BOX(columns), right);

	shortcuts = GTK_SHORTCUT_CONTROLLER(gtk_shortcut_controller_new());
	gtk_shortcut_controller_add_shortcut(shortcuts, gtk_shortcut_new(
		gtk_shortcut_trigger_parse_string("<Control>Return"),
		gtk_callback_action_new(on_run_shortcut, page, NULL)));
	gtk_widget_add_controller(page->root, GTK_EVENT_CONTROLLER(shortcuts));

	load_list(page);
	return page->root;
}

/**
 * ticker_gtk_screens_page_open:
 * @root: the Screens page
 * @screen: the screen to choose
 *
 * Chooses a screen and runs it (once the list is in, if it is loading).
 */
void
ticker_gtk_screens_page_open(
	GtkWidget   *root,
	const gchar *screen
){
	ScreensPage *page = g_object_get_data(G_OBJECT(root), "ticker-screens");
	GtkListBoxRow *row;
	gint i;

	g_return_if_fail(page != NULL);

	g_free(page->wanted);
	page->wanted = g_strdup(screen);
	for (i = 0; (row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(page->list), i)) != NULL; i++)
		if (g_strcmp0(g_object_get_data(G_OBJECT(row), "ticker-screen"), screen) == 0)
			gtk_list_box_select_row(GTK_LIST_BOX(page->list), row);
}

/**
 * ticker_gtk_screens_page_is_busy:
 * @root: the Screens page
 *
 * Returns: whether the list or a screen is still loading
 */
gboolean
ticker_gtk_screens_page_is_busy(
	GtkWidget *root
){
	ScreensPage *page = g_object_get_data(G_OBJECT(root), "ticker-screens");

	return page != NULL && page->loading > 0;
}
