/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-agent.c - one chat turn with a CLI agent (see
 * ticker-chat-agent.h).
 *
 * A turn, step by step:
 *   1. refuse a second turn on a session that has one running;
 *   2. store the person's message and images (so they are kept even if the
 *      agent fails);
 *   3. build the session's CLI client (ai-glib): model, effort, a
 *      per-session working directory, the agent's own session resumed;
 *   4. add libreticker-mcp to it as an MCP server, written in that CLI's
 *      own config format (ai_mcp_config_endpoint_for()), with the session's
 *      permission as --allow; for Claude Code, allow only its tools;
 *   5. stream: every event becomes a TickerChatTurn::step;
 *   6. store the answer (or what went wrong) with the steps, remember the
 *      agent's session id for next time, and finish.
 * When the agent cannot resume (a new session, a provider changed), the
 * conversation so far is put in front of the message, so it keeps its
 * context.
 */

#include <string.h>

#include <json-glib/json-glib.h>

#include "ticker.h"
#include "ticker-chat-private.h"
#include "../config/ticker-yaml-private.h"

/* what the MCP server's tools are called inside Claude Code */
#define MCP_SERVER_NAME "libreticker"
#define MCP_TOOL_PREFIX "mcp__libreticker__"

/* the conversation carried into an agent that cannot resume, at most */
#define CONTEXT_MESSAGES (20)
#define CONTEXT_CHARS    (16000)

/* a turn's default deadline */
#define DEFAULT_TIMEOUT (30 * 60)

/* the built-in tools Claude Code is denied besides not being allowed */
#define CLAUDE_DENIED "Bash,Edit,Write,MultiEdit,NotebookEdit,WebFetch,WebSearch,Task"

G_DEFINE_ENUM_TYPE(TickerChatStepKind, ticker_chat_step_kind,
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_TEXT, "text"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_THINKING, "thinking"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_TOOL, "tool"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_TOOL_RESULT, "tool-result"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_STATUS, "status"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_STEP_ERROR, "error"))

G_DEFINE_BOXED_TYPE(TickerChatStep, ticker_chat_step, ticker_chat_step_copy, ticker_chat_step_free)

/* ===========================================================================
 * Steps
 * ========================================================================= */

/**
 * ticker_chat_step_new:
 * @kind: what it is
 * @name: (nullable): the tool's name
 * @text: (nullable): its text
 *
 * Returns: (transfer full): a step
 */
TickerChatStep *
ticker_chat_step_new(
	TickerChatStepKind  kind,
	const gchar        *name,
	const gchar        *text
){
	TickerChatStep *self = g_new0(TickerChatStep, 1);

	self->kind = kind;
	self->name = g_strdup(name);
	self->text = g_strdup(text != NULL ? text : "");
	return self;
}

/**
 * ticker_chat_step_copy:
 * @self: a step
 *
 * Returns: (transfer full): a copy
 */
TickerChatStep *
ticker_chat_step_copy(
	const TickerChatStep *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return ticker_chat_step_new(self->kind, self->name, self->text);
}

/**
 * ticker_chat_step_free:
 * @self: a step
 *
 * Frees it.
 */
void
ticker_chat_step_free(
	TickerChatStep *self
){
	if (self == NULL)
		return;
	g_free(self->name);
	g_free(self->text);
	g_free(self);
}

/* the steps worth keeping, as the JSON a message stores */
static gchar *
steps_to_json(
	GPtrArray *steps
){
	g_autoptr(JsonBuilder) builder = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	guint i;

	json_builder_begin_array(builder);
	for (i = 0; i < steps->len; i++) {
		TickerChatStep *step = g_ptr_array_index(steps, i);

		json_builder_begin_object(builder);
		json_builder_set_member_name(builder, "kind");
		json_builder_add_string_value(builder, ticker_enum_to_nick(TICKER_TYPE_CHAT_STEP_KIND, step->kind));
		if (step->name != NULL) {
			json_builder_set_member_name(builder, "name");
			json_builder_add_string_value(builder, step->name);
		}
		json_builder_set_member_name(builder, "text");
		json_builder_add_string_value(builder, step->text);
		json_builder_end_object(builder);
	}
	json_builder_end_array(builder);
	root = json_builder_get_root(builder);
	return json_to_string(root, FALSE);
}

/**
 * ticker_chat_steps_from_json:
 * @json: (nullable): a message's steps
 *
 * Returns: (transfer full) (element-type TickerChatStep): the steps; none
 *   for %NULL or JSON that is not a list of steps
 */
GPtrArray *
ticker_chat_steps_from_json(
	const gchar *json
){
	GPtrArray *steps = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_step_free);
	g_autoptr(JsonNode) root = NULL;
	JsonArray *array;
	guint i;

	if (json == NULL || (root = json_from_string(json, NULL)) == NULL || !JSON_NODE_HOLDS_ARRAY(root))
		return steps;
	array = json_node_get_array(root);
	for (i = 0; i < json_array_get_length(array); i++) {
		JsonNode *node = json_array_get_element(array, i);
		JsonObject *object;
		gint kind = 0;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		object = json_node_get_object(node);
		if (!ticker_enum_from_nick(TICKER_TYPE_CHAT_STEP_KIND, json_object_get_string_member_with_default(object,
				"kind", ""), &kind))
			continue;
		g_ptr_array_add(steps, ticker_chat_step_new((TickerChatStepKind)kind,
			json_object_get_string_member_with_default(object, "name", NULL),
			json_object_get_string_member_with_default(object, "text", "")));
	}
	return steps;
}

/* ===========================================================================
 * TickerChatTurn
 * ========================================================================= */

struct _TickerChatTurn
{
	GObject parent_instance;

	gint64        session_id;
	GString      *text;
	GPtrArray    *steps;        /* what the answer is stored with: no text deltas */
	gboolean      running;
	gboolean      closed;       /* stopped by ticker_chat_agent_stop_all(): its end is already kept */
	GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE(TickerChatTurn, ticker_chat_turn, G_TYPE_OBJECT)

enum
{
	TURN_STEP,
	TURN_FINISHED,
	N_TURN_SIGNALS
};

static guint turn_signals[N_TURN_SIGNALS];

static void
ticker_chat_turn_finalize(
	GObject *object
){
	TickerChatTurn *self = TICKER_CHAT_TURN(object);

	g_string_free(self->text, TRUE);
	g_ptr_array_unref(self->steps);
	g_clear_object(&self->cancellable);

	G_OBJECT_CLASS(ticker_chat_turn_parent_class)->finalize(object);
}

static void
ticker_chat_turn_class_init(
	TickerChatTurnClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_chat_turn_finalize;

	/**
	 * TickerChatTurn::step:
	 * @self: the turn
	 * @step: what the agent just did
	 *
	 * A step: a piece of answer text, a tool called, a status.
	 */
	turn_signals[TURN_STEP] = g_signal_new("step", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, TICKER_TYPE_CHAT_STEP);

	/**
	 * TickerChatTurn::finished:
	 * @self: the turn
	 *
	 * The turn is over (answered, failed or cancelled); its messages are
	 * stored.
	 */
	turn_signals[TURN_FINISHED] = g_signal_new("finished", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
		NULL, G_TYPE_NONE, 0);
}

static void
ticker_chat_turn_init(
	TickerChatTurn *self
){
	self->text = g_string_new(NULL);
	self->steps = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_step_free);
	self->cancellable = g_cancellable_new();
	self->running = TRUE;
}

/**
 * ticker_chat_turn_get_session_id:
 * @self: a turn
 *
 * Returns: its session's id
 */
gint64
ticker_chat_turn_get_session_id(
	TickerChatTurn *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_TURN(self), 0);

	return self->session_id;
}

/**
 * ticker_chat_turn_get_text:
 * @self: a turn
 *
 * Returns: (transfer none): the answer so far
 */
const gchar *
ticker_chat_turn_get_text(
	TickerChatTurn *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_TURN(self), NULL);

	return self->text->str;
}

/**
 * ticker_chat_turn_get_steps:
 * @self: a turn
 *
 * Returns: (transfer none) (element-type TickerChatStep): the steps so far,
 *   without the text (see ticker_chat_turn_get_text())
 */
GPtrArray *
ticker_chat_turn_get_steps(
	TickerChatTurn *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_TURN(self), NULL);

	return self->steps;
}

/**
 * ticker_chat_turn_is_running:
 * @self: a turn
 *
 * Returns: whether it is still going
 */
gboolean
ticker_chat_turn_is_running(
	TickerChatTurn *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_TURN(self), FALSE);

	return self->running;
}

/**
 * ticker_chat_turn_cancel:
 * @self: a turn
 *
 * Stops it: the agent's process is killed and "Stopped." is stored.
 */
void
ticker_chat_turn_cancel(
	TickerChatTurn *self
){
	g_return_if_fail(TICKER_IS_CHAT_TURN(self));

	g_cancellable_cancel(self->cancellable);
}

/* records a step and announces it; text deltas are only announced */
static void
turn_step(
	TickerChatTurn     *self,
	TickerChatStepKind  kind,
	const gchar        *name,
	const gchar        *text
){
	g_autoptr(TickerChatStep) step = ticker_chat_step_new(kind, name, text);
	TickerChatStep *last = self->steps->len > 0 ? g_ptr_array_index(self->steps, self->steps->len - 1) : NULL;

	if (kind == TICKER_CHAT_STEP_TEXT) {
		g_string_append(self->text, step->text);
	} else if (kind == TICKER_CHAT_STEP_THINKING && last != NULL && last->kind == TICKER_CHAT_STEP_THINKING) {
		/* reasoning streams too: one step for one stretch of it */
		gchar *joined = g_strconcat(last->text, step->text, NULL);

		g_free(last->text);
		last->text = joined;
	} else {
		g_ptr_array_add(self->steps, ticker_chat_step_copy(step));
	}
	g_signal_emit(self, turn_signals[TURN_STEP], 0, step);
}

/* ===========================================================================
 * TickerChatAgent
 * ========================================================================= */

struct _TickerChatAgent
{
	GObject parent_instance;

	TickerChatStore *store;
	TickerConfig    *config;
	guint            timeout;
	GHashTable      *turns;     /* session id -> TickerChatTurn, while running */
};

G_DEFINE_FINAL_TYPE(TickerChatAgent, ticker_chat_agent, G_TYPE_OBJECT)

enum
{
	AGENT_TURN_STARTED,
	AGENT_TURN_FINISHED,
	N_AGENT_SIGNALS
};

static guint agent_signals[N_AGENT_SIGNALS];

static void
ticker_chat_agent_dispose(
	GObject *object
){
	TickerChatAgent *self = TICKER_CHAT_AGENT(object);

	ticker_chat_agent_stop_all(self);
	g_clear_object(&self->store);
	g_clear_object(&self->config);

	G_OBJECT_CLASS(ticker_chat_agent_parent_class)->dispose(object);
}

/**
 * ticker_chat_agent_stop_all:
 * @self: the agent
 *
 * Stops every running turn now (their agents' processes are killed) and
 * notes in each session that libreticker closed while the agent answered:
 * for a program about to exit, whose turns would otherwise never end.
 */
void
ticker_chat_agent_stop_all(
	TickerChatAgent *self
){
	GHashTableIter iter;
	gpointer turn;

	g_return_if_fail(TICKER_IS_CHAT_AGENT(self));

	if (self->turns == NULL)
		return;
	g_hash_table_iter_init(&iter, self->turns);
	while (g_hash_table_iter_next(&iter, NULL, &turn)) {
		TickerChatMessage *note = NULL;

		TICKER_CHAT_TURN(turn)->closed = TRUE;
		TICKER_CHAT_TURN(turn)->running = FALSE;
		ticker_chat_turn_cancel(turn);
		if (self->store != NULL)
			note = ticker_chat_store_add_message(self->store, TICKER_CHAT_TURN(turn)->session_id,
				TICKER_CHAT_ROLE_ERROR, "Stopped: libreticker was closed while the agent answered.", NULL, -1, NULL,
				NULL);
		if (note != NULL)
			ticker_chat_message_unref(note);
	}
	g_hash_table_remove_all(self->turns);
}

static void
ticker_chat_agent_finalize(
	GObject *object
){
	g_hash_table_unref(TICKER_CHAT_AGENT(object)->turns);

	G_OBJECT_CLASS(ticker_chat_agent_parent_class)->finalize(object);
}

static void
ticker_chat_agent_class_init(
	TickerChatAgentClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_chat_agent_dispose;
	G_OBJECT_CLASS(klass)->finalize = ticker_chat_agent_finalize;

	/**
	 * TickerChatAgent::turn-started:
	 * @self: the agent
	 * @turn: the turn
	 *
	 * A turn began; connect to its #TickerChatTurn::step to follow it.
	 */
	agent_signals[AGENT_TURN_STARTED] = g_signal_new("turn-started", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
		NULL, NULL, NULL, G_TYPE_NONE, 1, TICKER_TYPE_CHAT_TURN);

	/**
	 * TickerChatAgent::turn-finished:
	 * @self: the agent
	 * @turn: the turn
	 *
	 * A turn ended. The agent may have changed data through libreticker-mcp
	 * (another process), so what is shown should be read again.
	 */
	agent_signals[AGENT_TURN_FINISHED] = g_signal_new("turn-finished", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
		NULL, NULL, NULL, G_TYPE_NONE, 1, TICKER_TYPE_CHAT_TURN);
}

static void
ticker_chat_agent_init(
	TickerChatAgent *self
){
	self->timeout = DEFAULT_TIMEOUT;
	self->turns = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_object_unref);
}

/**
 * ticker_chat_agent_new:
 * @store: the chat store
 * @config: the configuration (its database and file are handed to the
 *   MCP server)
 *
 * Returns: (transfer full): the agent runner
 */
TickerChatAgent *
ticker_chat_agent_new(
	TickerChatStore *store,
	TickerConfig    *config
){
	TickerChatAgent *self;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(store), NULL);
	g_return_val_if_fail(TICKER_IS_CONFIG(config), NULL);

	self = g_object_new(TICKER_TYPE_CHAT_AGENT, NULL);
	self->store = g_object_ref(store);
	self->config = g_object_ref(config);
	return self;
}

/**
 * ticker_chat_agent_get_timeout:
 * @self: the agent
 *
 * Returns: the seconds a turn may take
 */
guint
ticker_chat_agent_get_timeout(
	TickerChatAgent *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_AGENT(self), 0);

	return self->timeout;
}

/**
 * ticker_chat_agent_set_timeout:
 * @self: the agent
 * @seconds: the seconds a turn may take (30 minutes by default); 0 for no
 *   limit
 *
 * Sets the deadline after which a turn's agent is killed.
 */
void
ticker_chat_agent_set_timeout(
	TickerChatAgent *self,
	guint            seconds
){
	g_return_if_fail(TICKER_IS_CHAT_AGENT(self));

	self->timeout = seconds;
}

/**
 * ticker_chat_agent_find_mcp_server:
 *
 * Where libreticker-mcp is: $LIBRETICKER_MCP when set, else beside the
 * running program, else in the directory it was installed to, else on
 * PATH.
 *
 * Returns: (transfer full) (nullable): its path, %NULL when not found
 */
gchar *
ticker_chat_agent_find_mcp_server(
	void
){
	const gchar *forced = g_getenv("LIBRETICKER_MCP");
	g_autofree gchar *self_exe = NULL;
	g_autofree gchar *beside = NULL;

	if (forced != NULL && *forced != '\0')
		return g_file_test(forced, G_FILE_TEST_IS_EXECUTABLE) ? g_strdup(forced) : NULL;
	self_exe = g_file_read_link("/proc/self/exe", NULL);
	if (self_exe != NULL) {
		g_autofree gchar *dir = g_path_get_dirname(self_exe);

		beside = g_build_filename(dir, "libreticker-mcp", NULL);
		if (g_file_test(beside, G_FILE_TEST_IS_EXECUTABLE))
			return g_steal_pointer(&beside);
	}
#ifdef TICKER_BINDIR
	{
		g_autofree gchar *installed = g_build_filename(TICKER_BINDIR, "libreticker-mcp", NULL);

		if (g_file_test(installed, G_FILE_TEST_IS_EXECUTABLE))
			return g_steal_pointer(&installed);
	}
#endif
	return g_find_program_in_path("libreticker-mcp");
}

/**
 * ticker_chat_agent_get_turn:
 * @self: the agent
 * @session_id: a session's id
 *
 * Returns: (transfer none) (nullable): the turn running on it, if any
 */
TickerChatTurn *
ticker_chat_agent_get_turn(
	TickerChatAgent *self,
	gint64           session_id
){
	g_return_val_if_fail(TICKER_IS_CHAT_AGENT(self), NULL);

	return g_hash_table_lookup(self->turns, &session_id);
}

/**
 * ticker_chat_agent_cancel:
 * @self: the agent
 * @session_id: a session's id
 *
 * Returns: whether a turn was running on it (and is now stopping)
 */
gboolean
ticker_chat_agent_cancel(
	TickerChatAgent *self,
	gint64           session_id
){
	TickerChatTurn *turn;

	g_return_val_if_fail(TICKER_IS_CHAT_AGENT(self), FALSE);

	turn = g_hash_table_lookup(self->turns, &session_id);
	if (turn == NULL)
		return FALSE;
	ticker_chat_turn_cancel(turn);
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * A turn's work
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerChatAgent   *agent;
	TickerChatTurn    *turn;
	TickerChatSession *session;
	AiCliClient       *client;
	AiAgentEndpoint   *endpoint;
	AiMessage         *message;     /* kept while the agent reads it */
	gulong             event_handler;
	gulong             cancel_handler;
	GCancellable      *caller_cancellable;
} TurnJob;

static void
turn_job_free(
	TurnJob *job
){
	if (job->client != NULL) {
		if (job->event_handler != 0)
			g_signal_handler_disconnect(job->client, job->event_handler);
		if (job->endpoint != NULL)
			ai_tool_endpoint_consumer_clear(AI_TOOL_ENDPOINT_CONSUMER(job->client), NULL);
	}
	if (job->caller_cancellable != NULL && job->cancel_handler != 0)
		g_cancellable_disconnect(job->caller_cancellable, job->cancel_handler);
	g_clear_object(&job->caller_cancellable);
	g_clear_pointer(&job->endpoint, ai_agent_endpoint_free);
	g_clear_object(&job->message);
	g_clear_object(&job->client);
	g_clear_pointer(&job->session, ticker_chat_session_unref);
	g_clear_object(&job->turn);
	g_clear_object(&job->agent);
	g_free(job);
}

/* the database and configuration as the MCP server must open them */
static JsonObject *
mcp_servers(
	TickerChatAgent      *self,
	const gchar          *server,
	TickerChatPermission  permission
){
	JsonObject *servers = json_object_new();
	JsonObject *entry = json_object_new();
	JsonArray *args = json_array_new();
	const gchar *database = ticker_config_get_database(self->config);

	json_array_add_string_element(args, "--database");
	json_array_add_string_element(args, database);
	json_array_add_string_element(args, "--config");
	json_array_add_string_element(args, ticker_config_get_path(self->config));
	json_array_add_string_element(args, "--allow");
	json_array_add_string_element(args, ticker_enum_to_nick(TICKER_TYPE_CHAT_PERMISSION, permission));
	json_array_add_string_element(args, ticker_config_get_demo(self->config) ? "--demo" : "--no-demo");
	json_object_set_string_member(entry, "command", server);
	json_object_set_array_member(entry, "args", args);
	json_object_set_object_member(servers, MCP_SERVER_NAME, entry);
	return servers;
}

/* the per-session working directory: $XDG_STATE_HOME/libreticker/chat/<db>/<id> */
static gchar *
workspace_for(
	TickerChatAgent  *self,
	gint64            session_id,
	GError          **error
){
	g_autofree gchar *key = g_compute_checksum_for_string(G_CHECKSUM_SHA1,
		ticker_config_get_database(self->config), -1);
	g_autofree gchar *id = g_strdup_printf("%" G_GINT64_FORMAT, session_id);
	gchar *path;

	key[12] = '\0';
	path = g_build_filename(g_get_user_state_dir(), "libreticker", "chat", key, id, NULL);
	if (g_mkdir_with_parents(path, 0700) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "the chat directory %s cannot be made", path);
		g_free(path);
		return NULL;
	}
	return path;
}

static const gchar *
permission_sentence(
	TickerChatPermission permission
){
	switch (permission) {
	case TICKER_CHAT_PERMISSION_READ:
		return "In this session you may only read: you cannot change anything. If asked to, say so, and that "
			"the person can allow changes in the chat's permission menu.";
	case TICKER_CHAT_PERMISSION_CHANGES:
		return "In this session you may also make changes that can be undone (watchlists, portfolios, alerts, "
			"imports), but not delete anything.";
	case TICKER_CHAT_PERMISSION_ALL:
		return "In this session you may run every command; a command that deletes or overwrites data needs "
			"confirm: true, and you must have the person's go-ahead before you set it.";
	}
	return "";
}

static gchar *
system_prompt_for(
	TickerChatSession *session
){
	return g_strdup_printf(
		"You are the assistant inside libreticker, a tracker of stocks, funds, options and futures, their "
		"dividends and fundamentals, brokerage accounts, portfolios and investment strategies. Use the "
		"libreticker tools (the %s MCP server) to look things up and to act: never guess a number you can "
		"fetch, and say where figures came from. The demo market is synthetic when it is on. Answer in "
		"markdown, briefly. %s", MCP_SERVER_NAME, permission_sentence(session->permission));
}

/* the conversation so far, for an agent that starts without it */
static gchar *
prompt_with_context(
	TickerChatAgent *self,
	gint64           session_id,
	gint64           current_id,
	const gchar     *text
){
	g_autoptr(GPtrArray) messages = ticker_chat_store_list_messages(self->store, session_id, NULL);
	g_autoptr(GString) context = g_string_new(NULL);
	guint first;
	guint i;

	if (messages == NULL || messages->len <= 1)
		return g_strdup(text);
	first = messages->len > CONTEXT_MESSAGES + 1 ? messages->len - CONTEXT_MESSAGES - 1 : 0;
	for (i = first; i < messages->len; i++) {
		TickerChatMessage *message = g_ptr_array_index(messages, i);

		if (message->id == current_id || message->role == TICKER_CHAT_ROLE_ERROR)
			continue;
		g_string_append_printf(context, "%s: %s\n\n", message->role == TICKER_CHAT_ROLE_USER ? "Person" : "You",
			message->text);
	}
	if (context->len == 0)
		return g_strdup(text);
	/* the most recent part, when it is long */
	if (context->len > CONTEXT_CHARS)
		g_string_erase(context, 0, context->len - CONTEXT_CHARS);
	return g_strdup_printf("(The conversation so far, for context:)\n\n%s(Now:)\n\n%s", context->str, text);
}

/* "mcp__libreticker__quote_get" -> "quote_get" */
static const gchar *
tool_name(
	const gchar *name
){
	if (name != NULL && g_str_has_prefix(name, MCP_TOOL_PREFIX))
		return name + strlen(MCP_TOOL_PREFIX);
	return name != NULL ? name : "tool";
}

/* @text cut to @limit characters */
static gchar *
shortened(
	const gchar *text,
	glong        limit
){
	if (text == NULL)
		return g_strdup("");
	if (!g_utf8_validate(text, -1, NULL))
		return g_strdup("(binary)");
	if (g_utf8_strlen(text, -1) <= limit)
		return g_strdup(text);
	{
		g_autofree gchar *cut = g_utf8_substring(text, 0, limit);

		return g_strconcat(cut, "…", NULL);
	}
}

/* every agent event, as a step of the turn */
static void
on_event(
	AiEventSource *source,
	AiEvent       *event,
	gpointer       user_data
){
	TurnJob *job = user_data;
	AiToolUse *use;
	AiToolResult *result;

	(void)source;
	switch (ai_event_get_kind(event)) {
	case AI_EVENT_TEXT_DELTA:
		if (ai_event_get_text(event) != NULL && *ai_event_get_text(event) != '\0')
			turn_step(job->turn, TICKER_CHAT_STEP_TEXT, NULL, ai_event_get_text(event));
		break;
	case AI_EVENT_THINKING_DELTA:
		if (ai_event_get_text(event) != NULL && *ai_event_get_text(event) != '\0')
			turn_step(job->turn, TICKER_CHAT_STEP_THINKING, NULL, ai_event_get_text(event));
		break;
	case AI_EVENT_TOOL_STARTED:
		use = ai_event_get_tool_use(event);
		if (use != NULL) {
			JsonNode *input = ai_tool_use_get_input(use);
			g_autofree gchar *json = input != NULL ? json_to_string(input, FALSE) : g_strdup("");
			g_autofree gchar *text = shortened(json, 300);

			turn_step(job->turn, TICKER_CHAT_STEP_TOOL, tool_name(ai_tool_use_get_name(use)), text);
		}
		break;
	case AI_EVENT_TOOL_FINISHED:
		result = ai_event_get_tool_result(event);
		if (result != NULL) {
			g_autofree gchar *text = shortened(ai_tool_result_get_content(result), 400);

			turn_step(job->turn, TICKER_CHAT_STEP_TOOL_RESULT, NULL, text);
		}
		break;
	case AI_EVENT_STATUS:
		/* "claude: init" and the like say the agent started: nothing to show */
		if (ai_event_get_text(event) != NULL && *ai_event_get_text(event) != '\0' &&
		    !g_str_has_suffix(ai_event_get_text(event), ": init"))
			turn_step(job->turn, TICKER_CHAT_STEP_STATUS, NULL, ai_event_get_text(event));
		break;
	case AI_EVENT_ERROR:
		if (ai_event_get_error(event) != NULL)
			turn_step(job->turn, TICKER_CHAT_STEP_ERROR, NULL, ai_event_get_error(event)->message);
		break;
	default:
		break;
	}
}

/* the end of a turn, whatever it was: its message stored, then announced */
static void
turn_done(
	GTask             *task,
	TickerChatMessage *message,
	GError            *error
){
	TurnJob *job = g_task_get_task_data(task);
	TickerChatAgent *self = job->agent;
	TickerChatTurn *turn = g_object_ref(job->turn);

	turn->running = FALSE;
	g_hash_table_remove(self->turns, &turn->session_id);
	if (message != NULL)
		g_task_return_pointer(task, message, (GDestroyNotify)ticker_chat_message_unref);
	else
		g_task_return_error(task, error);
	g_signal_emit(turn, turn_signals[TURN_FINISHED], 0);
	g_signal_emit(self, agent_signals[AGENT_TURN_FINISHED], 0, turn);
	g_object_unref(turn);
	g_object_unref(task);
}

/* a failure stored as an error message (the session may be gone) */
static void
turn_failed(
	GTask  *task,
	GError *error
){
	TurnJob *job = g_task_get_task_data(task);
	g_autofree gchar *steps = steps_to_json(job->turn->steps);
	const gchar *text = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) ? "Stopped." : error->message;
	TickerChatMessage *stored = NULL;

	if (!job->turn->closed)
		stored = ticker_chat_store_add_message(job->agent->store, job->session->id, TICKER_CHAT_ROLE_ERROR, text, steps,
		-1, NULL, NULL);
	if (stored != NULL)
		ticker_chat_message_unref(stored);
	turn_done(task, NULL, error);
}

static void
streamed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	TurnJob *job = g_task_get_task_data(task);
	g_autoptr(AiResponse) response = NULL;
	g_autoptr(TickerChatSession) current = NULL;
	g_autofree gchar *answer = NULL;
	g_autofree gchar *steps = NULL;
	TickerChatMessage *message;
	GError *error = NULL;
	const gchar *agent_session;

	response = ai_streamable_chat_stream_finish(AI_STREAMABLE(source), result, &error);
	if (response == NULL) {
		if (error == NULL)
			error = g_error_new_literal(TICKER_ERROR, TICKER_ERROR_NETWORK, "the agent gave no answer");
		turn_failed(task, error);
		return;
	}

	/* the answer: what the response says, else what streamed */
	answer = ai_response_get_text(response);
	if (answer == NULL || *g_strstrip(answer) == '\0') {
		g_free(answer);
		answer = g_strdup(*job->turn->text->str != '\0' ? job->turn->text->str : "(no answer)");
	}

	/* the agent's session, kept for next time -- unless the session changed provider meanwhile */
	agent_session = ai_cli_client_get_session_id(job->client);
	current = ticker_chat_store_get_session(job->agent->store, job->session->id, NULL);
	if (current != NULL && agent_session != NULL && g_strcmp0(current->provider, job->session->provider) == 0 &&
	    g_strcmp0(current->cli_session_id, agent_session) != 0) {
		g_free(current->cli_session_id);
		current->cli_session_id = g_strdup(agent_session);
		ticker_chat_store_update_session(job->agent->store, current, NULL);
	}

	steps = steps_to_json(job->turn->steps);
	message = ticker_chat_store_add_message(job->agent->store, job->session->id, TICKER_CHAT_ROLE_ASSISTANT, answer,
		steps, ai_response_get_cost_micros(response), NULL, &error);
	if (message == NULL) {
		g_prefix_error(&error, "the answer could not be kept: ");
		turn_done(task, NULL, error);
		return;
	}
	turn_done(task, message, NULL);
}

/* the caller's cancellable stops the turn too */
static void
on_caller_cancelled(
	GCancellable *cancellable,
	gpointer      user_data
){
	(void)cancellable;
	g_cancellable_cancel(user_data);
}

/* a session still called "New chat" takes its first words */
static void
title_from_first_message(
	TickerChatAgent   *self,
	TickerChatSession *session,
	const gchar       *text
){
	g_autofree gchar *title = NULL;

	if (g_strcmp0(session->title, "New chat") != 0 || text == NULL || *text == '\0')
		return;
	title = shortened(text, 60);
	g_free(session->title);
	session->title = g_steal_pointer(&title);
	ticker_chat_store_update_session(self->store, session, NULL);
}

/**
 * ticker_chat_agent_send_async:
 * @self: the agent
 * @session_id: a session's id
 * @text: what the person writes
 * @images: (element-type TickerChatImage) (nullable): images they send
 * @cancellable: (nullable): a cancellable; cancelling it stops the turn
 * @callback: called when the turn is over
 * @user_data: for @callback
 *
 * Runs a turn (see the file comment). The person's message is stored at
 * once and announced on the store's ::changed; the turn is
 * ticker_chat_agent_get_turn() until it finishes. A failure is stored as
 * an error message as well as returned.
 */
void
ticker_chat_agent_send_async(
	TickerChatAgent     *self,
	gint64               session_id,
	const gchar         *text,
	GPtrArray           *images,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(TickerChatProvider) provider = NULL;
	g_autoptr(TickerChatMessage) sent = NULL;
	g_autoptr(JsonObject) servers = NULL;
	g_autoptr(GPtrArray) skipped = g_ptr_array_new_with_free_func(g_free);
	g_autofree gchar *workspace = NULL;
	g_autofree gchar *executable = NULL;
	g_autofree gchar *server = NULL;
	g_autofree gchar *prompt = NULL;
	g_autofree gchar *system_prompt = NULL;
	g_autofree gchar *trimmed = NULL;
	GList *messages = NULL;
	TickerChatSession *session;
	TurnJob *job;
	GTask *task;
	GError *error = NULL;
	gint64 *key;
	guint i;

	g_return_if_fail(TICKER_IS_CHAT_AGENT(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_chat_agent_send_async);

	/* one turn at a time per session; something to say */
	if (g_hash_table_contains(self->turns, &session_id)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_CONFLICT,
			"the agent is still answering in this session: wait, or stop it");
		g_object_unref(task);
		return;
	}
	trimmed = g_strstrip(g_strdup(text != NULL ? text : ""));
	if (*trimmed == '\0' && (images == NULL || images->len == 0)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "there is nothing to send");
		g_object_unref(task);
		return;
	}
	if (!g_utf8_validate(trimmed, -1, NULL)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a message must be UTF-8 text");
		g_object_unref(task);
		return;
	}
	session = ticker_chat_store_get_session(self->store, session_id, &error);
	if (session == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}

	/* the turn exists from here: what follows is its work */
	job = g_new0(TurnJob, 1);
	job->agent = g_object_ref(self);
	job->session = session;
	job->turn = g_object_new(TICKER_TYPE_CHAT_TURN, NULL);
	job->turn->session_id = session_id;
	if (cancellable != NULL) {
		job->caller_cancellable = g_object_ref(cancellable);
		job->cancel_handler = g_cancellable_connect(cancellable, G_CALLBACK(on_caller_cancelled),
			job->turn->cancellable, NULL);
	}
	g_task_set_task_data(task, job, (GDestroyNotify)turn_job_free);
	key = g_new(gint64, 1);
	*key = session_id;
	g_hash_table_insert(self->turns, key, g_object_ref(job->turn));

	/* the person's message, kept whatever happens next */
	sent = ticker_chat_store_add_message(self->store, session_id, TICKER_CHAT_ROLE_USER, trimmed, NULL, -1, images,
		&error);
	if (sent == NULL) {
		job->turn->running = FALSE;
		g_hash_table_remove(self->turns, &session_id);
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	title_from_first_message(self, session, trimmed);
	g_signal_emit(self, agent_signals[AGENT_TURN_STARTED], 0, job->turn);

	/* the provider, installed */
	provider = ticker_chat_provider_lookup(session->provider);
	if (provider == NULL) {
		turn_failed(task, g_error_new(TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no chat provider '%s'",
			session->provider));
		return;
	}
	executable = ticker_chat_provider_find_executable(provider);
	if (executable == NULL) {
		turn_failed(task, g_error_new(TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s is not installed: '%s' is not on "
			"PATH", provider->label, provider->executable));
		return;
	}
	if (!ticker_chat_provider_takes_effort(provider, session->effort)) {
		turn_failed(task, g_error_new(TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s does not take the effort "
			"'%s'", provider->label, session->effort));
		return;
	}
	server = ticker_chat_agent_find_mcp_server();
	if (server == NULL) {
		turn_failed(task, g_error_new_literal(TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "libreticker-mcp was not found "
			"(beside this program, where libreticker was installed, or on PATH): the agent could not reach "
			"libreticker"));
		return;
	}
	workspace = workspace_for(self, session_id, &error);
	if (workspace == NULL) {
		turn_failed(task, error);
		return;
	}

	/* the client */
	job->client = ticker_chat_provider_new_client(provider, &error);
	if (job->client == NULL) {
		turn_failed(task, error);
		return;
	}
	if (session->model != NULL)
		ai_cli_client_set_model(job->client, session->model);
	if (session->effort != NULL)
		ai_cli_client_set_effort_level(job->client, session->effort);
	ai_cli_client_set_working_directory(job->client, workspace);
	ai_cli_client_set_session_persistence(job->client, TRUE);
	if (session->cli_session_id != NULL)
		ai_cli_client_set_session_id(job->client, session->cli_session_id);
	ai_cli_client_set_process_timeout_ms(job->client, self->timeout > G_MAXINT / 1000 ? G_MAXINT :
		(gint)(self->timeout * 1000));

	/* libreticker's MCP server, in that CLI's own format */
	servers = mcp_servers(self, server, session->permission);
	job->endpoint = ai_mcp_config_endpoint_for(job->client, servers, workspace, skipped, &error);
	if (job->endpoint == NULL ||
	    !ai_tool_endpoint_consumer_apply(AI_TOOL_ENDPOINT_CONSUMER(job->client), job->endpoint, &error)) {
		if (error == NULL)
			error = g_error_new(TICKER_ERROR, TICKER_ERROR_UNSUPPORTED, "%s cannot be given an MCP server",
				provider->label);
		g_prefix_error(&error, "libreticker's tools could not be added: ");
		turn_failed(task, error);
		return;
	}
	if (AI_IS_CLAUDE_CODE_CLIENT(job->client))
		g_object_set(job->client, "strict-mcp-config", TRUE, "allowed-tools", MCP_TOOL_PREFIX "*",
			"disallowed-tools", CLAUDE_DENIED, "permission-mode", "dontAsk", NULL);

	/* the message: with the conversation when the agent cannot resume */
	/* a resumed agent keeps the system prompt of its first turn: what it may
	 * do now (the permission can have changed since) leads the message */
	prompt = session->cli_session_id == NULL ? prompt_with_context(self, session_id, sent->id, trimmed) :
		g_strdup_printf("(libreticker: %s)\n\n%s", permission_sentence(session->permission), trimmed);
	job->message = ai_message_new_user(*prompt != '\0' ? prompt : "(see the image)");
	for (i = 0; images != NULL && i < images->len; i++) {
		TickerChatImage *image = g_ptr_array_index(images, i);

		ai_message_add_content_block(job->message, AI_CONTENT_BLOCK(ai_image_content_new_from_bytes(image->data,
			image->mime)));
	}
	if (images != NULL && images->len > 0 && !provider->images)
		turn_step(job->turn, TICKER_CHAT_STEP_STATUS, NULL, "this agent cannot see images: it was only told they "
			"were sent");
	messages = g_list_append(NULL, job->message);
	system_prompt = system_prompt_for(session);

	job->event_handler = g_signal_connect(job->client, "event", G_CALLBACK(on_event), job);
	ai_streamable_chat_stream_async(AI_STREAMABLE(job->client), messages, system_prompt, 8192, NULL,
		job->turn->cancellable, streamed, task);
	g_list_free(messages);
}

/**
 * ticker_chat_agent_send_finish:
 * @self: the agent
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the agent's answer, stored
 */
TickerChatMessage *
ticker_chat_agent_send_finish(
	TickerChatAgent  *self,
	GAsyncResult     *result,
	GError          **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
