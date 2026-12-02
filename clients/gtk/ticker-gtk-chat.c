/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-gtk-chat.c - the Chat page: sessions with a CLI agent that looks
 * things up and acts in libreticker.
 *
 * Left: the sessions, the most recent first, with a spinner on one whose
 * agent is answering. Right: the session's settings (agent, model, effort,
 * permission) as drop-downs, the transcript (markdown, the tools the agent
 * used folded away, images inline) and the composer (text, attachments:
 * files, the clipboard, a picture of the page shown before Chat, the
 * desktop through the screenshot portal; Send, or Stop while it answers).
 *
 * Everything goes through the library: sessions and settings through the
 * chat.* commands, turns through the context's TickerChatAgent (whose
 * steps stream into a live card). The transcript is rebuilt from the store
 * whenever the chat changes; a running turn's card is put back on top of
 * it, so another client's turn shows here too.
 */

#include <string.h>

#include "ticker-gtk.h"

/* the largest thumbnail in the transcript */
#define THUMB_WIDTH  (460)
#define THUMB_HEIGHT (320)

typedef struct
{
	GtkWidget      *root;            /* the page itself (it owns this) */
	TickerContext  *context;
	gint64          session;         /* shown, 0 for none */
	gboolean        filling;         /* the drop-downs are being set, not chosen */
	guint           loading;         /* model lists in flight */
	guint           models_asked;    /* which model list is the latest asked for */
	GCancellable   *cancellable;     /* this page's async work */
	gulong          event_handler;
	gulong          started_handler;

	GtkWidget      *sessions;        /* GtkListBox */
	GtkWidget      *title;
	GtkWidget      *provider;        /* GtkDropDown */
	GtkWidget      *model;
	GtkWidget      *effort;
	GtkWidget      *effort_box;      /* the effort with its caption, hidden when none is taken */
	GtkWidget      *permission;
	GtkWidget      *transcript;      /* GtkBox of message cards */
	GtkWidget      *scroller;
	GtkWidget      *empty;           /* shown when there is nothing to say yet */
	GtkWidget      *chips;           /* attachments waiting to be sent */
	GtkWidget      *text;            /* GtkTextView */
	GtkWidget      *send;
	GtkWidget      *stop;
	GtkWidget      *desktop;
	GtkWidget      *status;

	GPtrArray      *providers;       /* TickerChatProvider, as in the provider drop-down */
	GStrv           models;          /* as in the model drop-down, without "Other…" */
	GPtrArray      *pending;         /* TickerChatImage: attachments not sent yet */

	TickerChatTurn *turn;            /* the shown session's running turn */
	gulong          step_handler;
	gulong          finished_handler;
	GtkWidget      *live_text;       /* its card's answer so far */
	GtkWidget      *live_steps;      /* its card's steps */
} ChatPage;

static const gchar * const permission_nicks[] = { "read", "changes", "all", NULL };

static void fill_settings(ChatPage *page);
static void show_session(ChatPage *page, gint64 id);

/* ---------------------------------------------------------------------------
 * Commands, asynchronously
 * ------------------------------------------------------------------------- */

typedef void (*Answered)(ChatPage *page, TickerCommandResult *result, const GError *error);

typedef struct
{
	GtkWidget *root;     /* the page; the call is dropped once it is gone */
	Answered   answered;
} Call;

static ChatPage *
page_of(
	GtkWidget *root
){
	return g_object_get_data(G_OBJECT(root), "ticker-chat");
}

static void
call_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Call *call = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	ChatPage *page;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	page = call->root != NULL ? page_of(call->root) : NULL;
	if (page != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		if (call->answered != NULL)
			call->answered(page, answer, error);
		else if (error != NULL)
			ticker_gtk_window_toast(ticker_gtk_window_of(call->root), error->message);
	}
	if (call->root != NULL)
		g_object_remove_weak_pointer(G_OBJECT(call->root), (gpointer *)&call->root);
	g_free(call);
}

/* runs @request; @answered (or a toast on failure) when it is done */
static void
run(
	ChatPage             *page,
	GtkWidget            *root,
	TickerCommandRequest *request,
	Answered              answered
){
	Call *call = g_new0(Call, 1);

	call->root = root;
	call->answered = answered;
	g_object_add_weak_pointer(G_OBJECT(root), (gpointer *)&call->root);
	ticker_context_invoke_async(page->context, request, page->cancellable, call_done, call);
}

/* the page's root widget */
static GtkWidget *
root_of(
	ChatPage *page
){
	return page->root;
}

/* ---------------------------------------------------------------------------
 * Message cards
 * ------------------------------------------------------------------------- */

static GtkWidget *
markdown_label(
	const gchar *markdown
){
	g_autofree gchar *markup = ticker_markdown_to_pango(markdown);
	GtkWidget *label = gtk_label_new(NULL);

	gtk_label_set_markup(GTK_LABEL(label), markup);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	return label;
}

/* the steps worth showing, folded: "Used 2 tools" */
static GtkWidget *
steps_view(
	GPtrArray *steps
){
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *expander;
	guint tools = 0;
	guint i;

	for (i = 0; i < steps->len; i++) {
		TickerChatStep *step = g_ptr_array_index(steps, i);
		g_autofree gchar *line = NULL;
		GtkWidget *label;

		switch (step->kind) {
		case TICKER_CHAT_STEP_TOOL:
			tools++;
			line = g_strdup_printf("▸ %s %s", step->name != NULL ? step->name : "tool", step->text);
			break;
		case TICKER_CHAT_STEP_TOOL_RESULT:
			line = g_strdup_printf("   ↳ %s", step->text);
			break;
		case TICKER_CHAT_STEP_THINKING:
			line = g_strdup_printf("… %s", step->text);
			break;
		case TICKER_CHAT_STEP_STATUS:
		case TICKER_CHAT_STEP_ERROR:
			line = g_strdup_printf("• %s", step->text);
			break;
		case TICKER_CHAT_STEP_TEXT:
			continue;
		}
		label = gtk_label_new(line);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_label_set_wrap(GTK_LABEL(label), TRUE);
		gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
		gtk_label_set_selectable(GTK_LABEL(label), TRUE);
		gtk_widget_add_css_class(label, "ticker-chat-step");
		gtk_box_append(GTK_BOX(box), label);
	}
	if (gtk_widget_get_first_child(box) == NULL) {
		g_object_ref_sink(box);
		g_object_unref(box);
		return NULL;
	}
	{
		g_autofree gchar *title = tools > 0 ? g_strdup_printf("Used %u libreticker tool%s", tools,
			tools == 1 ? "" : "s") : g_strdup("How it got there");

		expander = gtk_expander_new(title);
	}
	gtk_widget_add_css_class(expander, "ticker-chat-steps");
	gtk_expander_set_child(GTK_EXPANDER(expander), box);
	return expander;
}

static void
on_image_clicked(
	GtkGestureClick *gesture,
	gint             presses,
	gdouble          x,
	gdouble          y,
	gpointer         user_data
){
	GtkWidget *picture = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	const gchar *path = user_data;
	AdwDialog *dialog;
	GtkWidget *large;
	GtkWidget *scroller;

	(void)presses;
	(void)x;
	(void)y;
	/* the image at its size, in a dialog of the window (never a window of its own) */
	dialog = adw_dialog_new();
	adw_dialog_set_title(dialog, "Image");
	adw_dialog_set_content_width(dialog, 1000);
	adw_dialog_set_content_height(dialog, 720);
	large = gtk_picture_new_for_filename(path);
	gtk_picture_set_can_shrink(GTK_PICTURE(large), TRUE);
	gtk_picture_set_content_fit(GTK_PICTURE(large), GTK_CONTENT_FIT_CONTAIN);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), large);
	adw_dialog_set_child(dialog, scroller);
	adw_dialog_present(dialog, picture);
}

/* a thumbnail of an image file, at most THUMB_WIDTH x THUMB_HEIGHT */
static GtkWidget *
thumbnail(
	TickerChatAttachment *attachment
){
	GtkWidget *picture;
	GtkGesture *click;
	gint width = attachment->width > 0 ? attachment->width : THUMB_WIDTH;
	gint height = attachment->height > 0 ? attachment->height : THUMB_HEIGHT;
	gdouble scale = MIN(1.0, MIN((gdouble)THUMB_WIDTH / width, (gdouble)THUMB_HEIGHT / height));

	picture = gtk_picture_new_for_filename(attachment->path);
	gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
	gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
	gtk_widget_set_size_request(picture, MAX(48, (gint)(width * scale)), MAX(48, (gint)(height * scale)));
	gtk_widget_set_halign(picture, GTK_ALIGN_START);
	gtk_widget_add_css_class(picture, "ticker-chat-image");
	gtk_widget_set_tooltip_text(picture, attachment->name);
	gtk_widget_set_cursor_from_name(picture, "zoom-in");
	click = gtk_gesture_click_new();
	g_signal_connect_data(click, "released", G_CALLBACK(on_image_clicked), g_strdup(attachment->path),
		(GClosureNotify)(void (*)(void))g_free, 0);
	gtk_widget_add_controller(picture, GTK_EVENT_CONTROLLER(click));
	return picture;
}

/* "You · 14:02" / "Claude Code · 14:02 · $0.0123" */
static gchar *
meta_line(
	ChatPage          *page,
	TickerChatMessage *message,
	const gchar       *agent
){
	g_autoptr(GDateTime) when = g_date_time_new_from_unix_local_usec(message->created);
	g_autofree gchar *time = when != NULL ? g_date_time_format(when, "%b %e, %H:%M") : g_strdup("");
	const gchar *who = message->role == TICKER_CHAT_ROLE_USER ? "You" :
		message->role == TICKER_CHAT_ROLE_ERROR ? "Not answered" : agent;

	(void)page;
	if (message->cost_micros >= 0)
		return g_strdup_printf("%s · %s · $%.4f", who, time, message->cost_micros / 1e6);
	return g_strdup_printf("%s · %s", who, time);
}

static GtkWidget *
card_new(
	TickerChatRole role
){
	GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

	gtk_widget_add_css_class(card, "ticker-chat-message");
	gtk_widget_add_css_class(card, role == TICKER_CHAT_ROLE_USER ? "ticker-chat-user" :
		role == TICKER_CHAT_ROLE_ERROR ? "ticker-chat-error" : "ticker-chat-assistant");
	gtk_widget_set_halign(card, role == TICKER_CHAT_ROLE_USER ? GTK_ALIGN_END : GTK_ALIGN_FILL);
	if (role == TICKER_CHAT_ROLE_USER)
		gtk_widget_set_margin_start(card, 80);
	return card;
}

static void
append_message(
	ChatPage          *page,
	TickerChatMessage *message,
	const gchar       *agent
){
	g_autofree gchar *meta = meta_line(page, message, agent);
	g_autoptr(GPtrArray) steps = ticker_chat_steps_from_json(message->steps);
	GtkWidget *card = card_new(message->role);
	GtkWidget *label;
	GtkWidget *folded;
	guint i;

	label = gtk_label_new(meta);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "ticker-chat-meta");
	gtk_box_append(GTK_BOX(card), label);
	folded = message->role != TICKER_CHAT_ROLE_USER ? steps_view(steps) : NULL;
	if (folded != NULL)
		gtk_box_append(GTK_BOX(card), folded);
	if (*message->text != '\0')
		gtk_box_append(GTK_BOX(card), message->role == TICKER_CHAT_ROLE_USER ? markdown_label(message->text) :
			markdown_label(message->text));
	for (i = 0; i < message->attachments->len; i++)
		gtk_box_append(GTK_BOX(card), thumbnail(g_ptr_array_index(message->attachments, i)));
	gtk_box_append(GTK_BOX(page->transcript), card);
}

/* ---------------------------------------------------------------------------
 * The running turn
 * ------------------------------------------------------------------------- */

static void
scroll_to_end(
	ChatPage *page
){
	GtkAdjustment *adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(page->scroller));

	gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment));
}

/* after the next layout, when the transcript's height is known */
static gboolean
scroll_idle(
	gpointer user_data
){
	ChatPage *page = page_of(user_data);

	if (page != NULL)
		scroll_to_end(page);
	return G_SOURCE_REMOVE;
}

static void
scroll_later(
	ChatPage *page
){
	g_idle_add_full(G_PRIORITY_LOW, scroll_idle, g_object_ref(page->root), g_object_unref);
}

static void
set_running(
	ChatPage *page,
	gboolean  running
){
	gtk_widget_set_visible(page->send, !running);
	gtk_widget_set_visible(page->stop, running);
	gtk_label_set_text(GTK_LABEL(page->status), running ? "The agent is answering…" : "");
}

static void
render_live(
	ChatPage *page
){
	g_autoptr(GtkWidget) folded = NULL;
	GtkWidget *child;
	const gchar *text;

	if (page->turn == NULL || page->live_text == NULL)
		return;
	text = ticker_chat_turn_get_text(page->turn);
	if (*text != '\0') {
		g_autofree gchar *markup = ticker_markdown_to_pango(text);

		gtk_label_set_markup(GTK_LABEL(page->live_text), markup);
	}
	while ((child = gtk_widget_get_first_child(page->live_steps)) != NULL)
		gtk_box_remove(GTK_BOX(page->live_steps), child);
	child = steps_view(ticker_chat_turn_get_steps(page->turn));
	if (child != NULL) {
		gtk_expander_set_expanded(GTK_EXPANDER(child), TRUE);
		gtk_box_append(GTK_BOX(page->live_steps), child);
	}
}

static void
on_step(
	TickerChatTurn *turn,
	TickerChatStep *step,
	gpointer        user_data
){
	ChatPage *page = user_data;

	(void)turn;
	(void)step;
	render_live(page);
	scroll_to_end(page);
}

static void
release_turn(
	ChatPage *page
){
	if (page->turn == NULL)
		return;
	g_signal_handler_disconnect(page->turn, page->step_handler);
	g_signal_handler_disconnect(page->turn, page->finished_handler);
	g_clear_object(&page->turn);
	page->live_text = NULL;
	page->live_steps = NULL;
}

static void
on_turn_finished(
	TickerChatTurn *turn,
	gpointer        user_data
){
	ChatPage *page = user_data;

	(void)turn;
	release_turn(page);
	set_running(page, FALSE);
	/* the answer is stored: the store's change redraws the transcript */
}

/* follows @turn in a live card under the transcript */
static void
follow_turn(
	ChatPage       *page,
	TickerChatTurn *turn
){
	g_autoptr(TickerChatSession) session = NULL;
	GtkWidget *card;
	GtkWidget *meta;
	GtkWidget *spinner;
	GtkWidget *header;

	release_turn(page);
	page->turn = g_object_ref(turn);
	page->step_handler = g_signal_connect(turn, "step", G_CALLBACK(on_step), page);
	page->finished_handler = g_signal_connect(turn, "finished", G_CALLBACK(on_turn_finished), page);
	session = ticker_chat_store_get_session(ticker_context_get_chat_store(page->context), page->session, NULL);

	card = card_new(TICKER_CHAT_ROLE_ASSISTANT);
	gtk_widget_add_css_class(card, "ticker-chat-live");
	header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	spinner = gtk_spinner_new();
	gtk_spinner_start(GTK_SPINNER(spinner));
	meta = gtk_label_new("Answering…");
	gtk_widget_add_css_class(meta, "ticker-chat-meta");
	gtk_box_append(GTK_BOX(header), spinner);
	gtk_box_append(GTK_BOX(header), meta);
	gtk_box_append(GTK_BOX(card), header);
	page->live_steps = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(card), page->live_steps);
	page->live_text = markdown_label("");
	gtk_box_append(GTK_BOX(card), page->live_text);
	gtk_box_append(GTK_BOX(page->transcript), card);
	set_running(page, TRUE);
	render_live(page);
	(void)session;
}

/* ---------------------------------------------------------------------------
 * The transcript and the sessions
 * ------------------------------------------------------------------------- */

static const gchar *
agent_label(
	ChatPage    *page,
	const gchar *provider
){
	guint i;

	for (i = 0; i < page->providers->len; i++) {
		TickerChatProvider *each = g_ptr_array_index(page->providers, i);

		if (g_strcmp0(each->id, provider) == 0)
			return each->label;
	}
	return provider;
}

static void
render_transcript(
	ChatPage *page
){
	g_autoptr(TickerChatSession) session = NULL;
	g_autoptr(GPtrArray) messages = NULL;
	TickerChatTurn *running;
	GtkWidget *child;
	guint i;

	release_turn(page);
	while ((child = gtk_widget_get_first_child(page->transcript)) != NULL)
		gtk_box_remove(GTK_BOX(page->transcript), child);
	if (page->session > 0) {
		session = ticker_chat_store_get_session(ticker_context_get_chat_store(page->context), page->session, NULL);
		messages = session != NULL ? ticker_chat_store_list_messages(ticker_context_get_chat_store(page->context),
			page->session, NULL) : NULL;
	}
	gtk_widget_set_visible(page->empty, messages == NULL || messages->len == 0);
	gtk_label_set_text(GTK_LABEL(page->title), session != NULL ? session->title : "New chat");
	for (i = 0; messages != NULL && i < messages->len; i++)
		append_message(page, g_ptr_array_index(messages, i), agent_label(page, session->provider));

	/* a turn running in it, from here or another client */
	running = page->session > 0 ? ticker_chat_agent_get_turn(ticker_context_get_chat_agent(page->context),
		page->session) : NULL;
	if (running != NULL) {
		gtk_widget_set_visible(page->empty, FALSE);
		follow_turn(page, running);
	} else {
		set_running(page, FALSE);
	}
	scroll_later(page);
}

static GtkWidget *
session_row(
	ChatPage          *page,
	TickerChatSession *session
){
	g_autoptr(GDateTime) when = g_date_time_new_from_unix_local_usec(session->updated);
	g_autofree gchar *time = when != NULL ? g_date_time_format(when, "%b %e, %H:%M") : g_strdup("");
	g_autofree gchar *subtitle = g_strdup_printf("%s%s%s · %s", agent_label(page, session->provider),
		session->model != NULL ? " · " : "", session->model != NULL ? session->model : "", time);
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *title = gtk_label_new(session->title);
	GtkWidget *sub = gtk_label_new(subtitle);

	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(sub, "ticker-chat-meta");
	gtk_box_append(GTK_BOX(texts), title);
	gtk_box_append(GTK_BOX(texts), sub);
	gtk_widget_set_hexpand(texts, TRUE);
	gtk_box_append(GTK_BOX(box), texts);
	if (ticker_chat_agent_get_turn(ticker_context_get_chat_agent(page->context), session->id) != NULL) {
		GtkWidget *spinner = gtk_spinner_new();

		gtk_spinner_start(GTK_SPINNER(spinner));
		gtk_box_append(GTK_BOX(box), spinner);
	}
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data(G_OBJECT(row), "ticker-session", GINT_TO_POINTER((gint)session->id));
	return row;
}

static void
fill_sessions(
	ChatPage *page
){
	g_autoptr(GPtrArray) sessions = ticker_chat_store_list_sessions(ticker_context_get_chat_store(page->context),
		NULL);
	GtkWidget *child;
	gboolean found = FALSE;
	guint i;

	page->filling = TRUE;
	while ((child = gtk_widget_get_first_child(page->sessions)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(page->sessions), child);
	for (i = 0; sessions != NULL && i < sessions->len; i++) {
		TickerChatSession *session = g_ptr_array_index(sessions, i);
		GtkWidget *row = session_row(page, session);

		gtk_list_box_append(GTK_LIST_BOX(page->sessions), row);
		if (session->id == page->session) {
			gtk_list_box_select_row(GTK_LIST_BOX(page->sessions), GTK_LIST_BOX_ROW(row));
			found = TRUE;
		}
	}
	page->filling = FALSE;
	/* the session shown is gone (deleted elsewhere): the newest instead */
	if (!found && page->session > 0)
		page->session = 0;
	if (page->session == 0 && sessions != NULL && sessions->len > 0)
		show_session(page, ((TickerChatSession *)g_ptr_array_index(sessions, 0))->id);
}

static void
show_session(
	ChatPage *page,
	gint64    id
){
	GtkListBoxRow *row;
	gint i;

	page->session = id;
	page->filling = TRUE;
	for (i = 0; (row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(page->sessions), i)) != NULL; i++)
		if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "ticker-session")) == id)
			gtk_list_box_select_row(GTK_LIST_BOX(page->sessions), row);
	page->filling = FALSE;
	fill_settings(page);
	render_transcript(page);
}

static void
on_session_selected(
	GtkListBox    *list,
	GtkListBoxRow *row,
	gpointer       user_data
){
	ChatPage *page = user_data;
	gint64 id;

	(void)list;
	if (page->filling || row == NULL)
		return;
	id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "ticker-session"));
	if (id != page->session)
		show_session(page, id);
}

/* the chat changed (here, in a command, in another client): read it again */
static void
on_context_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	ChatPage *page = user_data;

	(void)context;
	if (event->kind != TICKER_EVENT_DATA_CHANGED || g_strcmp0(event->detail, "chat") != 0)
		return;
	fill_sessions(page);
	/* a running turn's card is kept: only a finished turn redraws */
	if (page->turn == NULL)
		render_transcript(page);
}

/* a turn started elsewhere in this session: follow it */
static void
on_turn_started(
	TickerChatAgent *agent,
	TickerChatTurn  *turn,
	gpointer         user_data
){
	ChatPage *page = user_data;

	(void)agent;
	fill_sessions(page);
	if (ticker_chat_turn_get_session_id(turn) == page->session && page->turn == NULL) {
		render_transcript(page);
	}
}

/* ---------------------------------------------------------------------------
 * The settings drop-downs
 * ------------------------------------------------------------------------- */

static void
set_dropdown_items(
	GtkWidget           *dropdown,
	const gchar * const *items
){
	g_autoptr(GtkStringList) list = gtk_string_list_new(items);

	gtk_drop_down_set_model(GTK_DROP_DOWN(dropdown), G_LIST_MODEL(list));
}

static guint
index_of(
	const gchar * const *items,
	const gchar         *item
){
	guint i;

	for (i = 0; items != NULL && items[i] != NULL; i++)
		if (g_strcmp0(items[i], item) == 0)
			return i;
	return GTK_INVALID_LIST_POSITION;
}

static TickerChatProvider *
current_provider(
	ChatPage *page
){
	guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(page->provider));

	return selected < page->providers->len ? g_ptr_array_index(page->providers, selected) : NULL;
}

typedef struct
{
	GtkWidget *root;
	guint      asked;   /* page->models_asked when this list was asked for */
} ModelsCall;

static void
models_listed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ModelsCall *call = user_data;
	g_auto(GStrv) models = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = NULL;
	ChatPage *page;
	guint asked = call->asked;

	(void)source;
	models = ticker_chat_list_models_finish(result, &error);
	page = page_of(call->root);
	g_object_unref(call->root);
	g_free(call);
	if (page == NULL || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	page->loading--;
	/* another session (or agent) was chosen since: this list is not its */
	if (asked != page->models_asked)
		return;
	g_strfreev(page->models);
	page->models = models != NULL ? g_steal_pointer(&models) : g_new0(gchar *, 1);
	session = page->session > 0 ? ticker_chat_store_get_session(ticker_context_get_chat_store(page->context),
		page->session, NULL) : NULL;

	/* the models, the session's own one (if the list lacks it), "Other…" */
	page->filling = TRUE;
	{
		g_autoptr(GStrvBuilder) items = g_strv_builder_new();
		g_auto(GStrv) all = NULL;
		guint selected;

		g_strv_builder_addv(items, (const gchar **)page->models);
		if (session != NULL && session->model != NULL &&
		    !g_strv_contains((const gchar * const *)page->models, session->model)) {
			g_auto(GStrv) with = NULL;
			g_autoptr(GStrvBuilder) more = g_strv_builder_new();

			g_strv_builder_addv(more, (const gchar **)page->models);
			g_strv_builder_add(more, session->model);
			with = g_strv_builder_end(more);
			g_strfreev(page->models);
			page->models = g_steal_pointer(&with);
			g_strv_builder_add(items, session->model);
		}
		g_strv_builder_add(items, "Other…");
		all = g_strv_builder_end(items);
		set_dropdown_items(page->model, (const gchar * const *)all);
		selected = session != NULL && session->model != NULL ?
			index_of((const gchar * const *)page->models, session->model) : 0;
		gtk_drop_down_set_selected(GTK_DROP_DOWN(page->model), selected != GTK_INVALID_LIST_POSITION ? selected : 0);
	}
	page->filling = FALSE;
}

/* the drop-downs from the shown session (or the defaults for a new one) */
static void
fill_settings(
	ChatPage *page
){
	g_autoptr(TickerChatSession) session = NULL;
	TickerChatProvider *provider;
	const gchar *provider_id;
	const gchar *effort;
	const gchar *permission;
	guint i;

	session = page->session > 0 ? ticker_chat_store_get_session(ticker_context_get_chat_store(page->context),
		page->session, NULL) : NULL;
	provider_id = session != NULL ? session->provider :
		ticker_config_get_chat_default(ticker_context_get_config(page->context), "provider");
	effort = session != NULL ? session->effort :
		ticker_config_get_chat_default(ticker_context_get_config(page->context), "effort");
	permission = session != NULL ? permission_nicks[session->permission] :
		ticker_config_get_chat_default(ticker_context_get_config(page->context), "permission");

	page->filling = TRUE;
	for (i = 0; i < page->providers->len; i++)
		if (g_strcmp0(((TickerChatProvider *)g_ptr_array_index(page->providers, i))->id, provider_id) == 0)
			gtk_drop_down_set_selected(GTK_DROP_DOWN(page->provider), i);
	provider = current_provider(page);

	/* effort: "default" and what the agent takes; hidden when it takes none */
	if (provider != NULL && provider->efforts[0] != NULL) {
		g_autoptr(GStrvBuilder) items = g_strv_builder_new();
		g_auto(GStrv) all = NULL;
		guint selected;

		g_strv_builder_add(items, "default");
		g_strv_builder_addv(items, (const gchar **)provider->efforts);
		all = g_strv_builder_end(items);
		set_dropdown_items(page->effort, (const gchar * const *)all);
		selected = effort != NULL ? index_of((const gchar * const *)all, effort) : 0;
		gtk_drop_down_set_selected(GTK_DROP_DOWN(page->effort), selected != GTK_INVALID_LIST_POSITION ? selected : 0);
		gtk_widget_set_visible(page->effort_box, TRUE);
	} else {
		gtk_widget_set_visible(page->effort_box, FALSE);
	}
	gtk_drop_down_set_selected(GTK_DROP_DOWN(page->permission), MAX(0, (gint)index_of(permission_nicks, permission)));
	{
		const gchar *placeholder[] = { provider != NULL ? provider->default_model : "default", NULL };

		set_dropdown_items(page->model, placeholder);
	}
	page->filling = FALSE;

	/* the models, asked of ai-glib */
	if (provider != NULL) {
		ModelsCall *call = g_new0(ModelsCall, 1);

		call->root = g_object_ref(root_of(page));
		call->asked = ++page->models_asked;
		page->loading++;
		ticker_chat_list_models_async(provider->id, page->cancellable, models_listed, call);
	}
}

static void
settings_saved(
	ChatPage                  *page,
	TickerCommandResult       *result,
	const GError              *error
){
	(void)result;
	if (error != NULL) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), error->message);
		fill_settings(page);
	}
}

/* one setting of the shown session, through chat.set */
static void
save_setting(
	ChatPage    *page,
	const gchar *name,
	const gchar *value
){
	g_autoptr(TickerCommandRequest) request = NULL;

	if (page->filling || page->session == 0)
		return;
	request = ticker_command_request_new("chat.set");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_int(request, "session", page->session);
	ticker_command_request_set_text(request, name, value);
	run(page, root_of(page), request, settings_saved);
}

static void
on_provider_chosen(
	GObject    *dropdown,
	GParamSpec *pspec,
	gpointer    user_data
){
	ChatPage *page = user_data;
	TickerChatProvider *provider = current_provider(page);

	(void)dropdown;
	(void)pspec;
	if (page->filling || provider == NULL)
		return;
	if (page->session == 0) {
		fill_settings(page);
		return;
	}
	save_setting(page, "provider", provider->id);
}

static void
other_model_chosen(
	AdwAlertDialog *dialog,
	gchar          *response,
	gpointer        user_data
){
	ChatPage *page = page_of(user_data);
	GtkWidget *entry = adw_alert_dialog_get_extra_child(dialog);

	if (page == NULL)
		return;
	if (g_strcmp0(response, "use") == 0 && *gtk_editable_get_text(GTK_EDITABLE(entry)) != '\0')
		save_setting(page, "model", gtk_editable_get_text(GTK_EDITABLE(entry)));
	else
		fill_settings(page);
}

static void
on_model_chosen(
	GObject    *dropdown,
	GParamSpec *pspec,
	gpointer    user_data
){
	ChatPage *page = user_data;
	guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown));

	(void)pspec;
	if (page->filling || page->models == NULL)
		return;
	/* "Other…": a model the list does not know */
	if (selected >= g_strv_length(page->models)) {
		AdwDialog *dialog = adw_alert_dialog_new("Another model", "The model's name, as the agent knows it.");
		GtkWidget *entry = gtk_entry_new();

		adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "use", "Use", NULL);
		adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "use");
		adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), entry);
		gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
		g_signal_connect_object(dialog, "response", G_CALLBACK(other_model_chosen), root_of(page), 0);
		adw_dialog_present(dialog, root_of(page));
		return;
	}
	/* the first is the default: no model of its own */
	save_setting(page, "model", selected == 0 ? "" : page->models[selected]);
}

static void
on_effort_chosen(
	GObject    *dropdown,
	GParamSpec *pspec,
	gpointer    user_data
){
	ChatPage *page = user_data;
	GtkStringObject *item = gtk_drop_down_get_selected_item(GTK_DROP_DOWN(dropdown));
	const gchar *effort = item != NULL ? gtk_string_object_get_string(item) : "default";

	(void)pspec;
	save_setting(page, "effort", g_strcmp0(effort, "default") == 0 ? "" : effort);
}

static void
on_permission_chosen(
	GObject    *dropdown,
	GParamSpec *pspec,
	gpointer    user_data
){
	ChatPage *page = user_data;
	guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown));

	(void)pspec;
	if (selected < G_N_ELEMENTS(permission_nicks) - 1)
		save_setting(page, "permission", permission_nicks[selected]);
}

/* ---------------------------------------------------------------------------
 * Attachments
 * ------------------------------------------------------------------------- */

static void fill_chips(ChatPage *page);

static void
on_chip_removed(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "ticker-index"));

	if (index < page->pending->len)
		g_ptr_array_remove_index(page->pending, index);
	fill_chips(page);
}

static void
fill_chips(
	ChatPage *page
){
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(page->chips)) != NULL)
		gtk_box_remove(GTK_BOX(page->chips), child);
	for (i = 0; i < page->pending->len; i++) {
		TickerChatImage *image = g_ptr_array_index(page->pending, i);
		g_autoptr(GdkTexture) texture = gdk_texture_new_from_bytes(image->data, NULL);
		GtkWidget *chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
		GtkWidget *picture = texture != NULL ? gtk_picture_new_for_paintable(GDK_PAINTABLE(texture)) :
			gtk_image_new_from_icon_name("image-x-generic-symbolic");
		GtkWidget *name = gtk_label_new(image->name);
		GtkWidget *remove = gtk_button_new_from_icon_name("window-close-symbolic");

		gtk_widget_set_size_request(picture, 40, 32);
		if (GTK_IS_PICTURE(picture))
			gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
		gtk_label_set_max_width_chars(GTK_LABEL(name), 18);
		gtk_widget_add_css_class(remove, "flat");
		gtk_widget_add_css_class(remove, "circular");
		gtk_widget_set_tooltip_text(remove, "Do not send it");
		g_object_set_data(G_OBJECT(remove), "ticker-index", GUINT_TO_POINTER(i));
		g_signal_connect(remove, "clicked", G_CALLBACK(on_chip_removed), page);
		gtk_widget_add_css_class(chip, "ticker-chat-chip");
		gtk_box_append(GTK_BOX(chip), picture);
		gtk_box_append(GTK_BOX(chip), name);
		gtk_box_append(GTK_BOX(chip), remove);
		gtk_box_append(GTK_BOX(page->chips), chip);
	}
	gtk_widget_set_visible(page->chips, page->pending->len > 0);
}

/* queues @image when it may be sent, else says why */
static void
attach(
	ChatPage        *page,
	TickerChatImage *image
){
	g_autoptr(GError) error = NULL;

	if (!ticker_chat_image_check(image, &error)) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), error->message);
		ticker_chat_image_free(image);
		return;
	}
	g_ptr_array_add(page->pending, image);
	fill_chips(page);
}

static void
attach_texture(
	ChatPage    *page,
	GdkTexture  *texture,
	const gchar *what
){
	g_autoptr(GBytes) png = gdk_texture_save_to_png_bytes(texture);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree gchar *stamp = g_date_time_format(now, "%Y-%m-%d-%H%M%S");
	g_autofree gchar *name = g_strdup_printf("%s-%s.png", what, stamp);

	attach(page, ticker_chat_image_new(name, "image/png", png));
}

static void
files_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	g_autoptr(GListModel) files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), result, NULL);
	ChatPage *page = page_of(root);
	guint i;

	g_object_unref(root);
	for (i = 0; page != NULL && files != NULL && i < g_list_model_get_n_items(files); i++) {
		g_autoptr(GFile) file = g_list_model_get_item(files, i);
		g_autofree gchar *path = g_file_get_path(file);
		g_autoptr(GError) error = NULL;
		TickerChatImage *image = path != NULL ? ticker_chat_image_new_from_file(path, &error) : NULL;

		if (image == NULL)
			ticker_gtk_window_toast(ticker_gtk_window_of(root), error != NULL ? error->message :
				"that file cannot be read");
		else
			attach(page, image);
	}
}

static void
on_attach(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
	g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

	(void)button;
	gtk_file_filter_set_name(filter, "Images");
	gtk_file_filter_add_mime_type(filter, "image/png");
	gtk_file_filter_add_mime_type(filter, "image/jpeg");
	gtk_file_filter_add_mime_type(filter, "image/gif");
	gtk_file_filter_add_mime_type(filter, "image/webp");
	g_list_store_append(filters, filter);
	gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
	gtk_file_dialog_set_title(dialog, "Attach images");
	gtk_file_dialog_open_multiple(dialog, GTK_WINDOW(ticker_gtk_window_of(root_of(page))), page->cancellable,
		files_chosen, g_object_ref(root_of(page)));
}

static void
clipboard_read(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	g_autoptr(GdkTexture) texture = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), result, NULL);
	ChatPage *page = page_of(root);

	if (page != NULL) {
		if (texture != NULL)
			attach_texture(page, texture, "pasted");
		else
			ticker_gtk_window_toast(ticker_gtk_window_of(root), "the clipboard holds no image");
	}
	g_object_unref(root);
}

static void
on_paste(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;

	(void)button;
	gdk_clipboard_read_texture_async(gtk_widget_get_clipboard(root_of(page)), page->cancellable, clipboard_read,
		g_object_ref(root_of(page)));
}

/* the page shown before Chat, as the window pictured it on leaving it */
static void
on_this_page(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	const gchar *title = NULL;
	GdkTexture *texture = ticker_gtk_window_get_previous_page_shot(ticker_gtk_window_of(root_of(page)), &title);

	(void)button;
	if (texture == NULL) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), "open a page first, then come back to the chat");
		return;
	}
	attach_texture(page, texture, title != NULL ? title : "page");
}

/* the desktop, through org.freedesktop.portal.Screenshot */
typedef struct
{
	GtkWidget       *root;
	GDBusConnection *bus;
	guint            subscription;
} Portal;

static void
portal_free(
	Portal *portal
){
	if (portal->subscription != 0)
		g_dbus_connection_signal_unsubscribe(portal->bus, portal->subscription);
	g_clear_object(&portal->bus);
	g_clear_object(&portal->root);
	g_free(portal);
}

static void
on_portal_response(
	GDBusConnection *connection,
	const gchar     *sender,
	const gchar     *path,
	const gchar     *interface,
	const gchar     *signal,
	GVariant        *parameters,
	gpointer         user_data
){
	Portal *portal = user_data;
	g_autoptr(GVariant) results = NULL;
	ChatPage *page = page_of(portal->root);
	const gchar *uri = NULL;
	guint32 response;

	(void)connection;
	(void)sender;
	(void)path;
	(void)interface;
	(void)signal;
	g_variant_get(parameters, "(u@a{sv})", &response, &results);
	if (page != NULL && response == 0 && g_variant_lookup(results, "uri", "&s", &uri)) {
		g_autofree gchar *file = g_filename_from_uri(uri, NULL, NULL);
		g_autoptr(GError) error = NULL;
		TickerChatImage *image = file != NULL ? ticker_chat_image_new_from_file(file, &error) : NULL;

		if (image != NULL)
			attach(page, image);
		else
			ticker_gtk_window_toast(ticker_gtk_window_of(portal->root), error != NULL ? error->message :
				"the screenshot cannot be read");
	} else if (page != NULL && response != 1) {
		ticker_gtk_window_toast(ticker_gtk_window_of(portal->root), "no screenshot was taken");
	}
	portal_free(portal);
}

static void
portal_called(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Portal *portal = user_data;
	g_autoptr(GVariant) reply = NULL;
	g_autoptr(GError) error = NULL;

	reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
	if (reply == NULL) {
		if (page_of(portal->root) != NULL)
			ticker_gtk_window_toast(ticker_gtk_window_of(portal->root), "no screenshot portal answers on this "
				"desktop");
		portal_free(portal);
	}
}

static void
on_desktop(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *token = g_strdup_printf("libreticker%u", g_random_int());
	g_autofree gchar *sender = NULL;
	g_autofree gchar *request_path = NULL;
	GVariantBuilder options;
	Portal *portal;

	(void)button;
	portal = g_new0(Portal, 1);
	portal->root = g_object_ref(root_of(page));
	portal->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
	if (portal->bus == NULL) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), "no session bus for the screenshot portal");
		portal_free(portal);
		return;
	}
	/* the request object the portal will answer on, known before calling */
	sender = g_strdup(g_dbus_connection_get_unique_name(portal->bus) + 1);
	g_strdelimit(sender, ".", '_');
	request_path = g_strdup_printf("/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
	portal->subscription = g_dbus_connection_signal_subscribe(portal->bus, "org.freedesktop.portal.Desktop",
		"org.freedesktop.portal.Request", "Response", request_path, NULL, G_DBUS_SIGNAL_FLAGS_NO_MATCH_RULE,
		on_portal_response, portal, NULL);
	g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token));
	g_variant_builder_add(&options, "{sv}", "interactive", g_variant_new_boolean(TRUE));
	g_dbus_connection_call(portal->bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
		"org.freedesktop.portal.Screenshot", "Screenshot", g_variant_new("(sa{sv})", "", &options), NULL,
		G_DBUS_CALL_FLAGS_NONE, -1, NULL, portal_called, portal);
}

/* ---------------------------------------------------------------------------
 * Sending
 * ------------------------------------------------------------------------- */

static void
turn_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autoptr(GError) error = NULL;
	ChatPage *page;

	answer = ticker_chat_agent_send_finish(TICKER_CHAT_AGENT(source), result, &error);
	page = page_of(root);
	if (page != NULL && error != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		ticker_gtk_window_toast(ticker_gtk_window_of(root), error->message);
	g_object_unref(root);
}

static void
send_in(
	ChatPage *page
){
	GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->text));
	GtkTextIter start;
	GtkTextIter end;
	g_autofree gchar *text = NULL;
	g_autofree gchar *trimmed = NULL;
	g_autoptr(GPtrArray) images = page->pending;
	TickerChatTurn *turn;

	gtk_text_buffer_get_bounds(buffer, &start, &end);
	text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
	trimmed = g_strstrip(g_strdup(text));
	if (*trimmed == '\0' && images->len == 0) {
		page->pending = g_steal_pointer(&images);
		return;
	}
	page->pending = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	gtk_text_buffer_set_text(buffer, "", -1);
	fill_chips(page);
	ticker_chat_agent_send_async(ticker_context_get_chat_agent(page->context), page->session, text, images, NULL,
		turn_done, g_object_ref(root_of(page)));
	turn = ticker_chat_agent_get_turn(ticker_context_get_chat_agent(page->context), page->session);
	if (turn != NULL) {
		render_transcript(page);
		scroll_to_end(page);
	}
}

static void
session_made_then_send(
	ChatPage            *page,
	TickerCommandResult *result,
	const GError        *error
){
	if (error != NULL) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), error->message);
		return;
	}
	page->session = lql_value_get_int(lql_record_get(ticker_command_result_get_record(result), "session"));
	fill_sessions(page);
	send_in(page);
}

/* a new session from the drop-downs' choices */
static TickerCommandRequest *
new_session_request(
	ChatPage *page
){
	TickerCommandRequest *request = ticker_command_request_new("chat.new");
	TickerChatProvider *provider = current_provider(page);
	guint permission = gtk_drop_down_get_selected(GTK_DROP_DOWN(page->permission));

	ticker_command_request_set_origin(request, "gtk");
	if (provider != NULL)
		ticker_command_request_set_text(request, "provider", provider->id);
	if (permission < G_N_ELEMENTS(permission_nicks) - 1)
		ticker_command_request_set_text(request, "permission", permission_nicks[permission]);
	return request;
}

static void
on_send(
	GtkWidget *widget,
	gpointer   user_data
){
	ChatPage *page = user_data;

	(void)widget;
	if (page->turn != NULL)
		return;
	/* the first message makes its session */
	if (page->session == 0) {
		g_autoptr(TickerCommandRequest) request = new_session_request(page);

		run(page, root_of(page), request, session_made_then_send);
		return;
	}
	send_in(page);
}

static void
on_stop(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;

	(void)button;
	ticker_chat_agent_cancel(ticker_context_get_chat_agent(page->context), page->session);
}

/* Enter sends; Shift+Enter is a new line */
static gboolean
on_key(
	GtkEventControllerKey *controller,
	guint                  keyval,
	guint                  keycode,
	GdkModifierType        state,
	gpointer               user_data
){
	(void)controller;
	(void)keycode;
	if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && (state & GDK_SHIFT_MASK) == 0) {
		on_send(NULL, user_data);
		return TRUE;
	}
	return FALSE;
}

/* ---------------------------------------------------------------------------
 * Sessions: new, rename, delete
 * ------------------------------------------------------------------------- */

static void
session_made(
	ChatPage            *page,
	TickerCommandResult *result,
	const GError        *error
){
	if (error != NULL) {
		ticker_gtk_window_toast(ticker_gtk_window_of(root_of(page)), error->message);
		return;
	}
	page->session = lql_value_get_int(lql_record_get(ticker_command_result_get_record(result), "session"));
	fill_sessions(page);
	show_session(page, page->session);
	gtk_widget_grab_focus(page->text);
}

static void
on_new(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	g_autoptr(TickerCommandRequest) request = new_session_request(page);

	(void)button;
	run(page, root_of(page), request, session_made);
}

static void
renamed(
	AdwAlertDialog *dialog,
	gchar          *response,
	gpointer        user_data
){
	ChatPage *page = page_of(user_data);
	GtkWidget *entry = adw_alert_dialog_get_extra_child(dialog);
	g_autoptr(TickerCommandRequest) request = NULL;

	if (page == NULL || g_strcmp0(response, "rename") != 0)
		return;
	request = ticker_command_request_new("chat.rename");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_int(request, "session", page->session);
	ticker_command_request_set_text(request, "title", gtk_editable_get_text(GTK_EDITABLE(entry)));
	run(page, root_of(page), request, NULL);
}

static void
on_rename(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	AdwDialog *dialog;
	GtkWidget *entry;

	(void)button;
	if (page->session == 0)
		return;
	dialog = adw_alert_dialog_new("Rename the chat", NULL);
	entry = gtk_entry_new();
	gtk_editable_set_text(GTK_EDITABLE(entry), gtk_label_get_text(GTK_LABEL(page->title)));
	gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "rename", "Rename", NULL);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "rename");
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), entry);
	g_signal_connect_object(dialog, "response", G_CALLBACK(renamed), root_of(page), 0);
	adw_dialog_present(dialog, root_of(page));
}

static void
deleted(
	AdwAlertDialog *dialog,
	gchar          *response,
	gpointer        user_data
){
	ChatPage *page = page_of(user_data);
	g_autoptr(TickerCommandRequest) request = NULL;

	(void)dialog;
	if (page == NULL || g_strcmp0(response, "delete") != 0)
		return;
	request = ticker_command_request_new("chat.delete");
	ticker_command_request_set_origin(request, "gtk");
	ticker_command_request_set_int(request, "session", page->session);
	ticker_command_request_set_confirmed(request, TRUE);
	page->session = 0;
	run(page, root_of(page), request, NULL);
}

static void
on_delete(
	GtkButton *button,
	gpointer   user_data
){
	ChatPage *page = user_data;
	AdwDialog *dialog;

	(void)button;
	if (page->session == 0)
		return;
	dialog = adw_alert_dialog_new("Delete this chat?", "Its messages and images are deleted; this cannot be undone.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
	g_signal_connect_object(dialog, "response", G_CALLBACK(deleted), root_of(page), 0);
	adw_dialog_present(dialog, root_of(page));
}

/* ---------------------------------------------------------------------------
 * The page
 * ------------------------------------------------------------------------- */

static void
chat_page_free(
	gpointer data
){
	ChatPage *page = data;

	release_turn(page);
	if (page->cancellable != NULL)
		g_cancellable_cancel(page->cancellable);
	g_clear_object(&page->cancellable);
	if (page->event_handler != 0)
		g_signal_handler_disconnect(page->context, page->event_handler);
	if (page->started_handler != 0)
		g_signal_handler_disconnect(ticker_context_get_chat_agent(page->context), page->started_handler);
	g_clear_pointer(&page->providers, g_ptr_array_unref);
	g_clear_pointer(&page->pending, g_ptr_array_unref);
	g_strfreev(page->models);
	g_clear_object(&page->context);
	g_free(page);
}

static GtkWidget *
icon_button(
	const gchar *icon,
	const gchar *tooltip
){
	GtkWidget *button = gtk_button_new_from_icon_name(icon);

	gtk_widget_set_tooltip_text(button, tooltip);
	gtk_widget_add_css_class(button, "flat");
	return button;
}

static GtkWidget *
labelled(
	const gchar *label,
	GtkWidget   *widget
){
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *caption = gtk_label_new(label);

	gtk_label_set_xalign(GTK_LABEL(caption), 0);
	gtk_widget_add_css_class(caption, "ticker-chat-meta");
	gtk_box_append(GTK_BOX(box), caption);
	gtk_box_append(GTK_BOX(box), widget);
	return box;
}

/**
 * ticker_gtk_chat_page_new:
 * @context: the context
 *
 * Returns: (transfer floating): the Chat page
 */
GtkWidget *
ticker_gtk_chat_page_new(
	TickerContext *context
){
	ChatPage *page = g_new0(ChatPage, 1);
	GtkWidget *root;
	GtkWidget *left;
	GtkWidget *right;
	GtkWidget *header;
	GtkWidget *settings;
	GtkWidget *scroller;
	GtkWidget *clamp;
	GtkWidget *composer;
	GtkWidget *row;
	GtkWidget *buttons;
	GtkWidget *button;
	GtkWidget *text_scroller;
	GtkEventController *keys;
	g_autoptr(GStrvBuilder) labels = g_strv_builder_new();
	g_auto(GStrv) provider_labels = NULL;
	const gchar *permission_labels[] = { "Read only", "Changes", "Everything", NULL };
	guint i;

	page->context = g_object_ref(context);
	page->cancellable = g_cancellable_new();
	page->providers = ticker_chat_providers_list();
	page->pending = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);

	root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	page->root = root;
	gtk_widget_add_css_class(root, "ticker-chat");

	/* left: the sessions */
	left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_size_request(left, 260, -1);
	/* the sessions keep their width: the conversation takes the rest */
	gtk_widget_set_hexpand(left, FALSE);
	gtk_widget_add_css_class(left, "ticker-chat-sessions");
	header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_widget_set_margin_start(header, 14);
	gtk_widget_set_margin_end(header, 8);
	gtk_widget_set_margin_top(header, 10);
	gtk_widget_set_margin_bottom(header, 6);
	{
		GtkWidget *label = gtk_label_new("CHATS");

		gtk_widget_add_css_class(label, "ticker-section");
		gtk_widget_set_margin_start(label, 0);
		gtk_widget_set_margin_top(label, 0);
		gtk_widget_set_hexpand(label, TRUE);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_box_append(GTK_BOX(header), label);
	}
	button = icon_button("list-add-symbolic", "A new chat");
	g_signal_connect(button, "clicked", G_CALLBACK(on_new), page);
	gtk_box_append(GTK_BOX(header), button);
	gtk_box_append(GTK_BOX(left), header);
	page->sessions = gtk_list_box_new();
	gtk_widget_add_css_class(page->sessions, "navigation-sidebar");
	g_signal_connect(page->sessions, "row-selected", G_CALLBACK(on_session_selected), page);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), page->sessions);
	gtk_widget_set_vexpand(scroller, TRUE);
	gtk_box_append(GTK_BOX(left), scroller);
	gtk_box_append(GTK_BOX(root), left);
	gtk_box_append(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_VERTICAL));

	/* right: settings, transcript, composer */
	right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_hexpand(right, TRUE);
	settings = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_add_css_class(settings, "ticker-chat-settings");
	page->title = gtk_label_new("New chat");
	gtk_label_set_xalign(GTK_LABEL(page->title), 0);
	gtk_label_set_ellipsize(GTK_LABEL(page->title), PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(page->title, "ticker-card-title");
	gtk_widget_set_hexpand(page->title, TRUE);
	gtk_widget_set_valign(page->title, GTK_ALIGN_END);
	gtk_box_append(GTK_BOX(settings), page->title);
	for (i = 0; i < page->providers->len; i++) {
		TickerChatProvider *provider = g_ptr_array_index(page->providers, i);
		g_autofree gchar *path = ticker_chat_provider_find_executable(provider);
		g_autofree gchar *label = path != NULL ? g_strdup(provider->label) :
			g_strdup_printf("%s (not installed)", provider->label);

		g_strv_builder_add(labels, label);
	}
	provider_labels = g_strv_builder_end(labels);
	page->provider = gtk_drop_down_new_from_strings((const gchar * const *)provider_labels);
	page->model = gtk_drop_down_new_from_strings((const gchar * const[]){ "default", NULL });
	page->effort = gtk_drop_down_new_from_strings((const gchar * const[]){ "default", NULL });
	page->permission = gtk_drop_down_new_from_strings(permission_labels);
	gtk_widget_set_tooltip_text(page->provider, "The CLI agent that answers (it uses its own login)");
	gtk_widget_set_tooltip_text(page->model, "Its model");
	gtk_widget_set_tooltip_text(page->effort, "How hard it thinks");
	gtk_widget_set_tooltip_text(page->permission, "What it may do in libreticker");
	gtk_box_append(GTK_BOX(settings), labelled("AGENT", page->provider));
	gtk_box_append(GTK_BOX(settings), labelled("MODEL", page->model));
	page->effort_box = labelled("EFFORT", page->effort);
	gtk_box_append(GTK_BOX(settings), page->effort_box);
	gtk_box_append(GTK_BOX(settings), labelled("MAY", page->permission));
	g_signal_connect(page->provider, "notify::selected", G_CALLBACK(on_provider_chosen), page);
	g_signal_connect(page->model, "notify::selected", G_CALLBACK(on_model_chosen), page);
	g_signal_connect(page->effort, "notify::selected", G_CALLBACK(on_effort_chosen), page);
	g_signal_connect(page->permission, "notify::selected", G_CALLBACK(on_permission_chosen), page);
	button = icon_button("document-edit-symbolic", "Rename this chat");
	gtk_widget_set_valign(button, GTK_ALIGN_END);
	g_signal_connect(button, "clicked", G_CALLBACK(on_rename), page);
	gtk_box_append(GTK_BOX(settings), button);
	button = icon_button("user-trash-symbolic", "Delete this chat");
	gtk_widget_set_valign(button, GTK_ALIGN_END);
	g_signal_connect(button, "clicked", G_CALLBACK(on_delete), page);
	gtk_box_append(GTK_BOX(settings), button);
	gtk_box_append(GTK_BOX(right), settings);
	gtk_box_append(GTK_BOX(right), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

	page->transcript = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_top(page->transcript, 18);
	gtk_widget_set_margin_bottom(page->transcript, 18);
	page->empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(page->empty), "user-available-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(page->empty), "Ask about your money");
	adw_status_page_set_description(ADW_STATUS_PAGE(page->empty),
		"The agent looks things up in libreticker for you: “What does KO yield, and when is it next "
		"ex-dividend?”, “How far has my Bridge portfolio drifted?”, “Compare 30-30-30-10 with three-fund.” "
		"Attach a chart or a screenshot to ask about it.");
	clamp = adw_clamp_new();
	adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 900);
	{
		GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

		gtk_box_append(GTK_BOX(column), page->empty);
		gtk_box_append(GTK_BOX(column), page->transcript);
		adw_clamp_set_child(ADW_CLAMP(clamp), column);
	}
	page->scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(page->scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(page->scroller), clamp);
	gtk_widget_set_vexpand(page->scroller, TRUE);
	gtk_box_append(GTK_BOX(right), page->scroller);

	/* the composer */
	composer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_add_css_class(composer, "ticker-chat-composer");
	page->chips = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_widget_set_visible(page->chips, FALSE);
	gtk_box_append(GTK_BOX(composer), page->chips);
	page->text = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(page->text), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(page->text), 6);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(page->text), 6);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(page->text), 6);
	gtk_widget_add_css_class(page->text, "ticker-chat-input");
	keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), page);
	gtk_widget_add_controller(page->text, keys);
	text_scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(text_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(text_scroller), 160);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(text_scroller), TRUE);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(text_scroller), page->text);
	gtk_box_append(GTK_BOX(composer), text_scroller);
	buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	button = icon_button("mail-attachment-symbolic", "Attach images");
	g_signal_connect(button, "clicked", G_CALLBACK(on_attach), page);
	gtk_box_append(GTK_BOX(buttons), button);
	button = icon_button("edit-paste-symbolic", "Paste an image");
	g_signal_connect(button, "clicked", G_CALLBACK(on_paste), page);
	gtk_box_append(GTK_BOX(buttons), button);
	button = icon_button("view-paged-symbolic", "Attach a picture of the page you came from");
	g_signal_connect(button, "clicked", G_CALLBACK(on_this_page), page);
	gtk_box_append(GTK_BOX(buttons), button);
	page->desktop = icon_button("camera-photo-symbolic", "Attach a screenshot of the desktop");
	g_signal_connect(page->desktop, "clicked", G_CALLBACK(on_desktop), page);
	/* no desktop portal where the client runs headless */
	if (g_getenv("LIBRETICKER_HEADLESS") != NULL) {
		gtk_widget_set_sensitive(page->desktop, FALSE);
		gtk_widget_set_tooltip_text(page->desktop, "No screenshot portal here");
	}
	gtk_box_append(GTK_BOX(buttons), page->desktop);
	page->status = gtk_label_new("");
	gtk_widget_add_css_class(page->status, "ticker-chat-meta");
	gtk_widget_set_hexpand(page->status, TRUE);
	gtk_label_set_xalign(GTK_LABEL(page->status), 0);
	gtk_widget_set_margin_start(page->status, 8);
	gtk_box_append(GTK_BOX(buttons), page->status);
	page->stop = gtk_button_new_with_label("Stop");
	gtk_widget_add_css_class(page->stop, "destructive-action");
	gtk_widget_set_visible(page->stop, FALSE);
	g_signal_connect(page->stop, "clicked", G_CALLBACK(on_stop), page);
	gtk_box_append(GTK_BOX(buttons), page->stop);
	page->send = gtk_button_new_with_label("Send");
	gtk_widget_add_css_class(page->send, "suggested-action");
	g_signal_connect(page->send, "clicked", G_CALLBACK(on_send), page);
	gtk_box_append(GTK_BOX(buttons), page->send);
	gtk_box_append(GTK_BOX(composer), buttons);
	row = adw_clamp_new();
	adw_clamp_set_maximum_size(ADW_CLAMP(row), 900);
	adw_clamp_set_child(ADW_CLAMP(row), composer);
	gtk_widget_set_margin_start(row, 12);
	gtk_widget_set_margin_end(row, 12);
	gtk_widget_set_margin_bottom(row, 12);
	gtk_box_append(GTK_BOX(right), row);
	gtk_box_append(GTK_BOX(root), right);

	g_object_set_data_full(G_OBJECT(root), "ticker-chat", page, chat_page_free);
	page->event_handler = g_signal_connect(context, "event", G_CALLBACK(on_context_event), page);
	page->started_handler = g_signal_connect(ticker_context_get_chat_agent(context), "turn-started",
		G_CALLBACK(on_turn_started), page);

	fill_sessions(page);
	if (page->session == 0) {
		fill_settings(page);
		render_transcript(page);
	}
	return root;
}

/**
 * ticker_gtk_chat_page_is_busy:
 * @root: the Chat page
 *
 * Returns: whether it is still loading (a model list)
 */
gboolean
ticker_gtk_chat_page_is_busy(
	GtkWidget *root
){
	ChatPage *page = page_of(root);

	return page != NULL && page->loading > 0;
}

/**
 * ticker_gtk_chat_page_show_session:
 * @root: the Chat page
 * @session: a session's id
 *
 * Shows that session.
 */
void
ticker_gtk_chat_page_show_session(
	GtkWidget *root,
	gint64     session
){
	ChatPage *page = page_of(root);

	if (page != NULL && session > 0)
		show_session(page, session);
}

/**
 * ticker_gtk_chat_page_send:
 * @root: the Chat page
 * @text: what to send
 *
 * Sends @text in the shown session (a new one when there is none), as if
 * it had been typed: what --param send=TEXT does.
 */
void
ticker_gtk_chat_page_send(
	GtkWidget   *root,
	const gchar *text
){
	ChatPage *page = page_of(root);

	if (page == NULL || text == NULL)
		return;
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(page->text)), text, -1);
	on_send(NULL, page);
}
