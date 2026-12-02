/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-chat.c - the terminal's chat page: sessions on the left, the
 * transcript (the agent's markdown as text, tools as dim lines, images
 * named), and a one-line input at the bottom.
 *
 * Keys: typing goes to the input, Enter sends, Up/Down choose the session,
 * PgUp/PgDn scroll, Esc stops a running turn. ':' opens the command line
 * when the input is empty; ":chat provider X", ":chat model Y", ":chat
 * effort Z", ":chat permission read|changes|all", ":chat new", ":chat
 * attach FILE", ":chat rename TITLE", ":chat delete" act on the session
 * shown (other ":chat ..." lines are ordinary commands).
 *
 * Sessions and messages are read from the store when the chat changes; a
 * running turn (from here or another client of the same process) is drawn
 * from the agent's TickerChatTurn as it streams.
 */

#include <string.h>

#include "ticker-tui.h"

#define LIST_WIDTH (26)

static const gchar * const permissions[] = { "read", "changes", "all", NULL };

struct _TickerTuiChat
{
	TickerContext       *context;
	gboolean             unicode;
	GSourceFunc          redraw;
	TickerTuiStatusFunc  status;
	gpointer             data;
	gboolean            *alive;          /* cleared on free: late answers find nothing */

	gint64               session;
	GPtrArray           *sessions;       /* TickerChatSession, as listed */
	GPtrArray           *messages;       /* TickerChatMessage of the session shown */
	GPtrArray           *pending;        /* TickerChatImage to send */
	GString             *input;
	guint                cursor;
	gint                 scroll;         /* lines up from the bottom */
	gboolean             creating;       /* a session being made to send in */
	gchar               *queued;         /* the text sent once it is made */

	TickerChatTurn      *turn;
	gulong               step_handler;
	gulong               finished_handler;
	gulong               event_handler;
	gulong               started_handler;
};

/* ---------------------------------------------------------------------------
 * Small things
 * ------------------------------------------------------------------------- */

static void
redraw(
	TickerTuiChat *chat
){
	if (chat->redraw != NULL)
		chat->redraw(chat->data);
}

static void
say(
	TickerTuiChat  *chat,
	TickerTuiStyle  style,
	const gchar    *text
){
	if (chat->status != NULL)
		chat->status(chat->data, style, text);
}

static TickerChatSession *
current(
	TickerTuiChat *chat
){
	guint i;

	for (i = 0; chat->sessions != NULL && i < chat->sessions->len; i++)
		if (((TickerChatSession *)g_ptr_array_index(chat->sessions, i))->id == chat->session)
			return g_ptr_array_index(chat->sessions, i);
	return NULL;
}

static gchar *
provider_label(
	const gchar *id
){
	g_autoptr(TickerChatProvider) provider = ticker_chat_provider_lookup(id);

	return g_strdup(provider != NULL ? provider->label : id);
}

/* ---------------------------------------------------------------------------
 * Reading the store, following turns
 * ------------------------------------------------------------------------- */

static void
on_step(
	TickerChatTurn *turn,
	TickerChatStep *step,
	gpointer        user_data
){
	(void)turn;
	(void)step;
	redraw(user_data);
}

static void
release_turn(
	TickerTuiChat *chat
){
	if (chat->turn == NULL)
		return;
	g_signal_handler_disconnect(chat->turn, chat->step_handler);
	g_signal_handler_disconnect(chat->turn, chat->finished_handler);
	g_clear_object(&chat->turn);
}

static void
on_finished(
	TickerChatTurn *turn,
	gpointer        user_data
){
	TickerTuiChat *chat = user_data;

	(void)turn;
	release_turn(chat);
	redraw(chat);
}

/* follows the shown session's running turn, if there is one */
static void
follow(
	TickerTuiChat *chat
){
	TickerChatTurn *turn = chat->session > 0 ?
		ticker_chat_agent_get_turn(ticker_context_get_chat_agent(chat->context), chat->session) : NULL;

	if (turn == chat->turn)
		return;
	release_turn(chat);
	if (turn == NULL)
		return;
	chat->turn = g_object_ref(turn);
	chat->step_handler = g_signal_connect(turn, "step", G_CALLBACK(on_step), chat);
	chat->finished_handler = g_signal_connect(turn, "finished", G_CALLBACK(on_finished), chat);
}

static void
reload(
	TickerTuiChat *chat
){
	TickerChatStore *store = ticker_context_get_chat_store(chat->context);

	g_clear_pointer(&chat->sessions, g_ptr_array_unref);
	g_clear_pointer(&chat->messages, g_ptr_array_unref);
	chat->sessions = ticker_chat_store_list_sessions(store, NULL);
	/* the shown session gone (or none chosen): the most recent */
	if (current(chat) == NULL)
		chat->session = chat->sessions != NULL && chat->sessions->len > 0 ?
			((TickerChatSession *)g_ptr_array_index(chat->sessions, 0))->id : 0;
	if (chat->session > 0)
		chat->messages = ticker_chat_store_list_messages(store, chat->session, NULL);
	follow(chat);
}

static void
on_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	(void)context;
	if (event->kind == TICKER_EVENT_DATA_CHANGED && g_strcmp0(event->detail, "chat") == 0) {
		reload(user_data);
		redraw(user_data);
	}
}

static void
on_turn_started(
	TickerChatAgent *agent,
	TickerChatTurn  *turn,
	gpointer         user_data
){
	(void)agent;
	(void)turn;
	follow(user_data);
	redraw(user_data);
}

/* ---------------------------------------------------------------------------
 * Life
 * ------------------------------------------------------------------------- */

/**
 * ticker_tui_chat_new: (skip)
 * @context: the context
 * @unicode: whether box and arrow characters may be drawn
 * @redraw: asks for a frame
 * @status: shows a status line
 * @data: for @redraw and @status
 *
 * Returns: the chat page's state
 */
TickerTuiChat *
ticker_tui_chat_new(
	TickerContext       *context,
	gboolean             unicode,
	GSourceFunc          redraw_func,
	TickerTuiStatusFunc  status,
	gpointer             data
){
	TickerTuiChat *chat = g_new0(TickerTuiChat, 1);

	chat->context = g_object_ref(context);
	chat->unicode = unicode;
	chat->redraw = redraw_func;
	chat->status = status;
	chat->data = data;
	chat->alive = g_rc_box_new(gboolean);
	*chat->alive = TRUE;
	chat->input = g_string_new(NULL);
	chat->pending = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	chat->event_handler = g_signal_connect(context, "event", G_CALLBACK(on_event), chat);
	chat->started_handler = g_signal_connect(ticker_context_get_chat_agent(context), "turn-started",
		G_CALLBACK(on_turn_started), chat);
	reload(chat);
	return chat;
}

/**
 * ticker_tui_chat_free: (skip)
 * @chat: the chat page
 *
 * Frees it; answers still on their way are dropped.
 */
void
ticker_tui_chat_free(
	TickerTuiChat *chat
){
	if (chat == NULL)
		return;
	*chat->alive = FALSE;
	g_rc_box_release(chat->alive);
	release_turn(chat);
	g_signal_handler_disconnect(chat->context, chat->event_handler);
	g_signal_handler_disconnect(ticker_context_get_chat_agent(chat->context), chat->started_handler);
	g_clear_pointer(&chat->sessions, g_ptr_array_unref);
	g_clear_pointer(&chat->messages, g_ptr_array_unref);
	g_ptr_array_unref(chat->pending);
	g_string_free(chat->input, TRUE);
	g_free(chat->queued);
	g_clear_object(&chat->context);
	g_free(chat);
}

/**
 * ticker_tui_chat_show: (skip)
 * @chat: the chat page
 * @session: a session's id; 0 for the most recent
 *
 * Shows that session.
 */
void
ticker_tui_chat_show(
	TickerTuiChat *chat,
	gint64         session
){
	chat->session = session;
	chat->scroll = 0;
	reload(chat);
}

/* ---------------------------------------------------------------------------
 * Sending
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerTuiChat *chat;
	gboolean      *alive;
} Call;

static Call *
call_new(
	TickerTuiChat *chat
){
	Call *call = g_new0(Call, 1);

	call->chat = chat;
	call->alive = g_rc_box_acquire(chat->alive);
	return call;
}

static void
call_free(
	Call *call
){
	g_rc_box_release(call->alive);
	g_free(call);
}

/* the chat of an answer, or NULL when the page is gone */
static TickerTuiChat *
call_chat(
	Call *call
){
	return *call->alive ? call->chat : NULL;
}

static void
sent(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Call *call = user_data;
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerTuiChat *chat = call_chat(call);

	answer = ticker_chat_agent_send_finish(TICKER_CHAT_AGENT(source), result, &error);
	if (chat != NULL) {
		if (answer == NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			say(chat, TICKER_TUI_STYLE_LOSS, error->message);
		redraw(chat);
	}
	call_free(call);
}

static void
send_now(
	TickerTuiChat *chat,
	const gchar   *text
){
	g_autoptr(GPtrArray) images = chat->pending;

	chat->pending = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	chat->scroll = 0;
	ticker_chat_agent_send_async(ticker_context_get_chat_agent(chat->context), chat->session, text, images, NULL, sent,
		call_new(chat));
	reload(chat);
}

static void
session_made(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Call *call = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerTuiChat *chat = call_chat(call);
	g_autofree gchar *text = NULL;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	call_free(call);
	if (chat == NULL)
		return;
	chat->creating = FALSE;
	text = g_steal_pointer(&chat->queued);
	if (answer == NULL) {
		say(chat, TICKER_TUI_STYLE_LOSS, error->message);
		redraw(chat);
		return;
	}
	chat->session = lql_value_get_int(lql_record_get(ticker_command_result_get_record(answer), "session"));
	reload(chat);
	if (text != NULL)
		send_now(chat, text);
	redraw(chat);
}

/* a new session (the configured defaults), then @text sent in it when given */
static void
new_session(
	TickerTuiChat *chat,
	const gchar   *text
){
	g_autoptr(TickerCommandRequest) request = ticker_command_request_new("chat.new");

	ticker_command_request_set_origin(request, "tui");
	chat->creating = TRUE;
	g_free(chat->queued);
	chat->queued = g_strdup(text);
	ticker_context_invoke_async(chat->context, request, NULL, session_made, call_new(chat));
}

/**
 * ticker_tui_chat_send: (skip)
 * @chat: the chat page
 * @text: what to send
 *
 * Sends @text (and the images attached) in the shown session, making one
 * when there is none.
 */
void
ticker_tui_chat_send(
	TickerTuiChat *chat,
	const gchar   *text
){
	g_autofree gchar *trimmed = g_strstrip(g_strdup(text != NULL ? text : ""));

	if (*trimmed == '\0' && chat->pending->len == 0)
		return;
	if (chat->turn != NULL) {
		say(chat, TICKER_TUI_STYLE_WARN, "the agent is still answering: Esc stops it");
		return;
	}
	if (chat->session == 0) {
		if (!chat->creating)
			new_session(chat, trimmed);
		return;
	}
	send_now(chat, trimmed);
}

/* ---------------------------------------------------------------------------
 * Keys and ':chat' lines
 * ------------------------------------------------------------------------- */

/**
 * ticker_tui_chat_is_typing: (skip)
 * @chat: the chat page
 *
 * Returns: whether something is typed in the input (then ':' is typed too)
 */
gboolean
ticker_tui_chat_is_typing(
	TickerTuiChat *chat
){
	return chat->input->len > 0;
}

static void
step_session(
	TickerTuiChat *chat,
	gint           step
){
	guint i;

	if (chat->sessions == NULL || chat->sessions->len == 0)
		return;
	for (i = 0; i < chat->sessions->len; i++)
		if (((TickerChatSession *)g_ptr_array_index(chat->sessions, i))->id == chat->session)
			break;
	if (i == chat->sessions->len)
		i = 0;
	else if (step < 0 && i > 0)
		i--;
	else if (step > 0 && i + 1 < chat->sessions->len)
		i++;
	ticker_tui_chat_show(chat, ((TickerChatSession *)g_ptr_array_index(chat->sessions, i))->id);
}

/**
 * ticker_tui_chat_key: (skip)
 * @chat: the chat page
 * @key: a key
 *
 * Returns: whether it took the key (the app handles the others)
 */
gboolean
ticker_tui_chat_key(
	TickerTuiChat *chat,
	gunichar       key
){
	switch (key) {
	case TICKER_TUI_KEY_ENTER: {
		g_autofree gchar *text = g_strdup(chat->input->str);

		g_string_truncate(chat->input, 0);
		chat->cursor = 0;
		ticker_tui_chat_send(chat, text);
		return TRUE;
	}
	case TICKER_TUI_KEY_ESCAPE:
		if (chat->turn != NULL) {
			ticker_chat_agent_cancel(ticker_context_get_chat_agent(chat->context), chat->session);
			say(chat, TICKER_TUI_STYLE_WARN, "stopping the agent");
			return TRUE;
		}
		if (chat->input->len > 0) {
			g_string_truncate(chat->input, 0);
			chat->cursor = 0;
			return TRUE;
		}
		return FALSE;
	case TICKER_TUI_KEY_UP:
		step_session(chat, -1);
		return TRUE;
	case TICKER_TUI_KEY_DOWN:
		step_session(chat, 1);
		return TRUE;
	case TICKER_TUI_KEY_PAGE_UP:
		chat->scroll += 10;
		return TRUE;
	case TICKER_TUI_KEY_PAGE_DOWN:
		chat->scroll = MAX(0, chat->scroll - 10);
		return TRUE;
	default:
		return ticker_tui_edit_line(chat->input, &chat->cursor, key);
	}
}

static void
command_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Call *call = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(GError) error = NULL;
	TickerTuiChat *chat = call_chat(call);

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	call_free(call);
	if (chat == NULL)
		return;
	if (answer == NULL)
		say(chat, TICKER_TUI_STYLE_LOSS, error->message);
	else
		say(chat, TICKER_TUI_STYLE_GAIN, ticker_command_result_get_text(answer) != NULL ?
			ticker_command_result_get_text(answer) : "the chat is changed");
	reload(chat);
	redraw(chat);
}

/* runs a chat command on the shown session */
static void
run_on_session(
	TickerTuiChat *chat,
	const gchar   *command,
	const gchar   *name,
	const gchar   *value,
	gboolean       confirmed
){
	g_autoptr(TickerCommandRequest) request = ticker_command_request_new(command);

	ticker_command_request_set_origin(request, "tui");
	ticker_command_request_set_int(request, "session", chat->session);
	if (name != NULL)
		ticker_command_request_set_text(request, name, value);
	ticker_command_request_set_confirmed(request, confirmed);
	ticker_context_invoke_async(chat->context, request, NULL, command_done, call_new(chat));
}

/**
 * ticker_tui_chat_command: (skip)
 * @chat: the chat page
 * @words: a ':' line, split ("chat", "model", "opus")
 *
 * The ':chat' lines that act on the shown session.
 *
 * Returns: whether it was one of them
 */
gboolean
ticker_tui_chat_command(
	TickerTuiChat       *chat,
	const gchar * const *words
){
	static const gchar * const settings[] = { "provider", "model", "effort", "permission", NULL };
	const gchar *what;

	if (g_strcmp0(words[0], "chat") != 0 || words[1] == NULL)
		return FALSE;
	what = words[1];
	if (g_strcmp0(what, "new") == 0 && words[2] == NULL) {
		new_session(chat, NULL);
		return TRUE;
	}
	if (g_strcmp0(what, "attach") == 0) {
		g_autoptr(GError) error = NULL;
		TickerChatImage *image;

		if (words[2] == NULL) {
			say(chat, TICKER_TUI_STYLE_LOSS, "chat attach takes an image file");
			return TRUE;
		}
		image = ticker_chat_image_new_from_file(words[2], &error);
		if (image == NULL) {
			say(chat, TICKER_TUI_STYLE_LOSS, error->message);
			return TRUE;
		}
		g_ptr_array_add(chat->pending, image);
		say(chat, TICKER_TUI_STYLE_MUTED, "attached: it goes with the next message");
		return TRUE;
	}
	if (g_strv_contains(settings, what) || g_strcmp0(what, "rename") == 0 || g_strcmp0(what, "delete") == 0) {
		if (chat->session == 0) {
			say(chat, TICKER_TUI_STYLE_LOSS, "no chat session yet: :chat new");
			return TRUE;
		}
		if (g_strcmp0(what, "delete") == 0) {
			gboolean confirmed = words[2] != NULL && g_strcmp0(words[2], "--yes") == 0;

			if (!confirmed) {
				say(chat, TICKER_TUI_STYLE_WARN, "this deletes the session and its images: :chat delete --yes");
				return TRUE;
			}
			run_on_session(chat, "chat.delete", NULL, NULL, TRUE);
			return TRUE;
		}
		if (words[2] == NULL && g_strcmp0(what, "model") != 0 && g_strcmp0(what, "effort") != 0) {
			say(chat, TICKER_TUI_STYLE_LOSS, "give a value: :chat permission changes");
			return TRUE;
		}
		if (g_strcmp0(what, "rename") == 0) {
			g_autofree gchar *title = g_strjoinv(" ", (gchar **)words + 2);

			run_on_session(chat, "chat.rename", "title", title, FALSE);
		} else {
			/* no value: back to the default */
			run_on_session(chat, "chat.set", what, words[2] != NULL ? words[2] : "", FALSE);
		}
		return TRUE;
	}
	return FALSE;
}

/* ---------------------------------------------------------------------------
 * Drawing
 * ------------------------------------------------------------------------- */

typedef struct
{
	gchar          *text;
	TickerTuiStyle  style;
	gboolean        bold;
} Line;

static void
line_free(
	gpointer data
){
	Line *line = data;

	g_free(line->text);
	g_free(line);
}

static void
add_line(
	GPtrArray      *lines,
	const gchar    *text,
	TickerTuiStyle  style,
	gboolean        bold
){
	Line *line = g_new0(Line, 1);

	line->text = g_strdup(text);
	line->style = style;
	line->bold = bold;
	g_ptr_array_add(lines, line);
}

/* @text wrapped to @width columns (words kept whole when they fit) */
static void
add_wrapped(
	GPtrArray      *lines,
	const gchar    *text,
	gint            width,
	const gchar    *indent,
	TickerTuiStyle  style
){
	g_auto(GStrv) paragraphs = g_strsplit(text != NULL ? text : "", "\n", -1);
	guint indent_width = ticker_tui_text_width(indent);
	gint room = MAX(8, width - (gint)indent_width);
	guint p;

	for (p = 0; paragraphs[p] != NULL; p++) {
		g_auto(GStrv) words = g_strsplit(paragraphs[p], " ", -1);
		g_autoptr(GString) current = g_string_new(indent);
		guint used = 0;
		guint w;

		for (w = 0; words[w] != NULL; w++) {
			const gchar *word = words[w];
			guint size = ticker_tui_text_width(word);

			if (used > 0 && used + 1 + size > (guint)room) {
				add_line(lines, current->str, style, FALSE);
				g_string_assign(current, indent);
				used = 0;
			}
			/* a word longer than a line is cut */
			while (size > (guint)room) {
				g_autofree gchar *part = g_utf8_substring(word, 0, room);

				if (used > 0) {
					add_line(lines, current->str, style, FALSE);
					g_string_assign(current, indent);
					used = 0;
				}
				g_string_append(current, part);
				add_line(lines, current->str, style, FALSE);
				g_string_assign(current, indent);
				word = g_utf8_offset_to_pointer(word, room);
				size = ticker_tui_text_width(word);
			}
			if (used > 0) {
				g_string_append_c(current, ' ');
				used++;
			}
			g_string_append(current, word);
			used += size;
		}
		add_line(lines, current->str, style, FALSE);
	}
}

static void
add_steps(
	TickerTuiChat *chat,
	GPtrArray     *lines,
	GPtrArray     *steps,
	gint           width
){
	guint i;

	for (i = 0; i < steps->len; i++) {
		TickerChatStep *step = g_ptr_array_index(steps, i);
		g_autofree gchar *line = NULL;

		switch (step->kind) {
		case TICKER_CHAT_STEP_TOOL:
			line = g_strdup_printf("%s %s %s", chat->unicode ? "▸" : ">", step->name != NULL ? step->name : "tool",
				step->text);
			break;
		case TICKER_CHAT_STEP_TOOL_RESULT:
			line = g_strdup_printf("  %s %s", chat->unicode ? "↳" : "=", step->text);
			break;
		case TICKER_CHAT_STEP_THINKING:
			line = g_strdup_printf("%s %s", chat->unicode ? "…" : "...", step->text);
			break;
		case TICKER_CHAT_STEP_STATUS:
		case TICKER_CHAT_STEP_ERROR:
			line = g_strdup_printf("* %s", step->text);
			break;
		case TICKER_CHAT_STEP_TEXT:
			continue;
		}
		{
			g_autofree gchar *fitted = ticker_tui_fit(line, (guint)MAX(8, width - 2), chat->unicode);
			g_autofree gchar *indented = g_strconcat("  ", fitted, NULL);

			add_line(lines, indented, TICKER_TUI_STYLE_MUTED, FALSE);
		}
	}
}

static void
add_message(
	TickerTuiChat     *chat,
	GPtrArray         *lines,
	TickerChatMessage *message,
	const gchar       *agent,
	gint               width
){
	g_autoptr(GDateTime) when = g_date_time_new_from_unix_local_usec(message->created);
	g_autofree gchar *time = when != NULL ? g_date_time_format(when, "%b %e %H:%M") : g_strdup("");
	g_autofree gchar *header = NULL;
	g_autofree gchar *text = ticker_markdown_to_text(message->text);
	guint i;

	if (message->role == TICKER_CHAT_ROLE_USER)
		header = g_strdup_printf("You · %s", time);
	else if (message->role == TICKER_CHAT_ROLE_ERROR)
		header = g_strdup_printf("Not answered · %s", time);
	else if (message->cost_micros >= 0)
		header = g_strdup_printf("%s · %s · $%.4f", agent, time, message->cost_micros / 1e6);
	else
		header = g_strdup_printf("%s · %s", agent, time);
	/* a plain terminal gets a plain separator */
	if (!chat->unicode) {
		g_auto(GStrv) parts = g_strsplit(header, " · ", -1);

		g_free(header);
		header = g_strjoinv(" - ", parts);
	}
	add_line(lines, header, message->role == TICKER_CHAT_ROLE_USER ? TICKER_TUI_STYLE_ACCENT :
		message->role == TICKER_CHAT_ROLE_ERROR ? TICKER_TUI_STYLE_LOSS : TICKER_TUI_STYLE_TITLE, TRUE);
	if (message->role == TICKER_CHAT_ROLE_ASSISTANT || message->role == TICKER_CHAT_ROLE_ERROR) {
		g_autoptr(GPtrArray) steps = ticker_chat_steps_from_json(message->steps);

		add_steps(chat, lines, steps, width);
	}
	if (*text != '\0')
		add_wrapped(lines, text, width, "  ", message->role == TICKER_CHAT_ROLE_ERROR ? TICKER_TUI_STYLE_LOSS :
			TICKER_TUI_STYLE_NORMAL);
	for (i = 0; i < message->attachments->len; i++) {
		TickerChatAttachment *image = g_ptr_array_index(message->attachments, i);
		g_autofree gchar *line = image->width > 0 ?
			g_strdup_printf("  [image: %s %dx%d]", image->name, image->width, image->height) :
			g_strdup_printf("  [image: %s]", image->name);

		add_line(lines, line, TICKER_TUI_STYLE_ACCENT, FALSE);
	}
	add_line(lines, "", TICKER_TUI_STYLE_NORMAL, FALSE);
}

static void
draw_sessions(
	TickerTuiChat *chat,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           height
){
	guint i;

	ticker_tui_grid_text(grid, x + 1, y, LIST_WIDTH - 1, "CHATS", TICKER_TUI_STYLE_MUTED, TRUE);
	if (chat->sessions == NULL || chat->sessions->len == 0) {
		ticker_tui_grid_text(grid, x + 1, y + 2, LIST_WIDTH - 2, "none yet", TICKER_TUI_STYLE_MUTED, FALSE);
		return;
	}
	for (i = 0; i < chat->sessions->len && (gint)(i * 2) < height - 3; i++) {
		TickerChatSession *session = g_ptr_array_index(chat->sessions, i);
		gboolean shown = session->id == chat->session;
		gboolean running = ticker_chat_agent_get_turn(ticker_context_get_chat_agent(chat->context), session->id) != NULL;
		g_autofree gchar *agent = provider_label(session->provider);
		g_autofree gchar *title = g_strdup_printf("%s%s", running ? "* " : "", session->title);
		g_autofree gchar *fitted = ticker_tui_fit(title, LIST_WIDTH - 2, chat->unicode);
		g_autofree gchar *sub = ticker_tui_fit(agent, LIST_WIDTH - 3, chat->unicode);
		gint row = y + 2 + (gint)(i * 2);

		if (shown)
			ticker_tui_grid_fill(grid, x, row, LIST_WIDTH, 2, ' ', TICKER_TUI_STYLE_SELECTED);
		ticker_tui_grid_text(grid, x + 1, row, LIST_WIDTH - 2, fitted, shown ? TICKER_TUI_STYLE_SELECTED :
			TICKER_TUI_STYLE_NORMAL, shown);
		ticker_tui_grid_text(grid, x + 2, row + 1, LIST_WIDTH - 3, sub, shown ? TICKER_TUI_STYLE_SELECTED :
			TICKER_TUI_STYLE_MUTED, FALSE);
	}
}

/**
 * ticker_tui_chat_draw: (skip)
 * @chat: the chat page
 * @grid: the frame
 * @x: where
 * @y: where
 * @width: its width
 * @height: its height
 *
 * Draws the chat page.
 */
void
ticker_tui_chat_draw(
	TickerTuiChat *chat,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
){
	g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(line_free);
	TickerChatSession *session = current(chat);
	g_autofree gchar *agent = session != NULL ? provider_label(session->provider) : NULL;
	gint list = width >= 70 ? LIST_WIDTH : 0;
	gint main_x = x + list + (list > 0 ? 1 : 0);
	gint main_width = width - (main_x - x);
	gint input_rows = chat->pending->len > 0 ? 4 : 3;
	gint room = height - 2 - input_rows;
	gint first;
	guint i;

	if (list > 0)
		draw_sessions(chat, grid, x, y, height);

	/* the session: its title and settings */
	if (session != NULL) {
		g_autofree gchar *settings = g_strdup_printf("%s · %s · effort %s · may %s", agent,
			session->model != NULL ? session->model : "default model", session->effort != NULL ? session->effort :
			"default", permissions[session->permission]);

		ticker_tui_grid_text(grid, main_x + 1, y, main_width - 2, session->title, TICKER_TUI_STYLE_TITLE, TRUE);
		ticker_tui_grid_text(grid, main_x + 1, y + 1, main_width - 2, settings, TICKER_TUI_STYLE_MUTED, FALSE);
	} else {
		ticker_tui_grid_text(grid, main_x + 1, y, main_width - 2, "Chat", TICKER_TUI_STYLE_TITLE, TRUE);
		ticker_tui_grid_text(grid, main_x + 1, y + 1, main_width - 2,
			"Ask the agent about your money; it looks things up in libreticker.", TICKER_TUI_STYLE_MUTED, FALSE);
	}

	/* the transcript, then a running turn */
	for (i = 0; chat->messages != NULL && i < chat->messages->len; i++)
		add_message(chat, lines, g_ptr_array_index(chat->messages, i), agent, main_width - 2);
	if (chat->turn != NULL) {
		g_autofree gchar *header = g_strdup_printf("%s · answering ... (Esc stops it)", agent != NULL ? agent : "agent");
		g_autofree gchar *text = ticker_markdown_to_text(ticker_chat_turn_get_text(chat->turn));

		add_line(lines, header, TICKER_TUI_STYLE_WARN, TRUE);
		add_steps(chat, lines, ticker_chat_turn_get_steps(chat->turn), main_width - 2);
		if (*text != '\0')
			add_wrapped(lines, text, main_width - 2, "  ", TICKER_TUI_STYLE_NORMAL);
	}
	if (lines->len == 0)
		add_wrapped(lines, "No messages yet. Type below and press Enter. Up and Down choose a session; "
			":chat new starts another, :chat model, :chat effort and :chat permission change this one, "
			":chat attach FILE sends an image with the next message.", main_width - 2, "  ", TICKER_TUI_STYLE_MUTED);

	/* the end of the transcript, scrolled up by PgUp */
	chat->scroll = MIN(chat->scroll, MAX(0, (gint)lines->len - room));
	first = MAX(0, (gint)lines->len - room - chat->scroll);
	for (i = (guint)first; i < lines->len && (gint)(i - (guint)first) < room; i++) {
		Line *line = g_ptr_array_index(lines, i);

		ticker_tui_grid_text(grid, main_x + 1, y + 3 + (gint)(i - (guint)first), main_width - 2, line->text, line->style,
			line->bold);
	}

	/* the input, and what goes with it */
	if (chat->pending->len > 0) {
		g_autoptr(GString) names = g_string_new("with: ");

		for (i = 0; i < chat->pending->len; i++)
			g_string_append_printf(names, "%s%s", i > 0 ? ", " : "",
				((TickerChatImage *)g_ptr_array_index(chat->pending, i))->name);
		ticker_tui_grid_text(grid, main_x + 1, y + height - 4, main_width - 2, names->str, TICKER_TUI_STYLE_ACCENT,
			FALSE);
	}
	ticker_tui_grid_box(grid, main_x, y + height - 3, main_width, 3, chat->turn != NULL ? TICKER_TUI_STYLE_BORDER :
		TICKER_TUI_STYLE_FOCUS, chat->unicode);
	ticker_tui_draw_editor(grid, main_x + 2, y + height - 2, main_width - 4, "> ", chat->input, chat->cursor);
}

/**
 * ticker_tui_chat_count_loading: (skip)
 * @chat: the chat page
 *
 * Returns: 1 while a session is being made or a turn runs in the shown session
 */
guint
ticker_tui_chat_count_loading(
	TickerTuiChat *chat
){
	return chat->creating || chat->turn != NULL ? 1 : 0;
}
