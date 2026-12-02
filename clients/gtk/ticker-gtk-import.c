/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-import.c - the Import page: choose a broker's export, see
 * what importing it would do (a dry run of import.file: rows, additions,
 * duplicates, accounts to create, every warning), then import it.
 *
 * Both steps run the import.file command, so the page does exactly what
 * `libreticker import file` does; nothing is written until Import.
 */

#include "ticker-gtk.h"

typedef struct
{
	TickerContext *context;
	gchar         *path;
	GtkWidget     *file_label;
	GtkWidget     *formats;
	GtkStringList *format_names;
	GtkWidget     *account;
	GtkWidget     *summary;
	GtkWidget     *warnings;
	GtkWidget     *import_button;
	GtkWidget     *spinner;
	GCancellable  *cancellable;
} ImportPage;

static void
import_page_free(
	gpointer data
){
	ImportPage *page = data;

	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	g_clear_object(&page->context);
	g_clear_object(&page->format_names);
	g_free(page->path);
	g_free(page);
}

static void
clear_box(
	GtkWidget *box
){
	GtkWidget *child;

	while ((child = gtk_widget_get_first_child(box)) != NULL)
		gtk_box_remove(GTK_BOX(box), child);
}

typedef struct
{
	ImportPage *page;
	GtkWidget  *root;
	gboolean    dry_run;
} ImportRun;

/* a figure of the summary: a big number over its label */
static GtkWidget *
figure(
	const gchar *label,
	const gchar *value
){
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *caption = gtk_label_new(label);
	GtkWidget *number = gtk_label_new(value);

	gtk_label_set_xalign(GTK_LABEL(caption), 0);
	gtk_widget_add_css_class(caption, "ticker-tile-label");
	gtk_label_set_xalign(GTK_LABEL(number), 0);
	gtk_widget_add_css_class(number, "ticker-tile-value");
	gtk_box_append(GTK_BOX(box), caption);
	gtk_box_append(GTK_BOX(box), number);
	return box;
}

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ImportRun *run = user_data;
	ImportPage *page = run->page;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	const gchar * const *warnings;
	LqlRecord *record;
	guint i;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		goto out;
	gtk_widget_set_visible(page->spinner, FALSE);
	clear_box(page->summary);
	gtk_list_box_remove_all(GTK_LIST_BOX(page->warnings));
	if (answer == NULL) {
		GtkWidget *label = gtk_label_new(error->message);

		gtk_label_set_wrap(GTK_LABEL(label), TRUE);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_widget_add_css_class(label, "ticker-loss");
		gtk_box_append(GTK_BOX(page->summary), label);
		gtk_widget_set_sensitive(page->import_button, FALSE);
		goto out;
	}
	record = ticker_command_result_get_record(answer);
	{
		static const struct { const gchar *field; const gchar *label; } shown[] = {
			{ "format", "Format" }, { "rows", "Rows" }, { "added", "New" }, { "duplicates", "Already imported" },
			{ "skipped", "Left out" }, { "holdings", "Holdings reported" }
		};
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 36);

		for (i = 0; i < G_N_ELEMENTS(shown); i++) {
			LqlValue *value = lql_record_get(record, shown[i].field);
			g_autofree gchar *text = value != NULL ? ticker_format_value(value) : g_strdup("");

			gtk_box_append(GTK_BOX(row), figure(shown[i].label, text));
		}
		gtk_box_append(GTK_BOX(page->summary), row);
	}
	{
		LqlValue *created = lql_record_get(record, "accounts_created");
		g_autofree gchar *line = NULL;
		GtkWidget *label;

		if (created != NULL && !lql_value_is_null(created)) {
			line = g_strdup_printf(run->dry_run ? "Accounts to create: %s" : "Accounts created: %s",
				lql_value_get_string(created));
			label = gtk_label_new(line);
			gtk_label_set_xalign(GTK_LABEL(label), 0);
			gtk_box_append(GTK_BOX(page->summary), label);
		}
		label = gtk_label_new(run->dry_run ? "Nothing has been written yet: Import adds the new transactions." :
			"Imported. Importing the same file again adds nothing.");
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_widget_add_css_class(label, "dim-label");
		gtk_box_append(GTK_BOX(page->summary), label);
	}
	warnings = ticker_command_result_get_warnings(answer);
	for (i = 0; warnings != NULL && warnings[i] != NULL; i++) {
		GtkWidget *row = adw_action_row_new();

		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), warnings[i]);
		adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("dialog-warning-symbolic"));
		gtk_list_box_append(GTK_LIST_BOX(page->warnings), row);
	}
	gtk_widget_set_visible(page->warnings, warnings != NULL && warnings[0] != NULL);
	gtk_widget_set_sensitive(page->import_button, run->dry_run);
	if (!run->dry_run) {
		TickerGtkWindow *window = ticker_gtk_window_of(run->root);

		if (window != NULL)
			ticker_gtk_window_toast(window, "Imported");
	}
out:
	g_object_unref(run->root);
	g_free(run);
}

/* runs import.file on the chosen file */
static void
run_import(
	GtkWidget *root,
	gboolean   dry_run
){
	ImportPage *page = g_object_get_data(G_OBJECT(root), "ticker-import");
	g_autoptr(TickerCommandRequest) request = NULL;
	const gchar *account;
	guint selected;
	ImportRun *run;

	if (page->path == NULL)
		return;
	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	page->cancellable = g_cancellable_new();
	request = ticker_command_request_new("import.file");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_text(request, "file", page->path);
	ticker_command_request_set_boolean(request, "dry_run", dry_run);
	selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(page->formats));
	if (selected != GTK_INVALID_LIST_POSITION && selected > 0)
		ticker_command_request_set_text(request, "format", gtk_string_list_get_string(page->format_names, selected));
	account = gtk_editable_get_text(GTK_EDITABLE(page->account));
	if (account != NULL && *account != '\0')
		ticker_command_request_set_text(request, "account", account);
	gtk_widget_set_visible(page->spinner, TRUE);
	gtk_widget_set_sensitive(page->import_button, FALSE);
	run = g_new0(ImportRun, 1);
	run->page = page;
	run->root = g_object_ref(root);
	run->dry_run = dry_run;
	ticker_context_invoke_async(page->context, request, page->cancellable, run_done, run);
}

/**
 * ticker_gtk_import_page_open:
 * @page: an Import page
 * @path: a file to import
 *
 * Shows what importing @path would do (the --import option).
 */
void
ticker_gtk_import_page_open(
	GtkWidget   *page,
	const gchar *path
){
	ImportPage *import = g_object_get_data(G_OBJECT(page), "ticker-import");
	g_autofree gchar *name = NULL;

	if (import == NULL || path == NULL)
		return;
	g_free(import->path);
	import->path = g_strdup(path);
	name = g_path_get_basename(path);
	gtk_label_set_text(GTK_LABEL(import->file_label), name);
	run_import(page, TRUE);
}

/**
 * ticker_gtk_import_page_is_busy:
 * @page: an Import page
 *
 * Returns: whether a run is in progress
 */
gboolean
ticker_gtk_import_page_is_busy(
	GtkWidget *page
){
	ImportPage *import = g_object_get_data(G_OBJECT(page), "ticker-import");

	return import != NULL && gtk_widget_get_visible(import->spinner);
}

static void
on_file_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GtkWidget) root = user_data;
	g_autoptr(GFile) file = NULL;
	g_autofree gchar *path = NULL;

	file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
	if (file == NULL)
		return;
	path = g_file_get_path(file);
	ticker_gtk_import_page_open(root, path);
}

static void
on_choose(
	GtkButton *button,
	gpointer   user_data
){
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
	g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

	gtk_file_dialog_set_title(dialog, "A broker's CSV export");
	gtk_file_filter_set_name(filter, "CSV files");
	gtk_file_filter_add_suffix(filter, "csv");
	gtk_file_filter_add_suffix(filter, "CSV");
	g_list_store_append(filters, filter);
	gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
	gtk_file_dialog_open(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, on_file_chosen,
		g_object_ref(user_data));
}

static void
on_import(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	run_import(user_data, FALSE);
}

static void
on_options_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object;
	(void)pspec;
	run_import(user_data, TRUE);
}

/* Enter in the account entry: see what importing into it would do */
static void
on_account_activate(
	GtkEntry *entry,
	gpointer  user_data
){
	(void)entry;
	run_import(user_data, TRUE);
}

/**
 * ticker_gtk_import_page_new:
 * @context: the context
 *
 * Returns: (transfer floating): the Import page
 */
GtkWidget *
ticker_gtk_import_page_new(
	TickerContext *context
){
	g_autoptr(GPtrArray) importers = NULL;
	ImportPage *page;
	GtkWidget *root;
	GtkWidget *box;
	GtkWidget *title;
	GtkWidget *subtitle;
	GtkWidget *row;
	GtkWidget *button;
	GtkWidget *clamp;
	GtkWidget *scrolled;
	GtkWidget *card;
	guint i;

	page = g_new0(ImportPage, 1);
	page->context = g_object_ref(context);
	root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(root), "ticker-import", page, import_page_free);

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_widget_set_margin_start(box, 22);
	gtk_widget_set_margin_end(box, 22);
	gtk_widget_set_margin_top(box, 18);
	gtk_widget_set_margin_bottom(box, 22);
	title = gtk_label_new("Import");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_widget_add_css_class(title, "ticker-page-title");
	subtitle = gtk_label_new("Read a broker's CSV export into your accounts: Fidelity's Accounts History or "
		"Portfolio Positions, or any format described in ~/.config/libreticker/importers/. You see what it "
		"would do before anything is written, and importing a file twice adds nothing.");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0);
	gtk_label_set_wrap(GTK_LABEL(subtitle), TRUE);
	gtk_widget_add_css_class(subtitle, "ticker-page-subtitle");
	gtk_box_append(GTK_BOX(box), title);
	gtk_box_append(GTK_BOX(box), subtitle);

	/* the file, its format, the account */
	row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	button = gtk_button_new_with_label("Choose a file…");
	gtk_widget_add_css_class(button, "pill");
	g_signal_connect(button, "clicked", G_CALLBACK(on_choose), root);
	gtk_box_append(GTK_BOX(row), button);
	page->file_label = gtk_label_new("No file chosen");
	gtk_widget_add_css_class(page->file_label, "dim-label");
	gtk_box_append(GTK_BOX(row), page->file_label);
	gtk_box_append(GTK_BOX(box), row);

	row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	page->format_names = gtk_string_list_new(NULL);
	gtk_string_list_append(page->format_names, "Recognise the format");
	importers = ticker_context_list_importers(context);
	for (i = 0; i < importers->len; i++)
		gtk_string_list_append(page->format_names, ticker_importer_get_name(g_ptr_array_index(importers, i)));
	page->formats = gtk_drop_down_new(G_LIST_MODEL(g_object_ref(page->format_names)), NULL);
	g_signal_connect(page->formats, "notify::selected", G_CALLBACK(on_options_changed), root);
	gtk_box_append(GTK_BOX(row), page->formats);
	page->account = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(page->account), "Into one account (optional)");
	gtk_editable_set_width_chars(GTK_EDITABLE(page->account), 28);
	g_signal_connect(page->account, "activate", G_CALLBACK(on_account_activate), root);
	gtk_box_append(GTK_BOX(row), page->account);
	page->spinner = adw_spinner_new();
	gtk_widget_set_visible(page->spinner, FALSE);
	gtk_box_append(GTK_BOX(row), page->spinner);
	gtk_box_append(GTK_BOX(box), row);

	/* what it would do */
	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_add_css_class(card, "ticker-card");
	page->summary = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_margin_start(page->summary, 16);
	gtk_widget_set_margin_end(page->summary, 16);
	gtk_widget_set_margin_top(page->summary, 16);
	gtk_widget_set_margin_bottom(page->summary, 16);
	{
		GtkWidget *hint = gtk_label_new("Choose a file to see what importing it would do.");

		gtk_widget_add_css_class(hint, "dim-label");
		gtk_box_append(GTK_BOX(page->summary), hint);
	}
	gtk_box_append(GTK_BOX(card), page->summary);
	gtk_box_append(GTK_BOX(box), card);

	page->warnings = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(page->warnings), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(page->warnings, "boxed-list");
	gtk_widget_set_visible(page->warnings, FALSE);
	gtk_box_append(GTK_BOX(box), page->warnings);

	page->import_button = gtk_button_new_with_label("Import");
	gtk_widget_add_css_class(page->import_button, "suggested-action");
	gtk_widget_add_css_class(page->import_button, "pill");
	gtk_widget_set_halign(page->import_button, GTK_ALIGN_START);
	gtk_widget_set_sensitive(page->import_button, FALSE);
	g_signal_connect(page->import_button, "clicked", G_CALLBACK(on_import), root);
	gtk_box_append(GTK_BOX(box), page->import_button);

	clamp = adw_clamp_new();
	adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 1000);
	adw_clamp_set_child(ADW_CLAMP(clamp), box);
	scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), clamp);
	gtk_widget_set_vexpand(scrolled, TRUE);
	gtk_box_append(GTK_BOX(root), scrolled);
	return root;
}
