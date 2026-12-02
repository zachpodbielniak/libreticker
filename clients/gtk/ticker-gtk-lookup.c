/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-lookup.c - the Lookup page: find a symbol by its ticker or
 * name, and open it in the Instrument dashboard.
 *
 * Typing runs search.symbols (every configured provider able to search,
 * merged) after the search entry's pause; a newer search cancels one in
 * flight and a late answer is ignored. Enter or a click on a result opens
 * dashboard:instrument with that symbol.
 */

#include "ticker-gtk.h"

typedef struct
{
	TickerContext *context;
	GtkWidget     *entry;
	GtkWidget     *list;
	GtkWidget     *status;
	GtkWidget     *spinner;
	GCancellable  *cancellable;
} LookupPage;

static void
lookup_page_free(
	gpointer data
){
	LookupPage *page = data;

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	g_clear_object(&page->context);
	g_free(page);
}

static void
clear_results(
	LookupPage *page
){
	GtkWidget *child;

	while ((child = gtk_widget_get_first_child(page->list)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(page->list), child);
}

/* opens @symbol in the Instrument dashboard */
static void
open_symbol(
	GtkWidget   *from,
	const gchar *symbol
){
	TickerGtkWindow *window = ticker_gtk_window_of(from);

	if (window == NULL || symbol == NULL)
		return;
	if (ticker_gtk_window_show_page(window, "dashboard:instrument"))
		ticker_gtk_window_set_page_param(window, "symbol", symbol);
}

static void
on_row_activated(
	GtkListBox    *list,
	GtkListBoxRow *row,
	gpointer       user_data
){
	(void)user_data;
	open_symbol(GTK_WIDGET(list), g_object_get_data(G_OBJECT(row), "ticker-symbol"));
}

typedef struct
{
	LookupPage *page;
	GtkWidget  *root;    /* keeps the page alive while the search runs */
} LookupRun;

static void
search_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LookupRun *run = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	LookupPage *page = run->page;
	LqlTable *table;
	guint i;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		goto out;
	gtk_widget_set_visible(page->spinner, FALSE);
	clear_results(page);
	if (answer == NULL) {
		gtk_label_set_text(GTK_LABEL(page->status), error->message);
		goto out;
	}
	table = ticker_command_result_get_table(answer);
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		LqlRecord *record = lql_table_get_row(table, i);
		LqlValue *symbol = lql_record_get(record, "symbol");
		LqlValue *name = lql_record_get(record, "name");
		LqlValue *kind = lql_record_get(record, "kind");
		LqlValue *exchange = lql_record_get(record, "exchange");
		GString *subtitle = g_string_new(NULL);
		GtkWidget *row;

		if (symbol == NULL || lql_value_is_null(symbol))
			continue;
		if (kind != NULL && !lql_value_is_null(kind))
			g_string_append(subtitle, lql_value_get_string(kind));
		if (exchange != NULL && !lql_value_is_null(exchange))
			g_string_append_printf(subtitle, "%s%s", subtitle->len > 0 ? " · " : "", lql_value_get_string(exchange));
		row = adw_action_row_new();
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row),
			name != NULL && !lql_value_is_null(name) ? lql_value_get_string(name) : lql_value_get_string(symbol));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle->str);
		g_string_free(subtitle, TRUE);
		{
			GtkWidget *tag = gtk_label_new(lql_value_get_string(symbol));

			/* one width for every ticker, so the names line up */
			gtk_label_set_width_chars(GTK_LABEL(tag), 7);
			gtk_widget_add_css_class(tag, "ticker-chip");
			gtk_widget_add_css_class(tag, "ticker-num");
			gtk_widget_set_valign(tag, GTK_ALIGN_CENTER);
			adw_action_row_add_prefix(ADW_ACTION_ROW(row), tag);
		}
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("go-next-symbolic"));
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
		g_object_set_data_full(G_OBJECT(row), "ticker-symbol", g_strdup(lql_value_get_string(symbol)), g_free);
		gtk_list_box_append(GTK_LIST_BOX(page->list), row);
	}
	{
		g_autofree gchar *text = lql_table_get_n_rows(table) == 0 ? g_strdup("Nothing found") :
			g_strdup_printf("%u found: Enter or a click opens it", lql_table_get_n_rows(table));
		const gchar * const *warnings = ticker_command_result_get_warnings(answer);

		gtk_label_set_text(GTK_LABEL(page->status), text);
		if (warnings != NULL && warnings[0] != NULL)
			gtk_widget_set_tooltip_text(page->status, warnings[0]);
	}
out:
	g_object_unref(run->root);
	g_free(run);
}

static void
on_search_changed(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	GtkWidget *root = user_data;
	LookupPage *page = g_object_get_data(G_OBJECT(root), "ticker-lookup");
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autofree gchar *text = NULL;
	g_auto(GStrv) words = NULL;
	LookupRun *run;

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	text = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry))));
	if (*text == '\0') {
		clear_results(page);
		gtk_widget_set_visible(page->spinner, FALSE);
		gtk_label_set_text(GTK_LABEL(page->status), "Type a ticker or part of a name");
		return;
	}
	page->cancellable = g_cancellable_new();
	words = g_strsplit_set(text, " \t", -1);
	request = ticker_command_request_new("search.symbols");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_strv(request, "query", (const gchar * const *)words);
	ticker_command_request_set_int(request, "limit", 25);
	gtk_widget_set_visible(page->spinner, TRUE);
	gtk_label_set_text(GTK_LABEL(page->status), "searching…");
	run = g_new0(LookupRun, 1);
	run->page = page;
	run->root = g_object_ref(root);
	ticker_context_invoke_async(page->context, request, page->cancellable, search_done, run);
}

/* Enter: the first result */
static void
on_activate(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	LookupPage *page = g_object_get_data(G_OBJECT(user_data), "ticker-lookup");
	GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(page->list), 0);

	if (first != NULL)
		open_symbol(GTK_WIDGET(entry), g_object_get_data(G_OBJECT(first), "ticker-symbol"));
}

/**
 * ticker_gtk_lookup_page_new:
 * @context: the context
 *
 * Returns: (transfer floating): the Lookup page
 */
GtkWidget *
ticker_gtk_lookup_page_new(
	TickerContext *context
){
	LookupPage *page;
	GtkWidget *root;
	GtkWidget *clamp;
	GtkWidget *box;
	GtkWidget *title;
	GtkWidget *subtitle;
	GtkWidget *bar;
	GtkWidget *scrolled;

	page = g_new0(LookupPage, 1);
	page->context = g_object_ref(context);

	root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(root), "ticker-lookup", page, lookup_page_free);
	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_start(box, 22);
	gtk_widget_set_margin_end(box, 22);
	gtk_widget_set_margin_top(box, 18);
	gtk_widget_set_margin_bottom(box, 22);

	title = gtk_label_new("Lookup");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_widget_add_css_class(title, "ticker-page-title");
	subtitle = gtk_label_new("Find a stock, fund or index by its ticker or name, across every provider "
		"that can search, and open it in the Instrument dashboard.");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0);
	gtk_label_set_wrap(GTK_LABEL(subtitle), TRUE);
	gtk_widget_add_css_class(subtitle, "ticker-page-subtitle");
	gtk_box_append(GTK_BOX(box), title);
	gtk_box_append(GTK_BOX(box), subtitle);

	page->entry = gtk_search_entry_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(page->entry), "KO, realty income, dividend etf…");
	gtk_search_entry_set_search_delay(GTK_SEARCH_ENTRY(page->entry), 350);
	g_signal_connect(page->entry, "search-changed", G_CALLBACK(on_search_changed), root);
	g_signal_connect(page->entry, "activate", G_CALLBACK(on_activate), root);
	gtk_box_append(GTK_BOX(box), page->entry);

	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	page->spinner = adw_spinner_new();
	gtk_widget_set_visible(page->spinner, FALSE);
	page->status = gtk_label_new("Type a ticker or part of a name");
	gtk_widget_add_css_class(page->status, "dim-label");
	gtk_box_append(GTK_BOX(bar), page->spinner);
	gtk_box_append(GTK_BOX(bar), page->status);
	gtk_box_append(GTK_BOX(box), bar);

	page->list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(page->list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(page->list, "boxed-list");
	g_signal_connect(page->list, "row-activated", G_CALLBACK(on_row_activated), NULL);
	gtk_box_append(GTK_BOX(box), page->list);

	clamp = adw_clamp_new();
	adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 900);
	adw_clamp_set_child(ADW_CLAMP(clamp), box);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), clamp);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(root), scrolled);
	return root;
}

/**
 * ticker_gtk_lookup_page_is_busy:
 * @page: a Lookup page
 *
 * Returns: whether a search is running (or about to)
 */
gboolean
ticker_gtk_lookup_page_is_busy(
	GtkWidget *page
){
	LookupPage *lookup = g_object_get_data(G_OBJECT(page), "ticker-lookup");

	return lookup != NULL && gtk_widget_get_visible(lookup->spinner);
}

/**
 * ticker_gtk_lookup_page_search:
 * @page: a Lookup page
 * @text: what to search for
 *
 * Fills the search entry (the search runs after its pause).
 */
void
ticker_gtk_lookup_page_search(
	GtkWidget   *page,
	const gchar *text
){
	LookupPage *lookup = g_object_get_data(G_OBJECT(page), "ticker-lookup");

	if (lookup == NULL)
		return;
	gtk_editable_set_text(GTK_EDITABLE(lookup->entry), text);
	/* busy at once, though the search waits for the entry's pause */
	gtk_widget_set_visible(lookup->spinner, *text != '\0');
}
