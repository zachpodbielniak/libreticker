/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-app.c - the TUI's state and how it draws: pages, cards, the
 * ':' command line, the Query page, results and help.
 *
 * Pages:
 *   dashboard:ID   a dashboard: its widgets as cards, laid out in columns
 *                  as wide as the terminal allows, scrolled with j/k
 *   query          an LQL editor and its result
 *   result         what the last ':' command answered
 *   help           the keys and the ':' commands
 *
 * ':export FILE.png|svg' draws what is shown as an image with the CLI's
 * renderer (clients/common/): a dashboard from the cards already loaded,
 * a zoomed card, the Query page's chart, or a ':' command's answer.
 *
 * Everything the TUI does is a command or a query, as in every client:
 * cards run their widget (ticker_widget_run_async()), ':' lines are parsed
 * by the library's command line (ticker_command_line_parse()) and invoked
 * through the context. Async answers find the app through a shared
 * handle, emptied when the app is freed, and drop what is no longer shown
 * (a generation counter).
 */

#include <string.h>

#include "ticker-tui.h"
#include "ticker-client-image.h"

#define SIDEBAR_WIDTH (24)

typedef struct
{
	TickerTuiApp *app;   /* NULL once the app is freed */
} Handle;

typedef struct
{
	TickerWidget *widget;
	gint          item;        /* its place on the dashboard, or -1 */
	LqlTable     *table;
	gchar        *error;
	gboolean      loading;
	guint         first_row;
} Card;

typedef struct
{
	gchar *name;
	gchar *label;
} PageEntry;

struct _TickerTuiApp
{
	TickerContext   *context;
	gboolean         unicode;
	TickerTheme     *theme;
	Handle          *handle;
	guint            generation;   /* bumped when what is shown changes */
	GCancellable    *cancellable;  /* the shown page's work */

	GPtrArray       *pages;        /* PageEntry */
	gchar           *page;
	gchar           *previous;     /* the page before a result or help */
	gboolean         sidebar;

	/* a dashboard */
	TickerDashboard *dashboard;
	LqlRecord       *overrides;
	GPtrArray       *cards;        /* Card */
	guint            focus;
	gint             scroll;
	gboolean         zoom;
	gboolean         show_lql;

	/* the ':' line */
	gboolean         editing_command;
	GString         *command;
	guint            command_cursor;
	GPtrArray       *history;
	gint             history_index;

	/* the Query page */
	GString         *query;
	guint            query_cursor;
	LqlTable        *query_table;
	gchar           *query_error;
	gboolean         query_loading;
	guint            query_row;
	guint            query_generation;   /* the query's own: it never stops the cards */
	GCancellable    *query_cancellable;

	/* the last ':' command's answer */
	gchar           *result_title;
	TickerCommandResult *result;
	LqlTable        *result_table;
	guint            result_row;
	gboolean         command_running;

	/* the chat page */
	TickerTuiChat   *chat;

	gchar           *status;
	TickerTuiStyle   status_style;
	gboolean         quit;
	GSourceFunc      redraw;
	gpointer         redraw_data;
};

/* ---------------------------------------------------------------------------
 * Small things
 * ------------------------------------------------------------------------- */

static void
card_free(
	gpointer data
){
	Card *card = data;

	g_clear_pointer(&card->widget, ticker_widget_unref);
	g_clear_pointer(&card->table, lql_table_unref);
	g_free(card->error);
	g_free(card);
}

static void
page_entry_free(
	gpointer data
){
	PageEntry *entry = data;

	g_free(entry->name);
	g_free(entry->label);
	g_free(entry);
}

static void
handle_release(
	Handle *handle
){
	g_rc_box_release(handle);
}

/* asks the terminal layer to draw again (async answers) */
static void
redraw(
	TickerTuiApp *app
){
	if (app->redraw != NULL)
		app->redraw(app->redraw_data);
}

static void
set_status(
	TickerTuiApp   *app,
	TickerTuiStyle  style,
	const gchar    *format,
	...
) G_GNUC_PRINTF(3, 4);

static void
set_status(
	TickerTuiApp   *app,
	TickerTuiStyle  style,
	const gchar    *format,
	...
){
	va_list args;

	g_free(app->status);
	va_start(args, format);
	app->status = g_strdup_vprintf(format, args);
	va_end(args);
	app->status_style = style;
}

/* the dashboards, then the Query and Help pages */
static void
fill_pages(
	TickerTuiApp *app
){
	g_autoptr(GPtrArray) dashboards = ticker_context_list_dashboards(app->context);
	PageEntry *entry;
	guint i;

	g_ptr_array_set_size(app->pages, 0);
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);

		entry = g_new0(PageEntry, 1);
		entry->name = g_strdup_printf("dashboard:%s", dashboard->id);
		entry->label = g_strdup(dashboard->title);
		/* the market overview first */
		if (g_strcmp0(dashboard->id, "overview") == 0)
			g_ptr_array_insert(app->pages, 0, entry);
		else
			g_ptr_array_add(app->pages, entry);
	}
	entry = g_new0(PageEntry, 1);
	entry->name = g_strdup("query");
	entry->label = g_strdup("Query");
	g_ptr_array_add(app->pages, entry);
	entry = g_new0(PageEntry, 1);
	entry->name = g_strdup("chat");
	entry->label = g_strdup("Chat");
	g_ptr_array_add(app->pages, entry);
	entry = g_new0(PageEntry, 1);
	entry->name = g_strdup("help");
	entry->label = g_strdup("Help");
	g_ptr_array_add(app->pages, entry);
}

/* cancels what the shown page was doing; later answers are dropped */
static void
new_generation(
	TickerTuiApp *app
){
	if (app->cancellable != NULL)
		g_cancellable_cancel(app->cancellable);
	g_clear_object(&app->cancellable);
	app->cancellable = g_cancellable_new();
	app->generation++;
}

/* ---------------------------------------------------------------------------
 * Cards
 * ------------------------------------------------------------------------- */

typedef struct
{
	Handle *handle;
	guint   generation;
	guint   index;
} CardRun;

static void
card_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	CardRun *run = user_data;
	TickerTuiApp *app = run->handle->app;
	g_autoptr(GError) error = NULL;
	LqlTable *table;

	table = ticker_widget_run_finish(TICKER_CONTEXT(source), result, &error);
	if (app != NULL && run->generation == app->generation && run->index < app->cards->len) {
		Card *card = g_ptr_array_index(app->cards, run->index);

		card->loading = FALSE;
		g_clear_pointer(&card->table, lql_table_unref);
		g_clear_pointer(&card->error, g_free);
		if (table != NULL)
			card->table = g_steal_pointer(&table);
		else
			card->error = g_strdup(error->message);
		redraw(app);
	}
	if (table != NULL)
		lql_table_unref(table);
	handle_release(run->handle);
	g_free(run);
}

static void
run_card(
	TickerTuiApp *app,
	guint         index
){
	Card *card = g_ptr_array_index(app->cards, index);
	g_autoptr(LqlRecord) params = NULL;
	CardRun *run;

	card->loading = TRUE;
	params = ticker_widget_bind_params(card->widget, app->dashboard,
		card->item >= 0 ? ticker_dashboard_get_item(app->dashboard, (guint)card->item) : NULL, app->overrides);
	run = g_new0(CardRun, 1);
	run->handle = g_rc_box_acquire(app->handle);
	run->generation = app->generation;
	run->index = index;
	ticker_widget_run_async(app->context, card->widget, params, app->cancellable, card_done, run);
}

static void
refresh(
	TickerTuiApp *app
){
	guint i;

	if (app->dashboard == NULL)
		return;
	new_generation(app);
	for (i = 0; i < app->cards->len; i++)
		run_card(app, i);
}

/* ---------------------------------------------------------------------------
 * Pages
 * ------------------------------------------------------------------------- */

/**
 * ticker_tui_app_show_page:
 * @app: the app
 * @page: "dashboard:ID", "query", "chat" (or "chat:SESSION"), "result" or "help"
 *
 * Returns: %FALSE for an unknown page (the page shown stays)
 */
gboolean
ticker_tui_app_show_page(
	TickerTuiApp *app,
	const gchar  *page
){
	g_return_val_if_fail(app != NULL && page != NULL, FALSE);

	if (g_str_has_prefix(page, "dashboard:")) {
		g_autoptr(TickerDashboard) dashboard = ticker_context_lookup_dashboard(app->context, page + 10);
		guint i;

		if (dashboard == NULL)
			return FALSE;
		g_clear_pointer(&app->dashboard, ticker_dashboard_unref);
		app->dashboard = g_steal_pointer(&dashboard);
		g_clear_pointer(&app->overrides, lql_record_unref);
		app->overrides = lql_record_new();
		g_ptr_array_set_size(app->cards, 0);
		for (i = 0; i < ticker_dashboard_get_n_items(app->dashboard); i++) {
			TickerDashboardItem *item = ticker_dashboard_get_item(app->dashboard, i);
			TickerWidget *widget = ticker_context_lookup_widget(app->context, item->widget);
			Card *card;

			if (widget == NULL)
				continue;
			card = g_new0(Card, 1);
			card->widget = widget;
			card->item = (gint)i;
			g_ptr_array_add(app->cards, card);
		}
		app->focus = 0;
		app->scroll = 0;
		app->zoom = FALSE;
		app->show_lql = FALSE;
		refresh(app);
	} else if (g_str_has_prefix(page, "chat:")) {
		/* chat:SESSION: the chat page with that session */
		ticker_tui_chat_show(app->chat, g_ascii_strtoll(page + 5, NULL, 10));
		page = "chat";
	} else if (g_strcmp0(page, "query") != 0 && g_strcmp0(page, "help") != 0 && g_strcmp0(page, "result") != 0 &&
	           g_strcmp0(page, "chat") != 0) {
		return FALSE;
	}
	/* the dashboard a Query, Help or Result page was opened from, for Esc */
	if (!g_str_has_prefix(page, "dashboard:") && app->page != NULL && g_str_has_prefix(app->page, "dashboard:")) {
		g_free(app->previous);
		app->previous = g_strdup(app->page);
	}
	g_free(app->page);
	app->page = g_strdup(page);
	return TRUE;
}

const gchar *
ticker_tui_app_get_page(
	TickerTuiApp *app
){
	return app->page;
}

/* sets a dashboard parameter (as typed: lists comma-separated) and runs
 * the cards again */
void
ticker_tui_app_set_param(
	TickerTuiApp *app,
	const gchar  *name,
	const gchar  *value
){
	LqlValue *declared;

	g_return_if_fail(app != NULL && name != NULL && value != NULL);

	/* the chat page: send=TEXT sends it, as if typed */
	if (g_strcmp0(app->page, "chat") == 0 && g_strcmp0(name, "send") == 0) {
		ticker_tui_chat_send(app->chat, value);
		return;
	}
	if (app->dashboard == NULL) {
		set_status(app, TICKER_TUI_STYLE_WARN, "parameters belong to a dashboard: open one first");
		return;
	}
	declared = lql_record_get(app->dashboard->params, name);
	if (declared == NULL) {
		set_status(app, TICKER_TUI_STYLE_WARN, "%s has no parameter '%s'", app->dashboard->title, name);
		return;
	}
	/* a list parameter stays a list even with one element */
	if (lql_value_get_value_type(declared) == LQL_VALUE_TYPE_ARRAY && strchr(value, ',') == NULL &&
	    value[0] != '[' && value[0] != '\0') {
		g_autofree gchar *listed = g_strdup_printf("[%s]", value);

		lql_record_take(app->overrides, name, ticker_lql_value_from_text(listed));
	} else
		lql_record_take(app->overrides, name, ticker_lql_value_from_text(value));
	refresh(app);
	set_status(app, TICKER_TUI_STYLE_MUTED, "%s = %s", name, value);
}

gboolean
ticker_tui_app_set_theme(
	TickerTuiApp *app,
	const gchar  *name
){
	TickerTheme *theme = ticker_context_lookup_theme(app->context, name);

	if (theme == NULL)
		return FALSE;
	g_clear_pointer(&app->theme, ticker_theme_unref);
	app->theme = theme;
	return TRUE;
}

TickerTheme *
ticker_tui_app_get_theme(
	TickerTuiApp *app
){
	return app->theme;
}

/* ---------------------------------------------------------------------------
 * The ':' line and the Query page
 * ------------------------------------------------------------------------- */

typedef struct
{
	Handle *handle;
	gchar  *title;
} CommandRun;

static void
command_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	CommandRun *run = user_data;
	TickerTuiApp *app = run->handle->app;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (app != NULL) {
		app->command_running = FALSE;
		if (answer == NULL) {
			set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		} else if (ticker_command_result_get_table(answer) == NULL && ticker_command_result_get_record(answer) == NULL &&
		           ticker_command_result_get_text(answer) != NULL &&
		           strchr(ticker_command_result_get_text(answer), '\n') == NULL) {
			/* a one-line answer ("saved ...") is a status, not a page */
			set_status(app, TICKER_TUI_STYLE_GAIN, "%s", ticker_command_result_get_text(answer));
		} else {
			g_clear_pointer(&app->result, ticker_command_result_unref);
			g_clear_pointer(&app->result_table, lql_table_unref);
			app->result = g_steal_pointer(&answer);
			if (ticker_command_result_get_table(app->result) != NULL)
				app->result_table = lql_table_ref(ticker_command_result_get_table(app->result));
			g_free(app->result_title);
			app->result_title = g_strdup(run->title);
			app->result_row = 0;
			ticker_tui_app_show_page(app, "result");
			set_status(app, TICKER_TUI_STYLE_MUTED, "%s", run->title);
		}
		redraw(app);
	}
	handle_release(run->handle);
	g_free(run->title);
	g_free(run);
}

/* the help of the ':' line, as a result */
static void
show_text(
	TickerTuiApp *app,
	const gchar  *title,
	const gchar  *text
){
	g_clear_pointer(&app->result, ticker_command_result_unref);
	g_clear_pointer(&app->result_table, lql_table_unref);
	app->result = ticker_command_result_new_text(text);
	g_free(app->result_title);
	app->result_title = g_strdup(title);
	app->result_row = 0;
	ticker_tui_app_show_page(app, "result");
}

/* ---------------------------------------------------------------------------
 * :export
 * ------------------------------------------------------------------------- */

/* the panel of a loaded card, placed as its dashboard item says */
static TickerDashboardPanel *
card_panel(
	TickerTuiApp *app,
	Card         *card
){
	TickerDashboardItem *item;

	item = card->item >= 0 ? ticker_dashboard_get_item(app->dashboard, (guint)card->item) : NULL;
	return ticker_dashboard_panel_new(card->widget->id, card->widget, item, card->table, card->error);
}

/*
 * shown_result:
 * What the shown page has to draw, as a command result the image renderer
 * takes: a dashboard's cards as panels (as `dashboard run` gives them),
 * a zoomed chart card's table, the Query page's table, the last ':'
 * answer. NULL, with the reason in @error, when there is nothing yet.
 */
static TickerCommandResult *
shown_result(
	TickerTuiApp  *app,
	GError       **error
){
	guint i;

	if (app->page != NULL && g_str_has_prefix(app->page, "dashboard:") && app->dashboard != NULL) {
		g_autoptr(TickerCommandResult) result = NULL;

		if (ticker_tui_app_count_loading(app) > 0) {
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"the cards are still loading: export when they are done");
			return NULL;
		}
		/* a zoomed card: its chart as the chart, anything else as a
		 * dashboard of one card */
		if (app->zoom && app->focus < app->cards->len) {
			Card *card = g_ptr_array_index(app->cards, app->focus);
			g_autoptr(TickerDashboardPanel) panel = NULL;

			if (card->table != NULL && lql_table_get_chart(card->table) != NULL)
				return ticker_command_result_new_table(card->table);
			result = ticker_command_result_new_text(card->widget->title);
			ticker_command_result_set_title(result, card->widget->title);
			panel = card_panel(app, card);
			ticker_command_result_add_panel(result, panel);
			return g_steal_pointer(&result);
		}
		result = ticker_command_result_new_text(app->dashboard->title);
		ticker_command_result_set_title(result, app->dashboard->title);
		for (i = 0; i < app->cards->len; i++) {
			g_autoptr(TickerDashboardPanel) panel = card_panel(app, g_ptr_array_index(app->cards, i));

			ticker_command_result_add_panel(result, panel);
		}
		return g_steal_pointer(&result);
	}
	if (g_strcmp0(app->page, "query") == 0) {
		if (app->query_table == NULL) {
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"run the query first (Enter), then export its chart");
			return NULL;
		}
		return ticker_command_result_new_table(app->query_table);
	}
	if (g_strcmp0(app->page, "result") == 0 && app->result != NULL)
		return ticker_command_result_ref(app->result);
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
		"nothing to export here: open a dashboard, a chart on the Query page or a ':' command's answer");
	return NULL;
}

/*
 * export_image:
 * ':export FILE [--size WxH] [--theme THEME]': FILE's extension (.png,
 * .svg) is the format; "~/" is the home directory. The theme is the one
 * shown unless --theme names another; the size the renderer's default
 * (960x540 a chart, 1600 wide a dashboard) unless --size gives one.
 */
static void
export_image(
	TickerTuiApp       *app,
	const gchar * const *words
){
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(TickerTheme) theme = NULL;
	g_autoptr(GBytes) image = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	const gchar *file = NULL;
	const gchar *size = NULL;
	const gchar *theme_name = NULL;
	TickerClientImageFormat format;
	gconstpointer data;
	gsize length;
	guint width = 0;
	guint height = 0;
	guint i;

	if (!ticker_client_image_available(&error)) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}

	/* FILE and the options, as "--name VALUE" or "--name=VALUE" */
	for (i = 1; words[i] != NULL; i++) {
		const gchar **target = NULL;
		const gchar *value = NULL;

		if (g_str_has_prefix(words[i], "--size"))
			target = &size;
		else if (g_str_has_prefix(words[i], "--theme"))
			target = &theme_name;
		if (target != NULL) {
			const gchar *rest = words[i] + (target == &size ? 6 : 7);

			if (rest[0] == '=')
				value = rest + 1;
			else if (rest[0] == '\0' && words[i + 1] != NULL)
				value = words[++i];
			if (value == NULL || (rest[0] != '\0' && rest[0] != '=')) {
				set_status(app, TICKER_TUI_STYLE_LOSS, "export takes FILE [--size WxH] [--theme THEME]");
				return;
			}
			*target = value;
		} else if (file == NULL)
			file = words[i];
		else {
			set_status(app, TICKER_TUI_STYLE_LOSS, "export takes one FILE, not '%s' too", words[i]);
			return;
		}
	}
	if (file == NULL || !ticker_client_image_format_from_path(file, &format)) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "export takes a FILE ending in .png or .svg");
		return;
	}
	if (size != NULL && !ticker_client_image_parse_size(size, &width, &height, &error)) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}
	if (theme_name != NULL) {
		theme = ticker_context_lookup_theme(app->context, theme_name);
		if (theme == NULL) {
			set_status(app, TICKER_TUI_STYLE_LOSS, "there is no theme '%s' (theme list)", theme_name);
			return;
		}
	} else if (app->theme != NULL)
		theme = ticker_theme_ref(app->theme);

	/* draw what is shown, then write it whole */
	result = shown_result(app, &error);
	if (result != NULL)
		image = ticker_client_image_render(result, format, width, height, theme, &error);
	if (image == NULL) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}
	path = g_str_has_prefix(file, "~/") ? g_build_filename(g_get_home_dir(), file + 2, NULL) : g_strdup(file);
	data = g_bytes_get_data(image, &length);
	if (!g_file_set_contents(path, data, (gssize)length, &error)) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}
	set_status(app, TICKER_TUI_STYLE_GAIN, "wrote %s", path);
}

/**
 * ticker_tui_app_run_command:
 * @app: the app
 * @line: what was typed after ':'
 *
 * Runs a ':' line: the TUI's own commands (q, page, param, theme,
 * refresh, export, help), else any libreticker command ("quote get KO"); "--yes"
 * anywhere confirms a destructive one.
 */
void
ticker_tui_app_run_command(
	TickerTuiApp *app,
	const gchar  *line
){
	g_auto(GStrv) words = NULL;
	g_autoptr(GPtrArray) kept = NULL;
	TickerCommandLine parse = { NULL, NULL, NULL };
	g_autoptr(GError) error = NULL;
	gboolean confirmed = FALSE;
	CommandRun *run;
	guint i;

	g_return_if_fail(app != NULL && line != NULL);

	words = ticker_command_line_split(line, &error);
	if (words == NULL) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}
	if (words[0] == NULL)
		return;

	/* the TUI's own */
	if (g_strcmp0(words[0], "q") == 0 || g_strcmp0(words[0], "quit") == 0) {
		app->quit = TRUE;
		return;
	}
	if (g_strcmp0(words[0], "page") == 0) {
		if (words[1] == NULL || !ticker_tui_app_show_page(app, words[1]))
			set_status(app, TICKER_TUI_STYLE_LOSS, "there is no page '%s'", words[1] != NULL ? words[1] : "");
		return;
	}
	if (g_strcmp0(words[0], "param") == 0) {
		gchar *equals = words[1] != NULL ? strchr(words[1], '=') : NULL;

		if (equals == NULL) {
			set_status(app, TICKER_TUI_STYLE_LOSS, "param takes NAME=VALUE");
			return;
		}
		*equals = '\0';
		ticker_tui_app_set_param(app, words[1], equals + 1);
		return;
	}
	if (g_strcmp0(words[0], "theme") == 0) {
		if (words[1] == NULL || !ticker_tui_app_set_theme(app, words[1]))
			set_status(app, TICKER_TUI_STYLE_LOSS, "there is no theme '%s' (theme list)", words[1] != NULL ? words[1] : "");
		return;
	}
	if (g_strcmp0(words[0], "refresh") == 0) {
		refresh(app);
		return;
	}
	if (g_strcmp0(words[0], "export") == 0) {
		export_image(app, (const gchar * const *)words);
		return;
	}
	/* ':chat model opus' and the like act on the chat page's session */
	if (ticker_tui_chat_command(app->chat, (const gchar * const *)words)) {
		if (g_strcmp0(app->page, "chat") != 0)
			ticker_tui_app_show_page(app, "chat");
		return;
	}

	/* any command; --yes confirms */
	kept = g_ptr_array_new();
	for (i = 0; words[i] != NULL; i++) {
		if (g_strcmp0(words[i], "--yes") == 0)
			confirmed = TRUE;
		else
			g_ptr_array_add(kept, words[i]);
	}
	g_ptr_array_add(kept, NULL);
	if (!ticker_command_line_parse(ticker_context_get_commands(app->context), (const gchar * const *)kept->pdata,
			"tui", &parse, &error)) {
		set_status(app, TICKER_TUI_STYLE_LOSS, "%s", error->message);
		return;
	}
	if (parse.request == NULL) {
		g_autofree gchar *help = parse.help_command != NULL ? ticker_command_line_help(parse.help_command) :
			parse.help_group != NULL ?
			ticker_command_line_group_help(ticker_context_get_commands(app->context), parse.help_group) :
			ticker_command_line_overview(ticker_context_get_commands(app->context));

		show_text(app, parse.help_command != NULL ? ticker_command_get_name(parse.help_command) :
			parse.help_group != NULL ? parse.help_group : "Commands", help);
		ticker_command_line_clear(&parse);
		return;
	}
	ticker_command_request_set_confirmed(parse.request, confirmed);
	run = g_new0(CommandRun, 1);
	run->handle = g_rc_box_acquire(app->handle);
	run->title = g_strdup(line);
	app->command_running = TRUE;
	set_status(app, TICKER_TUI_STYLE_MUTED, "running %s ...", line);
	ticker_context_invoke_async(app->context, parse.request, NULL, command_done, run);
	ticker_command_line_clear(&parse);
}

typedef struct
{
	Handle *handle;
	guint   generation;
} QueryRun;

static void
query_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	QueryRun *run = user_data;
	TickerTuiApp *app = run->handle->app;
	g_autoptr(GError) error = NULL;
	LqlTable *table;

	table = ticker_lql_run_finish(TICKER_CONTEXT(source), result, &error);
	if (app != NULL && run->generation == app->query_generation) {
		app->query_loading = FALSE;
		g_clear_pointer(&app->query_table, lql_table_unref);
		g_clear_pointer(&app->query_error, g_free);
		app->query_row = 0;
		if (table != NULL)
			app->query_table = g_steal_pointer(&table);
		else
			app->query_error = g_strdup(error->message);
		redraw(app);
	}
	if (table != NULL)
		lql_table_unref(table);
	handle_release(run->handle);
	g_free(run);
}

static void
run_query(
	TickerTuiApp *app
){
	QueryRun *run;

	/* a new run replaces one still going, and leaves the cards alone */
	if (app->query_cancellable != NULL)
		g_cancellable_cancel(app->query_cancellable);
	g_clear_object(&app->query_cancellable);
	app->query_cancellable = g_cancellable_new();
	app->query_generation++;
	app->query_loading = TRUE;
	run = g_new0(QueryRun, 1);
	run->handle = g_rc_box_acquire(app->handle);
	run->generation = app->query_generation;
	ticker_lql_run_async(app->context, app->query->str, NULL, app->query_cancellable, query_done, run);
}

/* ---------------------------------------------------------------------------
 * Keys
 * ------------------------------------------------------------------------- */

/**
 * ticker_tui_edit_line: (skip)
 * @text: a one-line text
 * @cursor: the cursor, in characters
 * @key: a key
 *
 * Edits a one-line text: arrows, Home, End, Backspace, Delete, Ctrl+U,
 * Ctrl+W, and printable characters.
 *
 * Returns: FALSE for a key it does not take
 */
gboolean
ticker_tui_edit_line(
	GString  *text,
	guint    *cursor,
	gunichar  key
){
	glong length = g_utf8_strlen(text->str, -1);

	switch (key) {
	case TICKER_TUI_KEY_LEFT:
		if (*cursor > 0)
			(*cursor)--;
		return TRUE;
	case TICKER_TUI_KEY_RIGHT:
		if (*cursor < (guint)length)
			(*cursor)++;
		return TRUE;
	case TICKER_TUI_KEY_HOME:
		*cursor = 0;
		return TRUE;
	case TICKER_TUI_KEY_END:
		*cursor = (guint)length;
		return TRUE;
	case TICKER_TUI_KEY_BACKSPACE:
		if (*cursor > 0) {
			gchar *at = g_utf8_offset_to_pointer(text->str, *cursor - 1);
			gchar *next = g_utf8_next_char(at);

			g_string_erase(text, at - text->str, next - at);
			(*cursor)--;
		}
		return TRUE;
	case TICKER_TUI_KEY_DELETE:
		if (*cursor < (guint)length) {
			gchar *at = g_utf8_offset_to_pointer(text->str, *cursor);

			g_string_erase(text, at - text->str, g_utf8_next_char(at) - at);
		}
		return TRUE;
	case TICKER_TUI_KEY_CTRL_U:
		g_string_erase(text, 0, g_utf8_offset_to_pointer(text->str, *cursor) - text->str);
		*cursor = 0;
		return TRUE;
	case TICKER_TUI_KEY_CTRL_W: {
		gchar *end = g_utf8_offset_to_pointer(text->str, *cursor);
		gchar *start = end;

		while (start > text->str && start[-1] == ' ')
			start--;
		while (start > text->str && start[-1] != ' ')
			start--;
		*cursor -= (guint)g_utf8_strlen(start, end - start);
		g_string_erase(text, start - text->str, end - start);
		return TRUE;
	}
	default:
		if (key >= 0x20 && key < TICKER_TUI_KEY_ENTER) {
			gchar buffer[8];
			gint n = g_unichar_to_utf8(key, buffer);

			g_string_insert_len(text, g_utf8_offset_to_pointer(text->str, *cursor) - text->str, buffer, n);
			(*cursor)++;
			return TRUE;
		}
		return FALSE;
	}
}

static void
command_line_key(
	TickerTuiApp *app,
	gunichar      key
){
	switch (key) {
	case TICKER_TUI_KEY_ESCAPE:
	case TICKER_TUI_KEY_CTRL_C:
		app->editing_command = FALSE;
		return;
	case TICKER_TUI_KEY_ENTER: {
		g_autofree gchar *line = g_strdup(app->command->str);

		app->editing_command = FALSE;
		if (*g_strstrip(line) != '\0') {
			g_ptr_array_add(app->history, g_strdup(line));
			ticker_tui_app_run_command(app, line);
		}
		return;
	}
	case TICKER_TUI_KEY_UP:
	case TICKER_TUI_KEY_DOWN: {
		gint next = app->history_index + (key == TICKER_TUI_KEY_UP ? -1 : 1);

		if (next < 0 || next > (gint)app->history->len)
			return;
		app->history_index = next;
		g_string_assign(app->command, next < (gint)app->history->len ? g_ptr_array_index(app->history, next) : "");
		app->command_cursor = (guint)g_utf8_strlen(app->command->str, -1);
		return;
	}
	default:
		ticker_tui_edit_line(app->command, &app->command_cursor, key);
		return;
	}
}

/* moves to the page @step places from this one in the sidebar */
static void
step_page(
	TickerTuiApp *app,
	gint          step
){
	gint n = (gint)app->pages->len;
	gint at = 0;
	gint i;

	for (i = 0; i < n; i++)
		if (g_strcmp0(((PageEntry *)g_ptr_array_index(app->pages, i))->name, app->page) == 0)
			at = i;
	at = ((at + step) % n + n) % n;
	ticker_tui_app_show_page(app, ((PageEntry *)g_ptr_array_index(app->pages, at))->name);
}

static void
scroll_by(
	TickerTuiApp *app,
	gint          lines
){
	if (g_strcmp0(app->page, "query") == 0) {
		app->query_row = (guint)MAX(0, (gint)app->query_row + lines);
		return;
	}
	if (g_strcmp0(app->page, "result") == 0) {
		app->result_row = (guint)MAX(0, (gint)app->result_row + lines);
		return;
	}
	if (app->zoom && app->focus < app->cards->len) {
		Card *card = g_ptr_array_index(app->cards, app->focus);

		card->first_row = (guint)MAX(0, (gint)card->first_row + lines);
		return;
	}
	app->scroll = MAX(0, app->scroll + lines);
}

/**
 * ticker_tui_app_key:
 * @app: the app
 * @key: a character or a #TickerTuiKey
 *
 * Handles one key press.
 */
void
ticker_tui_app_key(
	TickerTuiApp *app,
	gunichar      key
){
	g_return_if_fail(app != NULL);

	if (app->editing_command) {
		command_line_key(app, key);
		return;
	}
	/* the chat page types into its input; ':' opens the command line only
	 * when nothing is typed; keys the chat does not take go on below */
	if (g_strcmp0(app->page, "chat") == 0 && key != TICKER_TUI_KEY_TAB && key != TICKER_TUI_KEY_BACKTAB &&
	    key != TICKER_TUI_KEY_CTRL_C && !(key == ':' && !ticker_tui_chat_is_typing(app->chat))) {
		if (ticker_tui_chat_key(app->chat, key))
			return;
		if (key != TICKER_TUI_KEY_ESCAPE)
			return;
	}
	/* the Query page edits its query; Esc leaves it */
	if (g_strcmp0(app->page, "query") == 0 && key != TICKER_TUI_KEY_ESCAPE && key != TICKER_TUI_KEY_TAB &&
	    key != TICKER_TUI_KEY_BACKTAB && key != TICKER_TUI_KEY_PAGE_UP && key != TICKER_TUI_KEY_PAGE_DOWN &&
	    key != TICKER_TUI_KEY_CTRL_C && key != TICKER_TUI_KEY_UP && key != TICKER_TUI_KEY_DOWN) {
		if (key == TICKER_TUI_KEY_ENTER)
			run_query(app);
		else
			ticker_tui_edit_line(app->query, &app->query_cursor, key);
		return;
	}

	switch (key) {
	case 'q':
	case TICKER_TUI_KEY_CTRL_C:
		app->quit = TRUE;
		break;
	case ':':
		app->editing_command = TRUE;
		g_string_truncate(app->command, 0);
		app->command_cursor = 0;
		app->history_index = (gint)app->history->len;
		break;
	case '/':
		ticker_tui_app_show_page(app, "query");
		break;
	case '?':
		ticker_tui_app_show_page(app, "help");
		break;
	case TICKER_TUI_KEY_ESCAPE:
		if (app->show_lql)
			app->show_lql = FALSE;
		else if (app->zoom)
			app->zoom = FALSE;
		else if ((g_strcmp0(app->page, "result") == 0 || g_strcmp0(app->page, "help") == 0 ||
		          g_strcmp0(app->page, "query") == 0 || g_strcmp0(app->page, "chat") == 0) && app->previous != NULL)
			ticker_tui_app_show_page(app, app->previous);
		break;
	case TICKER_TUI_KEY_TAB:
		if (app->cards->len > 0 && g_str_has_prefix(app->page, "dashboard:"))
			app->focus = (app->focus + 1) % app->cards->len;
		else
			step_page(app, 1);
		break;
	case TICKER_TUI_KEY_BACKTAB:
		if (app->cards->len > 0 && g_str_has_prefix(app->page, "dashboard:"))
			app->focus = (app->focus + app->cards->len - 1) % app->cards->len;
		else
			step_page(app, -1);
		break;
	case ']':
		step_page(app, 1);
		break;
	case '[':
		step_page(app, -1);
		break;
	case 'j':
	case TICKER_TUI_KEY_DOWN:
		scroll_by(app, 1);
		break;
	case 'k':
	case TICKER_TUI_KEY_UP:
		scroll_by(app, -1);
		break;
	case TICKER_TUI_KEY_PAGE_DOWN:
	case ' ':
		scroll_by(app, 10);
		break;
	case TICKER_TUI_KEY_PAGE_UP:
		scroll_by(app, -10);
		break;
	case 'g':
	case TICKER_TUI_KEY_HOME:
		scroll_by(app, -100000);
		break;
	case TICKER_TUI_KEY_ENTER:
		if (g_str_has_prefix(app->page, "dashboard:") && app->cards->len > 0)
			app->zoom = !app->zoom;
		break;
	case 'l':
		if (g_str_has_prefix(app->page, "dashboard:") && app->cards->len > 0)
			app->show_lql = !app->show_lql;
		break;
	case 'r':
		refresh(app);
		break;
	case 's':
		app->sidebar = !app->sidebar;
		break;
	case 't': {
		g_autoptr(GPtrArray) themes = ticker_context_list_themes(app->context);
		guint i;

		/* the next theme */
		for (i = 0; i < themes->len; i++)
			if (g_strcmp0(((TickerTheme *)g_ptr_array_index(themes, i))->name, app->theme->name) == 0)
				break;
		ticker_tui_app_set_theme(app, ((TickerTheme *)g_ptr_array_index(themes, (i + 1) % themes->len))->name);
		set_status(app, TICKER_TUI_STYLE_MUTED, "theme %s", app->theme->name);
		break;
	}
	default:
		/* 1-9: the n-th page */
		if (key >= '1' && key <= '9' && key - '1' < (gunichar)app->pages->len)
			ticker_tui_app_show_page(app, ((PageEntry *)g_ptr_array_index(app->pages, key - '1'))->name);
		break;
	}
}

/* ---------------------------------------------------------------------------
 * Drawing
 * ------------------------------------------------------------------------- */

/* a card's height in lines for its widget */
static gint
card_height(
	const Card *card
){
	if (card->widget->kind == TICKER_WIDGET_KIND_STAT)
		return 2 + 3 * (gint)card->widget->height + 1;
	return 2 + 9 * (gint)card->widget->height;
}

static void
draw_card(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	Card          *card,
	gboolean       focused,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	g_autofree gchar *title = NULL;
	g_autofree gchar *shown = NULL;

	ticker_tui_grid_box(grid, x, y, width, height, focused ? TICKER_TUI_STYLE_FOCUS : TICKER_TUI_STYLE_BORDER,
		app->unicode);
	title = g_strdup_printf(" %s%s ", card->widget->title, card->loading ? (app->unicode ? " \xe2\x80\xa6" : " ...") : "");
	shown = ticker_tui_fit(title, (guint)MAX(0, width - 4), app->unicode);
	ticker_tui_grid_text(grid, x + 2, y, width - 4, shown, focused ? TICKER_TUI_STYLE_FOCUS : TICKER_TUI_STYLE_TITLE,
		TRUE);
	if (card->error != NULL)
		ticker_tui_draw_message(grid, x + 2, y + 1, width - 4, height - 2, card->error, TICKER_TUI_STYLE_LOSS);
	else if (card->table != NULL)
		ticker_tui_draw_result(grid, x + 2, y + 1, width - 4, height - 2, card->table, card->widget->kind,
			card->widget, card->first_row, app->unicode);
	else
		ticker_tui_draw_message(grid, x + 2, y + 1, width - 4, height - 2, "loading", TICKER_TUI_STYLE_MUTED);
}

/* a parameter as typed: a list comma-separated */
static gchar *
param_text(
	LqlValue *value
){
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);
		GString *out = g_string_new(NULL);
		guint i;

		for (i = 0; i < items->len; i++) {
			g_autofree gchar *item = param_text(g_ptr_array_index(items, i));

			g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", item);
		}
		return g_string_free(out, FALSE);
	}
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING)
		return g_strdup(lql_value_get_string(value));
	return ticker_format_value(value);
}

/* the dashboard's cards, laid out in columns, into the main area */
static void
draw_dashboard(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	g_autoptr(TickerTuiGrid) content = NULL;
	g_autoptr(GString) params = g_string_new(NULL);
	gint columns = width >= 160 ? 4 : width >= 90 ? 2 : 1;
	gint unit = width / columns;
	gint top;
	gint row_y;
	gint row_h;
	gint col;
	gint total;
	gint visible;
	gint focus_top = 0;
	gint focus_bottom = 0;
	guint i;

	/* the heading: title, description, parameters */
	ticker_tui_grid_text(grid, x + 1, y, width - 2, app->dashboard->title, TICKER_TUI_STYLE_TITLE, TRUE);
	if (app->dashboard->description != NULL) {
		g_autofree gchar *fitted = ticker_tui_fit(app->dashboard->description, (guint)MAX(0, width - 2), app->unicode);

		ticker_tui_grid_text(grid, x + 1, y + 1, width - 2, fitted, TICKER_TUI_STYLE_MUTED, FALSE);
	}
	for (i = 0; i < lql_record_get_n_fields(app->dashboard->params); i++) {
		const gchar *name = lql_record_get_field_name(app->dashboard->params, i);
		LqlValue *value = lql_record_get(app->overrides, name);
		g_autofree gchar *text = NULL;

		if (value == NULL)
			value = lql_record_get_field_value(app->dashboard->params, i);
		text = param_text(value);
		g_string_append_printf(params, "%s%s: %s", params->len > 0 ? "   " : "", name, *text != '\0' ? text : "(all)");
	}
	if (params->len > 0) {
		g_autofree gchar *fitted = ticker_tui_fit(params->str, (guint)MAX(0, width - 2), app->unicode);

		ticker_tui_grid_text(grid, x + 1, y + 2, width - 2, fitted, TICKER_TUI_STYLE_ACCENT, FALSE);
	}
	top = y + (params->len > 0 ? 4 : 3);
	visible = y + height - top;
	if (visible <= 0)
		return;

	/* one card filling the area */
	if (app->zoom && app->focus < app->cards->len) {
		draw_card(app, grid, g_ptr_array_index(app->cards, app->focus), TRUE, x, top, width, visible);
		return;
	}

	/* every card into a tall grid, row by row; then the visible part */
	total = 0;
	for (i = 0; i < app->cards->len; i++)
		total += card_height(g_ptr_array_index(app->cards, i));
	content = ticker_tui_grid_new((guint)width, (guint)MAX(total, 1));
	row_y = 0;
	row_h = 0;
	col = 0;
	for (i = 0; i < app->cards->len; i++) {
		Card *card = g_ptr_array_index(app->cards, i);
		gint span = MIN(columns, MAX(1, ((gint)card->widget->width * columns + 3) / 4));
		gint h = card_height(card);
		gint w;

		if (col + span > columns) {
			row_y += row_h;
			row_h = 0;
			col = 0;
		}
		/* the last card of a row takes what is left of it */
		w = col + span == columns ? width - col * unit : span * unit;
		draw_card(app, content, card, i == app->focus, col * unit, row_y, w, h);
		if (i == app->focus) {
			focus_top = row_y;
			focus_bottom = row_y + h;
		}
		row_h = MAX(row_h, h);
		col += span;
	}
	total = row_y + row_h;

	/* keep the focused card in view; never past the end */
	if (focus_top < app->scroll)
		app->scroll = focus_top;
	else if (focus_bottom > app->scroll + visible && app->focus < app->cards->len)
		app->scroll = MIN(focus_top, focus_bottom - visible);
	app->scroll = MAX(0, MIN(app->scroll, total - visible));
	{
		gint line;

		for (line = 0; line < visible && app->scroll + line < total; line++) {
			guint col_i;

			for (col_i = 0; col_i < content->width; col_i++) {
				TickerTuiCell *to = ticker_tui_grid_cell(grid, x + (gint)col_i, top + line);
				TickerTuiCell *from = ticker_tui_grid_cell(content, (gint)col_i, app->scroll + line);

				if (to != NULL && from != NULL)
					*to = *from;
			}
		}
	}
	/* the focused card's LQL, over the cards */
	if (app->show_lql && app->focus < app->cards->len) {
		Card *card = g_ptr_array_index(app->cards, app->focus);
		g_auto(GStrv) lines = g_strsplit(card->widget->query, "\n", -1);
		gint w = MIN(width - 4, 100);
		gint h = MIN(visible - 2, (gint)g_strv_length(lines) + 3);
		gint bx = x + (width - w) / 2;
		gint by = top + 1;
		gint line;

		ticker_tui_grid_fill(grid, bx, by, w, h, ' ', TICKER_TUI_STYLE_NORMAL);
		ticker_tui_grid_box(grid, bx, by, w, h, TICKER_TUI_STYLE_ACCENT, app->unicode);
		ticker_tui_grid_text(grid, bx + 2, by, w - 4, " LQL (Esc closes) ", TICKER_TUI_STYLE_ACCENT, TRUE);
		for (line = 0; lines[line] != NULL && line < h - 2; line++)
			ticker_tui_grid_text(grid, bx + 2, by + 1 + line, w - 4, lines[line], TICKER_TUI_STYLE_NORMAL, FALSE);
	}
}

/**
 * ticker_tui_draw_editor: (skip)
 * @grid: the frame
 * @x: where
 * @y: where
 * @width: its width
 * @prompt: what comes before the text
 * @text: the text
 * @cursor: the cursor, in characters
 *
 * Draws a one-line editor with its cursor, scrolled to keep the cursor in view.
 */
void
ticker_tui_draw_editor(
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	const gchar   *prompt,
	GString       *text,
	guint          cursor
){
	guint prompt_width = ticker_tui_text_width(prompt);
	glong before = g_utf8_strlen(text->str, g_utf8_offset_to_pointer(text->str, cursor) - text->str);
	gint room = width - (gint)prompt_width - 1;
	glong start = room > 0 && before > room ? before - room : 0;
	const gchar *from = g_utf8_offset_to_pointer(text->str, start);
	TickerTuiCell *cell;

	ticker_tui_grid_text(grid, x, y, width, prompt, TICKER_TUI_STYLE_ACCENT, TRUE);
	ticker_tui_grid_text(grid, x + (gint)prompt_width, y, room, from, TICKER_TUI_STYLE_NORMAL, FALSE);
	cell = ticker_tui_grid_cell(grid, x + (gint)prompt_width + (gint)(before - start), y);
	if (cell != NULL)
		cell->style = TICKER_TUI_STYLE_SELECTED;
}

static void
draw_query(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	ticker_tui_grid_text(grid, x + 1, y, width - 2, "Query", TICKER_TUI_STYLE_TITLE, TRUE);
	ticker_tui_grid_text(grid, x + 1, y + 1, width - 2,
		"LQL over libreticker's data. Enter runs it; a query ending in a chart stage is drawn. Esc leaves.",
		TICKER_TUI_STYLE_MUTED, FALSE);
	ticker_tui_grid_box(grid, x, y + 2, width, 3, TICKER_TUI_STYLE_FOCUS, app->unicode);
	ticker_tui_draw_editor(grid, x + 2, y + 3, width - 4, "> ", app->query, app->query_cursor);
	if (app->query_loading)
		ticker_tui_grid_text(grid, x + 1, y + 6, width - 2, "running ...", TICKER_TUI_STYLE_MUTED, FALSE);
	else if (app->query_error != NULL)
		ticker_tui_draw_message(grid, x + 1, y + 6, width - 2, height - 6, app->query_error, TICKER_TUI_STYLE_LOSS);
	else if (app->query_table != NULL)
		ticker_tui_draw_result(grid, x + 1, y + 6, width - 2, height - 6, app->query_table,
			lql_table_get_chart(app->query_table) != NULL ? TICKER_WIDGET_KIND_CHART : TICKER_WIDGET_KIND_TABLE, NULL,
			app->query_row, app->unicode);
}

/* a command's answer: a table, a record (as fields and values), or text */
static void
draw_result(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	LqlRecord *record;
	const gchar *text;

	ticker_tui_grid_text(grid, x + 1, y, width - 2, app->result_title != NULL ? app->result_title : "Result",
		TICKER_TUI_STYLE_TITLE, TRUE);
	if (app->result == NULL)
		return;
	if (app->result_table != NULL) {
		ticker_tui_draw_result(grid, x + 1, y + 2, width - 2, height - 2, app->result_table,
			lql_table_get_chart(app->result_table) != NULL ? TICKER_WIDGET_KIND_CHART : TICKER_WIDGET_KIND_TABLE, NULL,
			app->result_row, app->unicode);
		return;
	}
	record = ticker_command_result_get_record(app->result);
	if (record != NULL) {
		guint i;

		for (i = app->result_row; i < lql_record_get_n_fields(record) && (gint)(i - app->result_row) < height - 2; i++) {
			g_autofree gchar *value = ticker_format_value(lql_record_get_field_value(record, i));

			ticker_tui_grid_text(grid, x + 1, y + 2 + (gint)(i - app->result_row), 24,
				lql_record_get_field_name(record, i), TICKER_TUI_STYLE_MUTED, FALSE);
			ticker_tui_grid_text(grid, x + 26, y + 2 + (gint)(i - app->result_row), width - 27, value,
				TICKER_TUI_STYLE_NORMAL, FALSE);
		}
		return;
	}
	text = ticker_command_result_get_text(app->result);
	if (text != NULL) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		guint i;

		for (i = app->result_row; lines[i] != NULL && (gint)(i - app->result_row) < height - 2; i++)
			ticker_tui_grid_text(grid, x + 1, y + 2 + (gint)(i - app->result_row), width - 2, lines[i],
				TICKER_TUI_STYLE_NORMAL, FALSE);
	}
}

static const gchar * const help_lines[] = {
	"Keys",
	"  Tab, Shift+Tab     next, previous card (or page)",
	"  Enter              zoom the card; Enter or Esc again to go back",
	"  l                  the card's LQL, to read and copy",
	"  j, k, arrows       scroll (in a zoomed table: its rows)",
	"  Space, PgDn, PgUp  scroll a screen",
	"  [, ], 1-9          previous, next, n-th page",
	"  /                  the Query page (Enter runs, Esc leaves)",
	"  (Chat page)        type and Enter to send; Up, Down: sessions; PgUp, PgDn: scroll; Esc stops",
	"  :                  a command line (Up, Down: history)",
	"  r                  run the cards again",
	"  t                  the next theme",
	"  s                  show or hide the page list",
	"  ?                  this help",
	"  q, Ctrl+C          quit",
	"",
	"The ':' line",
	"  :page dashboard:income      open a page",
	"  :param symbol=KO            set a dashboard parameter (lists comma-separated)",
	"  :theme nord                 switch theme",
	"  :refresh, :q                run the cards again, quit",
	"  :export income.png          what is shown as PNG or SVG (--size WxH, --theme T)",
	"  :quote get KO O             any libreticker command, as on the command line",
	"  :help, :help quote get      every command, one command's arguments",
	"  :watchlist delete X --yes   --yes confirms what cannot be undone",
	"  :chat model opus            the chat session's model (also provider, effort, permission)",
	"  :chat new, :chat attach F   another session; an image for the next message",
	NULL
};

static void
draw_help(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	guint i;

	(void)app;
	ticker_tui_grid_text(grid, x + 1, y, width - 2, "Help", TICKER_TUI_STYLE_TITLE, TRUE);
	for (i = 0; help_lines[i] != NULL && (gint)i < height - 2; i++)
		ticker_tui_grid_text(grid, x + 1, y + 2 + (gint)i, width - 2, help_lines[i],
			help_lines[i][0] != ' ' && help_lines[i][0] != '\0' ? TICKER_TUI_STYLE_ACCENT : TICKER_TUI_STYLE_NORMAL,
			help_lines[i][0] != ' ');
}

static void
draw_sidebar(
	TickerTuiApp  *app,
	TickerTuiGrid *grid,
	gint           y,
	gint           height
){
	guint i;

	ticker_tui_grid_fill(grid, 0, y, SIDEBAR_WIDTH, height, ' ', TICKER_TUI_STYLE_PANEL);
	for (i = 0; i < app->pages->len && (gint)i < height - 1; i++) {
		PageEntry *entry = g_ptr_array_index(app->pages, i);
		gboolean current = g_strcmp0(entry->name, app->page) == 0;
		g_autofree gchar *label = g_strdup_printf(" %u %s", i + 1 < 10 ? i + 1 : 0, entry->label);
		g_autofree gchar *fitted = ticker_tui_fit(label, SIDEBAR_WIDTH - 1, app->unicode);

		if (current)
			ticker_tui_grid_fill(grid, 0, y + 1 + (gint)i, SIDEBAR_WIDTH, 1, ' ', TICKER_TUI_STYLE_SELECTED);
		ticker_tui_grid_text(grid, 0, y + 1 + (gint)i, SIDEBAR_WIDTH - 1, fitted,
			current ? TICKER_TUI_STYLE_SELECTED : TICKER_TUI_STYLE_PANEL, current);
	}
}

/**
 * ticker_tui_app_draw:
 * @app: the app
 * @grid: the frame, as large as the terminal
 *
 * Draws a whole frame.
 */
void
ticker_tui_app_draw(
	TickerTuiApp  *app,
	TickerTuiGrid *grid
){
	gint width = (gint)grid->width;
	gint height = (gint)grid->height;
	gboolean sidebar = app->sidebar && width >= 70;
	gint main_x = sidebar ? SIDEBAR_WIDTH + 1 : 0;
	gint main_width = width - main_x;
	g_autofree gchar *heading = NULL;
	g_autofree gchar *fitted = NULL;

	ticker_tui_grid_clear(grid);
	/* the header line */
	ticker_tui_grid_fill(grid, 0, 0, width, 1, ' ', TICKER_TUI_STYLE_HEADER);
	heading = g_strdup_printf(" libreticker%s", ticker_config_get_demo(ticker_context_get_config(app->context)) ?
		"   demo market: synthetic numbers" : "");
	ticker_tui_grid_text(grid, 0, 0, width, heading, TICKER_TUI_STYLE_HEADER, TRUE);
	if (height < 4)
		return;

	if (sidebar)
		draw_sidebar(app, grid, 1, height - 2);
	if (g_str_has_prefix(app->page, "dashboard:") && app->dashboard != NULL)
		draw_dashboard(app, grid, main_x, 2, main_width, height - 3);
	else if (g_strcmp0(app->page, "query") == 0)
		draw_query(app, grid, main_x, 2, main_width, height - 3);
	else if (g_strcmp0(app->page, "chat") == 0)
		ticker_tui_chat_draw(app->chat, grid, main_x, 2, main_width, height - 3);
	else if (g_strcmp0(app->page, "result") == 0)
		draw_result(app, grid, main_x, 2, main_width, height - 3);
	else
		draw_help(app, grid, main_x, 2, main_width, height - 3);

	/* the bottom line: the ':' line, a status, or the keys */
	ticker_tui_grid_fill(grid, 0, height - 1, width, 1, ' ', TICKER_TUI_STYLE_HEADER);
	if (app->editing_command)
		ticker_tui_draw_editor(grid, 0, height - 1, width, ":", app->command, app->command_cursor);
	else if (app->status != NULL) {
		fitted = ticker_tui_fit(app->status, (guint)width - 1, app->unicode);
		ticker_tui_grid_text(grid, 1, height - 1, width - 1, fitted, app->status_style, FALSE);
	} else
		ticker_tui_grid_text(grid, 1, height - 1, width - 1,
			"q quit  : command  / query  ? help  Tab card  Enter zoom  l LQL  [ ] pages", TICKER_TUI_STYLE_MUTED, FALSE);
}

/* ---------------------------------------------------------------------------
 * Life
 * ------------------------------------------------------------------------- */

/* the chat page asks for frames and shows statuses through the app */
static gboolean
chat_redraw(
	gpointer data
){
	redraw(data);
	return G_SOURCE_REMOVE;
}

static void
chat_status(
	gpointer        data,
	TickerTuiStyle  style,
	const gchar    *text
){
	set_status(data, style, "%s", text);
}

/**
 * ticker_tui_app_new:
 * @context: the context
 * @unicode: whether box-drawing and block characters may be used
 *
 * Returns: (transfer full): the app, showing the first dashboard
 */
TickerTuiApp *
ticker_tui_app_new(
	TickerContext *context,
	gboolean       unicode
){
	TickerTuiApp *app = g_new0(TickerTuiApp, 1);

	app->context = g_object_ref(context);
	app->unicode = unicode;
	app->theme = ticker_context_get_theme(context);
	app->handle = g_rc_box_new0(Handle);
	app->handle->app = app;
	app->pages = g_ptr_array_new_with_free_func(page_entry_free);
	app->cards = g_ptr_array_new_with_free_func(card_free);
	app->sidebar = TRUE;
	app->command = g_string_new(NULL);
	app->history = g_ptr_array_new_with_free_func(g_free);
	app->query = g_string_new("quotes \"SCHD\", \"O\", \"KO\" | fields symbol, price, change_pct");
	app->query_cursor = (guint)g_utf8_strlen(app->query->str, -1);
	app->cancellable = g_cancellable_new();
	app->chat = ticker_tui_chat_new(context, unicode, chat_redraw, chat_status, app);
	fill_pages(app);
	if (app->pages->len > 2)
		ticker_tui_app_show_page(app, ((PageEntry *)g_ptr_array_index(app->pages, 0))->name);
	else
		ticker_tui_app_show_page(app, "help");
	return app;
}

void
ticker_tui_app_free(
	TickerTuiApp *app
){
	if (app == NULL)
		return;
	/* answers still on their way find no app */
	app->handle->app = NULL;
	handle_release(app->handle);
	if (app->cancellable != NULL)
		g_cancellable_cancel(app->cancellable);
	g_clear_object(&app->cancellable);
	if (app->query_cancellable != NULL)
		g_cancellable_cancel(app->query_cancellable);
	g_clear_object(&app->query_cancellable);
	g_clear_pointer(&app->chat, ticker_tui_chat_free);
	g_clear_pointer(&app->dashboard, ticker_dashboard_unref);
	g_clear_pointer(&app->overrides, lql_record_unref);
	g_clear_pointer(&app->cards, g_ptr_array_unref);
	g_clear_pointer(&app->pages, g_ptr_array_unref);
	g_clear_pointer(&app->theme, ticker_theme_unref);
	g_clear_pointer(&app->query_table, lql_table_unref);
	g_clear_pointer(&app->result_table, lql_table_unref);
	g_clear_pointer(&app->result, ticker_command_result_unref);
	g_ptr_array_unref(app->history);
	g_string_free(app->command, TRUE);
	g_string_free(app->query, TRUE);
	g_free(app->query_error);
	g_free(app->result_title);
	g_free(app->status);
	g_free(app->page);
	g_free(app->previous);
	g_clear_object(&app->context);
	g_free(app);
}

/* what is still running: cards, the query, a ':' command */
guint
ticker_tui_app_count_loading(
	TickerTuiApp *app
){
	guint count = 0;
	guint i;

	for (i = 0; i < app->cards->len; i++)
		count += ((Card *)g_ptr_array_index(app->cards, i))->loading ? 1 : 0;
	return count + (app->query_loading ? 1 : 0) + (app->command_running ? 1 : 0) +
		(g_strcmp0(app->page, "chat") == 0 ? ticker_tui_chat_count_loading(app->chat) : 0);
}

gboolean
ticker_tui_app_wants_quit(
	TickerTuiApp *app
){
	return app->quit;
}

const gchar *
ticker_tui_app_get_status(
	TickerTuiApp *app
){
	return app->status;
}

void
ticker_tui_app_set_redraw(
	TickerTuiApp *app,
	GSourceFunc   redraw_func,
	gpointer      data
){
	app->redraw = redraw_func;
	app->redraw_data = data;
}
