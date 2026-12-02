/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-editor.c - the widget editor and the dashboard editor.
 *
 * The widget editor is a form beside a live preview: id, title,
 * description, kind, size, parameters, formats and the LQL query. Preview
 * (Ctrl+Enter) runs the query with the parameters through query.run and
 * shows the result as the widget would; Save runs widget.save with every
 * field (--fresh), exactly what `libreticker widget save` does. A
 * built-in widget is never changed: editing one edits a copy under a new
 * id.
 *
 * The dashboard editor orders widgets, names the dashboard and its
 * parameters, and saves with dashboard.save.
 *
 * Parameters and formats are typed as NAME=VALUE pairs separated by ';'
 * ("symbols=O,MAIN; range=-1y"), since a value may hold commas.
 */

#include <string.h>

#include "ticker-gtk.h"

/* ---------------------------------------------------------------------------
 * Shared
 * ------------------------------------------------------------------------- */

/* "a=1; b=2" as { "a=1", "b=2" }, blanks dropped */
static GStrv
split_pairs(
	const gchar *text
){
	g_auto(GStrv) parts = g_strsplit(text != NULL ? text : "", ";", -1);
	GStrvBuilder *builder = g_strv_builder_new();
	GStrv pairs;
	guint i;

	for (i = 0; parts[i] != NULL; i++) {
		g_strstrip(parts[i]);
		if (*parts[i] != '\0')
			g_strv_builder_add(builder, parts[i]);
	}
	pairs = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return pairs;
}

/* a record as "a=1; b=2"; lists comma-separated */
static gchar *
join_pairs(
	LqlRecord *record
){
	GString *text = g_string_new(NULL);
	guint i;

	for (i = 0; record != NULL && i < lql_record_get_n_fields(record); i++) {
		LqlValue *value = lql_record_get_field_value(record, i);
		g_autofree gchar *shown = NULL;

		if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
			GPtrArray *items = lql_value_get_array(value);
			GString *list = g_string_new(NULL);
			guint j;

			for (j = 0; j < items->len; j++) {
				g_autofree gchar *item = lql_value_to_string(g_ptr_array_index(items, j));

				g_string_append_printf(list, "%s%s", j > 0 ? "," : "", item);
			}
			/* one element stays a list */
			shown = items->len == 1 ? g_strdup_printf("[%s]", list->str) : g_strdup(list->str);
			g_string_free(list, TRUE);
		} else
			shown = lql_value_to_string(value);
		g_string_append_printf(text, "%s%s=%s", i > 0 ? "; " : "", lql_record_get_field_name(record, i), shown);
	}
	return g_string_free(text, FALSE);
}

static AdwEntryRow *
entry_row(
	GtkWidget   *list,
	const gchar *title,
	const gchar *text
){
	GtkWidget *row = adw_entry_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	gtk_editable_set_text(GTK_EDITABLE(row), text != NULL ? text : "");
	gtk_list_box_append(GTK_LIST_BOX(list), row);
	return ADW_ENTRY_ROW(row);
}

static GtkWidget *
boxed_list(
	void
){
	GtkWidget *list = gtk_list_box_new();

	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	return list;
}

static GtkWidget *
heading(
	GtkWidget   *box,
	const gchar *title,
	const gchar *subtitle
){
	GtkWidget *label = gtk_label_new(title);

	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "ticker-page-title");
	gtk_box_append(GTK_BOX(box), label);
	label = gtk_label_new(subtitle);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_widget_add_css_class(label, "ticker-page-subtitle");
	gtk_box_append(GTK_BOX(box), label);
	return label;
}

static void
toast(
	GtkWidget   *widget,
	const gchar *message
){
	TickerGtkWindow *window = ticker_gtk_window_of(widget);

	if (window != NULL)
		ticker_gtk_window_toast(window, message);
}

static const gchar * const kinds[] = { "chart", "table", "stat", "text", NULL };

/* ---------------------------------------------------------------------------
 * The widget editor
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerContext *context;
	TickerTheme   *theme;
	gchar         *from;       /* the widget it started from, or NULL */
	gboolean       own;        /* editing one of the person's widgets */
	GtkWidget     *root;
	AdwEntryRow   *id;
	AdwEntryRow   *title;
	AdwEntryRow   *description;
	GtkWidget     *kind;
	GtkWidget     *width;
	GtkWidget     *height;
	AdwEntryRow   *params;
	AdwEntryRow   *formats;
	GtkWidget     *query;
	GtkWidget     *preview;
	GtkWidget     *status;
	GtkWidget     *spinner;
	GtkWidget     *delete;
	GCancellable  *cancellable;
} WidgetEditor;

static void
widget_editor_free(
	gpointer data
){
	WidgetEditor *editor = data;

	if (editor->cancellable != NULL)
		g_cancellable_cancel(editor->cancellable);
	g_clear_object(&editor->cancellable);
	g_clear_object(&editor->context);
	g_clear_pointer(&editor->theme, ticker_theme_unref);
	g_free(editor->from);
	g_free(editor);
}

static gchar *
query_text(
	WidgetEditor *editor
){
	GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor->query));
	GtkTextIter start;
	GtkTextIter end;

	gtk_text_buffer_get_bounds(buffer, &start, &end);
	return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static TickerWidgetKind
chosen_kind(
	WidgetEditor *editor
){
	return (TickerWidgetKind)adw_combo_row_get_selected(ADW_COMBO_ROW(editor->kind));
}

/* the widget as the form describes it, for the preview's formats */
static TickerWidget *
form_widget(
	WidgetEditor *editor
){
	g_autofree gchar *query = query_text(editor);
	g_auto(GStrv) formats = split_pairs(gtk_editable_get_text(GTK_EDITABLE(editor->formats)));
	TickerWidget *widget;
	guint i;

	widget = ticker_widget_new(gtk_editable_get_text(GTK_EDITABLE(editor->id)), chosen_kind(editor), query);
	for (i = 0; formats[i] != NULL; i++) {
		gchar *equals = strchr(formats[i], '=');

		if (equals != NULL) {
			*equals = '\0';
			lql_record_take(widget->formats, g_strstrip(formats[i]), lql_value_new_string(g_strstrip(equals + 1)));
		}
	}
	return widget;
}

static void
set_preview(
	WidgetEditor *editor,
	GtkWidget    *view
){
	GtkWidget *old;

	while ((old = gtk_widget_get_first_child(editor->preview)) != NULL)
		gtk_box_remove(GTK_BOX(editor->preview), old);
	gtk_widget_set_vexpand(view, TRUE);
	gtk_box_append(GTK_BOX(editor->preview), view);
}

static void
show_failure(
	WidgetEditor *editor,
	const gchar  *message
){
	GtkWidget *label = gtk_label_new(message);

	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_yalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_widget_add_css_class(label, "ticker-code");
	gtk_widget_add_css_class(label, "ticker-loss");
	set_preview(editor, label);
}

static void
preview_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	WidgetEditor *editor = g_object_get_data(G_OBJECT(root), "ticker-editor");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) || editor == NULL) {
		g_object_unref(root);
		return;
	}
	gtk_widget_set_visible(editor->spinner, FALSE);
	if (answer == NULL) {
		show_failure(editor, error->message);
		gtk_label_set_text(GTK_LABEL(editor->status), "the query failed");
	} else {
		g_autoptr(TickerWidget) widget = form_widget(editor);
		LqlTable *table = ticker_command_result_get_table(answer);
		g_autofree gchar *count = g_strdup_printf("%u rows", lql_table_get_n_rows(table));

		if (widget->kind == TICKER_WIDGET_KIND_CHART && lql_table_get_chart(table) == NULL) {
			show_failure(editor, "A chart widget's query ends in a chart stage, e.g.\n| chart line, x: date, y: close");
			gtk_label_set_text(GTK_LABEL(editor->status), count);
		} else {
			set_preview(editor, ticker_gtk_result_view_new(table, widget->kind, widget, editor->theme));
			gtk_label_set_text(GTK_LABEL(editor->status), count);
		}
	}
	g_object_unref(root);
}

static void
preview(
	WidgetEditor *editor
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *query = query_text(editor);
	g_auto(GStrv) params = split_pairs(gtk_editable_get_text(GTK_EDITABLE(editor->params)));

	if (editor->cancellable != NULL)
		g_cancellable_cancel(editor->cancellable);
	g_clear_object(&editor->cancellable);
	editor->cancellable = g_cancellable_new();
	request = ticker_command_request_new("query.run");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "query", query);
	ticker_command_request_set_strv(request, "param", (const gchar * const *)params);
	gtk_widget_set_visible(editor->spinner, TRUE);
	gtk_label_set_text(GTK_LABEL(editor->status), "running…");
	ticker_context_invoke_async(editor->context, request, editor->cancellable, preview_done,
		g_object_ref(editor->root));
}

static void
on_preview(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	preview(user_data);
}

static gboolean
on_preview_shortcut(
	GtkWidget *widget,
	GVariant  *args,
	gpointer   user_data
){
	(void)widget;
	(void)args;
	preview(user_data);
	return TRUE;
}

static void
save_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	WidgetEditor *editor = g_object_get_data(G_OBJECT(root), "ticker-editor");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (editor != NULL) {
		if (answer == NULL)
			toast(root, error->message);
		else {
			g_autofree gchar *message = g_strdup_printf("Saved %s",
				gtk_editable_get_text(GTK_EDITABLE(editor->id)));

			/* from now on it is the person's own: saving again replaces it */
			editor->own = TRUE;
			g_free(editor->from);
			editor->from = g_strdup(gtk_editable_get_text(GTK_EDITABLE(editor->id)));
			gtk_widget_set_visible(editor->delete, TRUE);
			toast(root, message);
		}
	}
	g_object_unref(root);
}

static void
on_save(
	GtkButton *button,
	gpointer   user_data
){
	WidgetEditor *editor = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *query = query_text(editor);
	g_autofree gchar *size = NULL;
	g_auto(GStrv) params = split_pairs(gtk_editable_get_text(GTK_EDITABLE(editor->params)));
	g_auto(GStrv) formats = split_pairs(gtk_editable_get_text(GTK_EDITABLE(editor->formats)));
	const gchar *title = gtk_editable_get_text(GTK_EDITABLE(editor->title));

	(void)button;
	size = g_strdup_printf("%dx%d", (gint)adw_spin_row_get_value(ADW_SPIN_ROW(editor->width)),
		(gint)adw_spin_row_get_value(ADW_SPIN_ROW(editor->height)));
	request = ticker_command_request_new("widget.save");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "widget", gtk_editable_get_text(GTK_EDITABLE(editor->id)));
	ticker_command_request_set_boolean(request, "fresh", TRUE);
	if (editor->from != NULL)
		ticker_command_request_set_text(request, "from", editor->from);
	if (*title != '\0')
		ticker_command_request_set_text(request, "title", title);
	ticker_command_request_set_text(request, "description",
		gtk_editable_get_text(GTK_EDITABLE(editor->description)));
	ticker_command_request_set_text(request, "kind", kinds[chosen_kind(editor)]);
	ticker_command_request_set_text(request, "size", size);
	ticker_command_request_set_text(request, "query", query);
	ticker_command_request_set_strv(request, "param", (const gchar * const *)params);
	ticker_command_request_set_strv(request, "format", (const gchar * const *)formats);
	ticker_context_invoke_async(editor->context, request, NULL, save_done, g_object_ref(editor->root));
}

static void
delete_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerGtkWindow *window = ticker_gtk_window_of(root);

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (window != NULL) {
		ticker_gtk_window_toast(window, answer != NULL ? ticker_command_result_get_text(answer) : error->message);
		if (answer != NULL)
			ticker_gtk_window_show_page(window, "widgets");
	}
	g_object_unref(root);
}

static void
on_delete_response(
	AdwAlertDialog *dialog,
	const gchar    *response,
	gpointer        user_data
){
	WidgetEditor *editor = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;

	(void)dialog;
	if (g_strcmp0(response, "delete") != 0)
		return;
	request = ticker_command_request_new("widget.delete");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "widget", editor->from);
	ticker_command_request_set_confirmed(request, TRUE);
	ticker_context_invoke_async(editor->context, request, NULL, delete_done, g_object_ref(editor->root));
}

static void
on_delete(
	GtkButton *button,
	gpointer   user_data
){
	WidgetEditor *editor = user_data;
	g_autofree gchar *body = NULL;
	AdwDialog *dialog;

	(void)button;
	body = g_strdup_printf("Its file is set aside (renamed to %s.yaml.deleted), so it can be brought back.",
		editor->from);
	dialog = adw_alert_dialog_new("Delete this widget?", body);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
	g_signal_connect(dialog, "response", G_CALLBACK(on_delete_response), editor);
	adw_dialog_present(dialog, editor->root);
}

/**
 * ticker_gtk_widget_editor_new:
 * @context: the context
 * @theme: (nullable): the theme for the preview
 * @base: (nullable): the widget to start from
 * @id: the id to save under (a built-in @base is saved as a copy)
 *
 * Returns: (transfer floating): the widget editor page
 */
GtkWidget *
ticker_gtk_widget_editor_new(
	TickerContext *context,
	TickerTheme   *theme,
	TickerWidget  *base,
	const gchar   *id
){
	WidgetEditor *editor;
	g_autoptr(GtkStringList) kind_names = NULL;
	g_autofree gchar *params = NULL;
	g_autofree gchar *formats = NULL;
	GtkWidget *columns;
	GtkWidget *form;
	GtkWidget *list;
	GtkWidget *label;
	GtkWidget *scrolled;
	GtkWidget *bar;
	GtkWidget *button;
	GtkWidget *side;
	GtkWidget *card;
	GtkShortcutController *shortcuts;

	editor = g_new0(WidgetEditor, 1);
	editor->context = g_object_ref(context);
	editor->theme = theme != NULL ? ticker_theme_ref(theme) : NULL;
	editor->own = base != NULL && !base->builtin && g_strcmp0(base->id, id) == 0;
	editor->from = base != NULL ? g_strdup(base->id) : NULL;

	editor->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(editor->root, 22);
	gtk_widget_set_margin_end(editor->root, 22);
	gtk_widget_set_margin_top(editor->root, 18);
	gtk_widget_set_margin_bottom(editor->root, 22);
	g_object_set_data_full(G_OBJECT(editor->root), "ticker-editor", editor, widget_editor_free);
	heading(editor->root, editor->own ? "Edit widget" : base != NULL ? "Edit a copy" : "New widget",
		base != NULL && base->builtin ?
		"A built-in widget is never changed: this is your copy, saved under its own id in "
		"~/.config/libreticker/widgets. Preview with Ctrl+Enter." :
		"Your widget, saved in ~/.config/libreticker/widgets. Preview with Ctrl+Enter.");

	columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_widget_set_vexpand(columns, TRUE);
	gtk_box_append(GTK_BOX(editor->root), columns);

	/* the form */
	form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_size_request(form, 380, -1);
	list = boxed_list();
	editor->id = entry_row(list, "Id (dotted, e.g. my.income)", id);
	editor->title = entry_row(list, "Title", base != NULL ? base->title : NULL);
	editor->description = entry_row(list, "Description", base != NULL ? base->description : NULL);
	kind_names = gtk_string_list_new(kinds);
	editor->kind = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->kind), "Kind");
	adw_combo_row_set_model(ADW_COMBO_ROW(editor->kind), G_LIST_MODEL(kind_names));
	adw_combo_row_set_selected(ADW_COMBO_ROW(editor->kind), base != NULL ? (guint)base->kind :
		TICKER_WIDGET_KIND_TABLE);
	gtk_list_box_append(GTK_LIST_BOX(list), editor->kind);
	editor->width = adw_spin_row_new_with_range(1, 4, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->width), "Columns");
	adw_spin_row_set_value(ADW_SPIN_ROW(editor->width), base != NULL ? base->width : 2);
	gtk_list_box_append(GTK_LIST_BOX(list), editor->width);
	editor->height = adw_spin_row_new_with_range(1, 4, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->height), "Rows");
	adw_spin_row_set_value(ADW_SPIN_ROW(editor->height), base != NULL ? base->height : 2);
	gtk_list_box_append(GTK_LIST_BOX(list), editor->height);
	params = base != NULL ? join_pairs(base->params) : NULL;
	editor->params = entry_row(list, "Parameters (name=default; ...)", params);
	formats = base != NULL ? join_pairs(base->formats) : NULL;
	editor->formats = entry_row(list, "Formats (field=money|percent|ratio|...; ...)", formats);
	gtk_box_append(GTK_BOX(form), list);

	label = gtk_label_new("Query");
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "heading");
	gtk_box_append(GTK_BOX(form), label);
	editor->query = gtk_text_view_new();
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor->query), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor->query), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(editor->query), 8);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(editor->query), 8);
	gtk_widget_add_css_class(editor->query, "ticker-code");
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor->query)),
		base != NULL ? base->query : "quotes \"SCHD\", \"O\"\n| fields symbol, price, change_pct\n", -1);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), editor->query);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_widget_set_size_request(scrolled, -1, 160);
	gtk_widget_add_css_class(scrolled, "ticker-card");
	gtk_box_append(GTK_BOX(form), scrolled);

	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	button = gtk_button_new_with_label("Preview");
	gtk_widget_add_css_class(button, "pill");
	g_signal_connect(button, "clicked", G_CALLBACK(on_preview), editor);
	gtk_box_append(GTK_BOX(bar), button);
	button = gtk_button_new_with_label("Save");
	gtk_widget_add_css_class(button, "pill");
	gtk_widget_add_css_class(button, "suggested-action");
	g_signal_connect(button, "clicked", G_CALLBACK(on_save), editor);
	gtk_box_append(GTK_BOX(bar), button);
	editor->delete = gtk_button_new_with_label("Delete");
	gtk_widget_add_css_class(editor->delete, "pill");
	gtk_widget_add_css_class(editor->delete, "destructive-action");
	gtk_widget_set_visible(editor->delete, editor->own);
	g_signal_connect(editor->delete, "clicked", G_CALLBACK(on_delete), editor);
	gtk_box_append(GTK_BOX(bar), editor->delete);
	gtk_box_append(GTK_BOX(form), bar);
	/* the form scrolls: the window may be shorter than it */
	{
		GtkWidget *scroller = gtk_scrolled_window_new();

		gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
		gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), TRUE);
		gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), form);
		gtk_box_append(GTK_BOX(columns), scroller);
	}

	/* the preview */
	side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_hexpand(side, TRUE);
	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	label = gtk_label_new("Preview");
	gtk_widget_add_css_class(label, "heading");
	gtk_box_append(GTK_BOX(bar), label);
	editor->spinner = adw_spinner_new();
	gtk_widget_set_visible(editor->spinner, FALSE);
	gtk_box_append(GTK_BOX(bar), editor->spinner);
	editor->status = gtk_label_new("");
	gtk_widget_add_css_class(editor->status, "dim-label");
	gtk_box_append(GTK_BOX(bar), editor->status);
	gtk_box_append(GTK_BOX(side), bar);
	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(card, "ticker-card");
	gtk_widget_set_vexpand(card, TRUE);
	editor->preview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(editor->preview, TRUE);
	gtk_box_append(GTK_BOX(card), editor->preview);
	gtk_box_append(GTK_BOX(side), card);
	gtk_box_append(GTK_BOX(columns), side);

	shortcuts = GTK_SHORTCUT_CONTROLLER(gtk_shortcut_controller_new());
	gtk_shortcut_controller_add_shortcut(shortcuts, gtk_shortcut_new(
		gtk_shortcut_trigger_parse_string("<Control>Return"),
		gtk_callback_action_new(on_preview_shortcut, editor, NULL)));
	gtk_widget_add_controller(editor->root, GTK_EVENT_CONTROLLER(shortcuts));

	preview(editor);
	return editor->root;
}

/**
 * ticker_gtk_widget_editor_is_busy:
 * @page: a widget editor page
 *
 * Returns: whether its preview is still running
 */
gboolean
ticker_gtk_widget_editor_is_busy(
	GtkWidget *page
){
	WidgetEditor *editor = g_object_get_data(G_OBJECT(page), "ticker-editor");

	return editor != NULL && gtk_widget_get_visible(editor->spinner);
}

/* ---------------------------------------------------------------------------
 * The dashboard editor
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerContext *context;
	gchar         *from;       /* the dashboard it started from, or NULL */
	gboolean       own;
	GtkWidget     *root;
	AdwEntryRow   *id;
	AdwEntryRow   *title;
	AdwEntryRow   *description;
	AdwEntryRow   *icon;
	AdwEntryRow   *params;
	GtkWidget     *items;      /* GtkListBox of widget rows */
	GtkWidget     *add;        /* AdwComboRow of every widget */
	GtkStringList *widget_ids;
	GtkWidget     *delete;
} DashboardEditor;

static void
dashboard_editor_free(
	gpointer data
){
	DashboardEditor *editor = data;

	g_clear_object(&editor->context);
	g_clear_object(&editor->widget_ids);
	g_free(editor->from);
	g_free(editor);
}

static void add_item(DashboardEditor *editor, const gchar *widget_id);

/* moves @row by @step places (-1 up, +1 down) */
static void
move_row(
	GtkWidget *row,
	gint       step
){
	GtkListBox *list = GTK_LIST_BOX(gtk_widget_get_parent(row));
	gint index = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row));
	gint target = index + step;

	if (target < 0 || gtk_list_box_get_row_at_index(list, target) == NULL)
		return;
	g_object_ref(row);
	gtk_list_box_remove(list, row);
	gtk_list_box_insert(list, row, target);
	g_object_unref(row);
}

static void
on_item_up(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	move_row(user_data, -1);
}

static void
on_item_down(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	move_row(user_data, 1);
}

static void
on_item_remove(
	GtkButton *button,
	gpointer   user_data
){
	GtkWidget *row = user_data;

	(void)button;
	gtk_list_box_remove(GTK_LIST_BOX(gtk_widget_get_parent(row)), row);
}

static GtkWidget *
icon_button(
	const gchar *icon,
	const gchar *tooltip,
	GCallback    callback,
	gpointer     data
){
	GtkWidget *button = gtk_button_new_from_icon_name(icon);

	gtk_widget_set_tooltip_text(button, tooltip);
	gtk_widget_add_css_class(button, "flat");
	gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
	g_signal_connect(button, "clicked", callback, data);
	return button;
}

static void
add_item(
	DashboardEditor *editor,
	const gchar     *widget_id
){
	g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(editor->context, widget_id);
	GtkWidget *row = adw_action_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), widget != NULL ? widget->title : widget_id);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), widget_id);
	g_object_set_data_full(G_OBJECT(row), "ticker-widget", g_strdup(widget_id), g_free);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), icon_button("go-up-symbolic", "Move up",
		G_CALLBACK(on_item_up), row));
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), icon_button("go-down-symbolic", "Move down",
		G_CALLBACK(on_item_down), row));
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), icon_button("list-remove-symbolic", "Take it off",
		G_CALLBACK(on_item_remove), row));
	gtk_list_box_append(GTK_LIST_BOX(editor->items), row);
}

static void
on_add_item(
	GtkButton *button,
	gpointer   user_data
){
	DashboardEditor *editor = user_data;
	guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(editor->add));

	(void)button;
	if (selected == GTK_INVALID_LIST_POSITION)
		return;
	add_item(editor, gtk_string_list_get_string(editor->widget_ids, selected));
}

static void
dashboard_saved(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	DashboardEditor *editor = g_object_get_data(G_OBJECT(root), "ticker-dashboard-editor");
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerGtkWindow *window = ticker_gtk_window_of(root);

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (editor != NULL && window != NULL) {
		if (answer == NULL)
			ticker_gtk_window_toast(window, error->message);
		else {
			g_autofree gchar *page = g_strdup_printf("dashboard:%s",
				gtk_editable_get_text(GTK_EDITABLE(editor->id)));

			ticker_gtk_window_toast(window, "Dashboard saved");
			ticker_gtk_window_show_page(window, page);
		}
	}
	g_object_unref(root);
}

static void
on_save_dashboard(
	GtkButton *button,
	gpointer   user_data
){
	DashboardEditor *editor = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	g_auto(GStrv) widgets = NULL;
	g_auto(GStrv) params = split_pairs(gtk_editable_get_text(GTK_EDITABLE(editor->params)));
	GtkListBoxRow *row;
	const gchar *title = gtk_editable_get_text(GTK_EDITABLE(editor->title));
	const gchar *icon = gtk_editable_get_text(GTK_EDITABLE(editor->icon));
	gint i;

	(void)button;
	for (i = 0; (row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(editor->items), i)) != NULL; i++)
		g_strv_builder_add(builder, g_object_get_data(G_OBJECT(row), "ticker-widget"));
	widgets = g_strv_builder_end(builder);
	request = ticker_command_request_new("dashboard.save");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "dashboard", gtk_editable_get_text(GTK_EDITABLE(editor->id)));
	ticker_command_request_set_boolean(request, "fresh", TRUE);
	if (*title != '\0')
		ticker_command_request_set_text(request, "title", title);
	ticker_command_request_set_text(request, "description",
		gtk_editable_get_text(GTK_EDITABLE(editor->description)));
	ticker_command_request_set_text(request, "icon", icon);
	ticker_command_request_set_strv(request, "widget", (const gchar * const *)widgets);
	ticker_command_request_set_strv(request, "param", (const gchar * const *)params);
	ticker_context_invoke_async(editor->context, request, NULL, dashboard_saved, g_object_ref(editor->root));
}

static void
dashboard_deleted(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerGtkWindow *window = ticker_gtk_window_of(root);

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (window != NULL) {
		ticker_gtk_window_toast(window, answer != NULL ? ticker_command_result_get_text(answer) : error->message);
		if (answer != NULL)
			ticker_gtk_window_show_page(window, "widgets");
	}
	g_object_unref(root);
}

static void
on_delete_dashboard_response(
	AdwAlertDialog *dialog,
	const gchar    *response,
	gpointer        user_data
){
	DashboardEditor *editor = user_data;
	g_autoptr(TickerCommandRequest) request = NULL;

	(void)dialog;
	if (g_strcmp0(response, "delete") != 0)
		return;
	request = ticker_command_request_new("dashboard.delete");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "dashboard", editor->from);
	ticker_command_request_set_confirmed(request, TRUE);
	ticker_context_invoke_async(editor->context, request, NULL, dashboard_deleted, g_object_ref(editor->root));
}

static void
on_delete_dashboard(
	GtkButton *button,
	gpointer   user_data
){
	DashboardEditor *editor = user_data;
	AdwDialog *dialog;

	(void)button;
	dialog = adw_alert_dialog_new("Delete this dashboard?",
		"Its file is set aside (renamed to .yaml.deleted), so it can be brought back. Its widgets stay.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
	g_signal_connect(dialog, "response", G_CALLBACK(on_delete_dashboard_response), editor);
	adw_dialog_present(dialog, editor->root);
}

/**
 * ticker_gtk_dashboard_editor_new:
 * @context: the context
 * @base: (nullable): the dashboard to start from
 * @id: the id to save under (a built-in @base is saved as a copy)
 *
 * Returns: (transfer floating): the dashboard editor page
 */
GtkWidget *
ticker_gtk_dashboard_editor_new(
	TickerContext   *context,
	TickerDashboard *base,
	const gchar     *id
){
	DashboardEditor *editor;
	g_autoptr(GPtrArray) widgets = NULL;
	g_autofree gchar *params = NULL;
	GtkWidget *scrolled;
	GtkWidget *content;
	GtkWidget *list;
	GtkWidget *label;
	GtkWidget *bar;
	GtkWidget *button;
	guint i;

	editor = g_new0(DashboardEditor, 1);
	editor->context = g_object_ref(context);
	editor->own = base != NULL && !base->builtin && g_strcmp0(base->id, id) == 0;
	editor->from = base != NULL ? g_strdup(base->id) : NULL;

	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	editor->root = scrolled;
	g_object_set_data_full(G_OBJECT(editor->root), "ticker-dashboard-editor", editor, dashboard_editor_free);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(content, 22);
	gtk_widget_set_margin_end(content, 22);
	gtk_widget_set_margin_top(content, 18);
	gtk_widget_set_margin_bottom(content, 22);
	gtk_widget_set_size_request(content, 560, -1);
	gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), content);
	heading(content, editor->own ? "Edit dashboard" : base != NULL ? "Edit a copy" : "New dashboard",
		"Its widgets in reading order and the parameters they share, saved in "
		"~/.config/libreticker/dashboards. A built-in dashboard is never changed: this saves your copy.");

	list = boxed_list();
	editor->id = entry_row(list, "Id (lower-case, e.g. my-income)", id);
	editor->title = entry_row(list, "Title", base != NULL ? base->title : NULL);
	editor->description = entry_row(list, "Description", base != NULL ? base->description : NULL);
	editor->icon = entry_row(list, "Icon (a symbolic icon name)", base != NULL && base->icon != NULL ? base->icon :
		"view-grid-symbolic");
	params = base != NULL ? join_pairs(base->params) : NULL;
	editor->params = entry_row(list, "Parameters (name=default; ...)", params);
	gtk_box_append(GTK_BOX(content), list);

	label = gtk_label_new("Widgets");
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "heading");
	gtk_widget_set_margin_top(label, 8);
	gtk_box_append(GTK_BOX(content), label);
	editor->items = boxed_list();
	gtk_box_append(GTK_BOX(content), editor->items);
	for (i = 0; base != NULL && i < base->items->len; i++)
		add_item(editor, ((TickerDashboardItem *)g_ptr_array_index(base->items, i))->widget);

	/* every widget, to add */
	editor->widget_ids = gtk_string_list_new(NULL);
	widgets = ticker_context_list_widgets(context);
	for (i = 0; i < widgets->len; i++)
		gtk_string_list_append(editor->widget_ids, ((TickerWidget *)g_ptr_array_index(widgets, i))->id);
	list = boxed_list();
	editor->add = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->add), "Add a widget");
	adw_combo_row_set_model(ADW_COMBO_ROW(editor->add), G_LIST_MODEL(editor->widget_ids));
	adw_combo_row_set_enable_search(ADW_COMBO_ROW(editor->add), TRUE);
	adw_action_row_add_suffix(ADW_ACTION_ROW(editor->add), icon_button("list-add-symbolic", "Add it",
		G_CALLBACK(on_add_item), editor));
	gtk_list_box_append(GTK_LIST_BOX(list), editor->add);
	gtk_box_append(GTK_BOX(content), list);

	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_margin_top(bar, 8);
	button = gtk_button_new_with_label("Save");
	gtk_widget_add_css_class(button, "pill");
	gtk_widget_add_css_class(button, "suggested-action");
	g_signal_connect(button, "clicked", G_CALLBACK(on_save_dashboard), editor);
	gtk_box_append(GTK_BOX(bar), button);
	editor->delete = gtk_button_new_with_label("Delete");
	gtk_widget_add_css_class(editor->delete, "pill");
	gtk_widget_add_css_class(editor->delete, "destructive-action");
	gtk_widget_set_visible(editor->delete, editor->own);
	g_signal_connect(editor->delete, "clicked", G_CALLBACK(on_delete_dashboard), editor);
	gtk_box_append(GTK_BOX(bar), editor->delete);
	gtk_box_append(GTK_BOX(content), bar);
	return editor->root;
}
