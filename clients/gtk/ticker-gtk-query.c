/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-query.c - the Query page: write LQL, run it, see the result
 * as a chart (when it ends in a chart stage) or a table.
 *
 * It runs the query.run command, exactly what `libreticker query run`
 * runs. Ctrl+Enter runs; a new run cancels one still in flight.
 */

#include "ticker-gtk.h"

#define QUERY_EXAMPLE \
	"# libreticker's sources: quotes, history, dividends, splits,\n" \
	"# fundamentals, profiles, metrics and universe. Ctrl+Enter runs.\n" \
	"dividends \"O\", \"MAIN\", \"KO\", from: \"-3y\", to: \"today\"\n" \
	"| summarize paid = sum(amount), by: {year = format_timestamp(ex_date, \"%Y\"), symbol}\n" \
	"| chart bar, x: year, y: paid, by: symbol, title: \"Dividends per share by year\"\n"

typedef struct
{
	TickerContext *context;
	TickerTheme   *theme;
	GtkWidget     *view;
	GtkWidget     *result;
	GtkWidget     *status;
	GtkWidget     *spinner;
	GCancellable  *cancellable;
} QueryPage;

static void
query_page_free(
	gpointer data
){
	QueryPage *page = data;

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	g_clear_object(&page->context);
	g_clear_pointer(&page->theme, ticker_theme_unref);
	g_free(page);
}

static void
show_result(
	QueryPage *page,
	GtkWidget *view
){
	GtkWidget *old;

	while ((old = gtk_widget_get_first_child(page->result)) != NULL)
		gtk_box_remove(GTK_BOX(page->result), old);
	gtk_widget_set_vexpand(view, TRUE);
	gtk_box_append(GTK_BOX(page->result), view);
}

typedef struct
{
	QueryPage *page;
	GtkWidget *root;   /* keeps the page alive until the run ends */
} QueryRun;

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	QueryRun *run = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	QueryPage *page = run->page;
	LqlTable *table;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		gtk_widget_set_visible(page->spinner, FALSE);
		if (answer == NULL) {
			GtkWidget *label = gtk_label_new(error->message);

			gtk_label_set_xalign(GTK_LABEL(label), 0);
			gtk_label_set_yalign(GTK_LABEL(label), 0);
			gtk_label_set_selectable(GTK_LABEL(label), TRUE);
			gtk_widget_add_css_class(label, "ticker-code");
			gtk_widget_add_css_class(label, "ticker-loss");
			show_result(page, label);
			gtk_label_set_text(GTK_LABEL(page->status), "failed");
		} else {
			g_autofree gchar *count = NULL;

			table = ticker_command_result_get_table(answer);
			count = g_strdup_printf("%u rows", lql_table_get_n_rows(table));
			gtk_label_set_text(GTK_LABEL(page->status), count);
			show_result(page, ticker_gtk_result_view_new(table, lql_table_get_chart(table) != NULL ?
				TICKER_WIDGET_KIND_CHART : TICKER_WIDGET_KIND_TABLE, NULL, page->theme));
		}
	}
	g_object_unref(run->root);
	g_free(run);
}

static void
run_query(
	GtkWidget *root
){
	QueryPage *page = g_object_get_data(G_OBJECT(root), "ticker-query");
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *text = NULL;
	GtkTextBuffer *buffer;
	GtkTextIter start;
	GtkTextIter end;
	QueryRun *run;

	buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->view));
	gtk_text_buffer_get_bounds(buffer, &start, &end);
	text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	page->cancellable = g_cancellable_new();
	request = ticker_command_request_new("query.run");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "query", text);
	gtk_widget_set_visible(page->spinner, TRUE);
	gtk_label_set_text(GTK_LABEL(page->status), "running…");
	run = g_new0(QueryRun, 1);
	run->page = page;
	run->root = g_object_ref(root);
	ticker_context_invoke_async(page->context, request, page->cancellable, run_done, run);
}

static void
on_run_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	run_query(user_data);
}

static gboolean
on_run_shortcut(
	GtkWidget *widget,
	GVariant  *args,
	gpointer   user_data
){
	(void)widget;
	(void)args;
	run_query(user_data);
	return TRUE;
}

/**
 * ticker_gtk_query_page_new:
 * @context: the context
 * @theme: the theme for charts
 *
 * Returns: (transfer floating): the Query page
 */
GtkWidget *
ticker_gtk_query_page_new(
	TickerContext *context,
	TickerTheme   *theme
){
	QueryPage *page;
	GtkWidget *root;
	GtkWidget *title;
	GtkWidget *subtitle;
	GtkWidget *bar;
	GtkWidget *button;
	GtkWidget *scrolled;
	GtkWidget *card;
	GtkShortcutController *shortcuts;

	page = g_new0(QueryPage, 1);
	page->context = g_object_ref(context);
	page->theme = theme != NULL ? ticker_theme_ref(theme) : NULL;

	root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(root, 22);
	gtk_widget_set_margin_end(root, 22);
	gtk_widget_set_margin_top(root, 18);
	gtk_widget_set_margin_bottom(root, 22);
	g_object_set_data_full(G_OBJECT(root), "ticker-query", page, query_page_free);

	title = gtk_label_new("Query");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_widget_add_css_class(title, "ticker-page-title");
	subtitle = gtk_label_new("LQL over libreticker's data: the language every widget, screener and "
		"dashboard is written in. End with a chart stage to draw the result.");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0);
	gtk_label_set_wrap(GTK_LABEL(subtitle), TRUE);
	gtk_widget_add_css_class(subtitle, "ticker-page-subtitle");
	gtk_box_append(GTK_BOX(root), title);
	gtk_box_append(GTK_BOX(root), subtitle);

	page->view = gtk_text_view_new();
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(page->view), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(page->view), GTK_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(page->view, "ticker-code");
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->view)), QUERY_EXAMPLE, -1);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), page->view);
	gtk_widget_set_size_request(scrolled, -1, 150);
	gtk_box_append(GTK_BOX(root), scrolled);

	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	button = gtk_button_new_with_label("Run");
	gtk_widget_add_css_class(button, "suggested-action");
	gtk_widget_add_css_class(button, "pill");
	g_signal_connect(button, "clicked", G_CALLBACK(on_run_clicked), root);
	gtk_box_append(GTK_BOX(bar), button);
	page->spinner = adw_spinner_new();
	gtk_widget_set_visible(page->spinner, FALSE);
	gtk_box_append(GTK_BOX(bar), page->spinner);
	page->status = gtk_label_new("Ctrl+Enter runs the query");
	gtk_widget_add_css_class(page->status, "dim-label");
	gtk_box_append(GTK_BOX(bar), page->status);
	gtk_box_append(GTK_BOX(root), bar);

	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(card, "ticker-card");
	gtk_widget_set_vexpand(card, TRUE);
	page->result = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(page->result, TRUE);
	gtk_box_append(GTK_BOX(card), page->result);
	gtk_box_append(GTK_BOX(root), card);

	shortcuts = GTK_SHORTCUT_CONTROLLER(gtk_shortcut_controller_new());
	gtk_shortcut_controller_add_shortcut(shortcuts, gtk_shortcut_new(
		gtk_shortcut_trigger_parse_string("<Control>Return"),
		gtk_callback_action_new(on_run_shortcut, root, NULL)));
	gtk_widget_add_controller(root, GTK_EVENT_CONTROLLER(shortcuts));

	run_query(root);
	return root;
}
