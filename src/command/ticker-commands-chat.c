/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-chat.c - chatting with a CLI agent: chat.providers,
 * chat.models, chat.sessions, chat.show, chat.new, chat.send, chat.set,
 * chat.rename, chat.cancel, chat.delete.
 *
 * The GTK and TUI chat pages, the CLI, the daemon over D-Bus and cmacs
 * all chat through these (the pages also follow a running turn's steps
 * through ticker_context_get_chat_agent()). None of them is offered to the
 * agent itself through MCP.
 */

#include <string.h>

#include "ticker-commands-private.h"
#include "../market/ticker-market-rows-private.h"

static TickerChatStore *
store_of(
	TickerCommandInvocation *invocation
){
	return ticker_context_get_chat_store(ticker_command_invocation_get_context(invocation));
}

static TickerChatAgent *
agent_of(
	TickerCommandInvocation *invocation
){
	return ticker_context_get_chat_agent(ticker_command_invocation_get_context(invocation));
}

static LqlValue *
maybe_string(
	const gchar *text
){
	return text != NULL ? lql_value_new_string(text) : lql_value_new_null();
}

/* a session as a row: what chat.sessions lists and chat.new answers */
static LqlRecord *
session_row(
	TickerCommandInvocation *invocation,
	TickerChatSession       *session
){
	LqlRecord *row = lql_record_new();

	lql_record_take(row, "session", lql_value_new_int(session->id));
	lql_record_take(row, "title", lql_value_new_string(session->title));
	lql_record_take(row, "provider", lql_value_new_string(session->provider));
	lql_record_take(row, "model", maybe_string(session->model));
	lql_record_take(row, "effort", maybe_string(session->effort));
	lql_record_take(row, "permission", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_CHAT_PERMISSION,
		session->permission)));
	lql_record_take(row, "running", lql_value_new_boolean(ticker_chat_agent_get_turn(agent_of(invocation),
		session->id) != NULL));
	lql_record_take(row, "updated", lql_value_new_timestamp(session->updated));
	return row;
}

/* ---------------------------------------------------------------------------
 * Providers and models
 * ------------------------------------------------------------------------- */

static void
chat_providers_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) providers = ticker_chat_providers_list();
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;

	(void)user_data;
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "installed", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "executable", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "default_model", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "efforts", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "images", LQL_VALUE_TYPE_BOOLEAN);
	for (i = 0; i < providers->len; i++) {
		TickerChatProvider *provider = g_ptr_array_index(providers, i);
		g_autofree gchar *path = ticker_chat_provider_find_executable(provider);
		g_autofree gchar *efforts = g_strjoinv(", ", provider->efforts);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "provider", lql_value_new_string(provider->id));
		lql_record_take(row, "label", lql_value_new_string(provider->label));
		lql_record_take(row, "installed", lql_value_new_boolean(path != NULL));
		lql_record_take(row, "executable", lql_value_new_string(path != NULL ? path : provider->executable));
		lql_record_take(row, "default_model", lql_value_new_string(provider->default_model));
		lql_record_take(row, "efforts", lql_value_new_string(efforts));
		lql_record_take(row, "images", lql_value_new_boolean(provider->images));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
models_listed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_auto(GStrv) models = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	GError *error = NULL;
	guint i;

	(void)source;
	models = ticker_chat_list_models_finish(result, &error);
	if (models == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	lql_table_add_column(table, "model", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "default", LQL_VALUE_TYPE_BOOLEAN);
	for (i = 0; models[i] != NULL; i++) {
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "model", lql_value_new_string(models[i]));
		lql_record_take(row, "default", lql_value_new_boolean(i == 0));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
chat_models_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_chat_list_models_async(ticker_command_invocation_get_string(invocation, "provider"),
		ticker_command_invocation_get_cancellable(invocation), models_listed, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Sessions
 * ------------------------------------------------------------------------- */

static void
chat_sessions_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) sessions = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	GError *error = NULL;
	guint i;

	(void)user_data;
	sessions = ticker_chat_store_list_sessions(store_of(invocation), &error);
	if (sessions == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	lql_table_add_column(table, "session", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "model", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "effort", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "permission", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "running", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "updated", LQL_VALUE_TYPE_TIMESTAMP);
	for (i = 0; i < sessions->len; i++)
		lql_table_take_row(table, session_row(invocation, g_ptr_array_index(sessions, i)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
chat_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) messages = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	GError *error = NULL;
	guint i;
	guint j;

	(void)user_data;
	messages = ticker_chat_store_list_messages(store_of(invocation),
		ticker_command_invocation_get_int(invocation, "session"), &error);
	if (messages == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	lql_table_add_column(table, "role", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "text", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "tools", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "images", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "time", LQL_VALUE_TYPE_TIMESTAMP);
	for (i = 0; i < messages->len; i++) {
		TickerChatMessage *message = g_ptr_array_index(messages, i);
		g_autoptr(GPtrArray) steps = ticker_chat_steps_from_json(message->steps);
		g_autoptr(GString) tools = g_string_new(NULL);
		g_autoptr(GString) images = g_string_new(NULL);
		LqlRecord *row = lql_record_new();

		for (j = 0; j < steps->len; j++) {
			TickerChatStep *step = g_ptr_array_index(steps, j);

			if (step->kind == TICKER_CHAT_STEP_TOOL)
				g_string_append_printf(tools, "%s%s", tools->len > 0 ? ", " : "", step->name);
		}
		for (j = 0; j < message->attachments->len; j++)
			g_string_append_printf(images, "%s%s", images->len > 0 ? ", " : "",
				((TickerChatAttachment *)g_ptr_array_index(message->attachments, j))->path);
		lql_record_take(row, "role", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_CHAT_ROLE, message->role)));
		lql_record_take(row, "text", lql_value_new_string(message->text));
		lql_record_take(row, "tools", tools->len > 0 ? lql_value_new_string(tools->str) : lql_value_new_null());
		lql_record_take(row, "images", images->len > 0 ? lql_value_new_string(images->str) : lql_value_new_null());
		lql_record_take(row, "cost", message->cost_micros >= 0 ?
			lql_value_new_double(message->cost_micros / 1e6) : lql_value_new_null());
		lql_record_take(row, "time", lql_value_new_timestamp(message->created));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* checks a provider and its effort; FALSE (with @error) when either is wrong */
static gboolean
check_provider(
	const gchar  *id,
	const gchar  *effort,
	GError      **error
){
	g_autoptr(TickerChatProvider) provider = ticker_chat_provider_lookup(id);
	g_autoptr(GPtrArray) all = NULL;
	g_autoptr(GString) names = g_string_new(NULL);
	guint i;

	if (provider == NULL) {
		all = ticker_chat_providers_list();
		for (i = 0; i < all->len; i++)
			g_string_append_printf(names, "%s%s", i > 0 ? ", " : "",
				((TickerChatProvider *)g_ptr_array_index(all, i))->id);
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "there is no chat provider '%s' (%s)",
			id != NULL ? id : "", names->str);
		return FALSE;
	}
	if (!ticker_chat_provider_takes_effort(provider, effort)) {
		g_autofree gchar *efforts = g_strjoinv(", ", provider->efforts);

		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s does not take the effort '%s'%s%s",
			provider->label, effort, *efforts != '\0' ? "; it takes " : "; it takes none",
			*efforts != '\0' ? efforts : "");
		return FALSE;
	}
	return TRUE;
}

/* an option given, else the configured default; "" means "the default" */
static const gchar *
chosen(
	TickerCommandInvocation *invocation,
	const gchar             *name
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	const gchar *value = ticker_command_invocation_get_string(invocation, name);

	if (value != NULL)
		return *value != '\0' ? value : NULL;
	return ticker_config_get_chat_default(ticker_context_get_config(context), name);
}

static void
chat_new_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerChatSession) session = NULL;
	const gchar *provider = chosen(invocation, "provider");
	const gchar *effort = chosen(invocation, "effort");
	const gchar *permission = chosen(invocation, "permission");
	gint level = TICKER_CHAT_PERMISSION_READ;
	LqlRecord *row;
	GError *error = NULL;

	(void)user_data;
	if (!check_provider(provider, effort, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	if (permission != NULL && !ticker_enum_from_nick(TICKER_TYPE_CHAT_PERMISSION, permission, &level)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--permission is read, changes or all, not '%s'", permission);
		return;
	}
	session = ticker_chat_store_create_session(store_of(invocation),
		ticker_command_invocation_get_string(invocation, "title"), provider, chosen(invocation, "model"), effort,
		(TickerChatPermission)level, &error);
	if (session == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	row = session_row(invocation, session);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

/* applies chat.set's options to @session; FALSE (with @error) when one is wrong */
static gboolean
apply_settings(
	TickerCommandInvocation  *invocation,
	TickerChatSession        *session,
	GError                  **error
){
	const gchar *provider = ticker_command_invocation_get_string(invocation, "provider");
	const gchar *model = ticker_command_invocation_get_string(invocation, "model");
	const gchar *effort = ticker_command_invocation_get_string(invocation, "effort");
	const gchar *permission = ticker_command_invocation_get_string(invocation, "permission");
	const gchar *title = ticker_command_invocation_has_arg(invocation, "title") ?
		ticker_command_invocation_get_string(invocation, "title") : NULL;
	gint level;

	if (provider != NULL && g_strcmp0(provider, session->provider) != 0) {
		g_free(session->provider);
		session->provider = g_strdup(provider);
		/* another agent: its default model and effort, unless chosen too */
		if (model == NULL)
			g_clear_pointer(&session->model, g_free);
		if (effort == NULL)
			g_clear_pointer(&session->effort, g_free);
	}
	if (model != NULL) {
		g_free(session->model);
		session->model = *model != '\0' ? g_strdup(model) : NULL;
	}
	if (effort != NULL) {
		g_free(session->effort);
		session->effort = *effort != '\0' ? g_strdup(effort) : NULL;
	}
	if (!check_provider(session->provider, session->effort, error))
		return FALSE;
	if (permission != NULL) {
		if (!ticker_enum_from_nick(TICKER_TYPE_CHAT_PERMISSION, permission, &level)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"--permission is read, changes or all, not '%s'", permission);
			return FALSE;
		}
		session->permission = (TickerChatPermission)level;
	}
	if (title != NULL) {
		g_free(session->title);
		session->title = g_strdup(title);
	}
	return TRUE;
}

static void
chat_set_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerChatSession) session = NULL;
	LqlRecord *row;
	GError *error = NULL;

	(void)user_data;
	session = ticker_chat_store_get_session(store_of(invocation), ticker_command_invocation_get_int(invocation,
		"session"), &error);
	if (session == NULL || !apply_settings(invocation, session, &error) ||
	    !ticker_chat_store_update_session(store_of(invocation), session, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	row = session_row(invocation, session);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

static void
chat_rename_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerChatSession) session = NULL;
	LqlRecord *row;
	GError *error = NULL;

	(void)user_data;
	session = ticker_chat_store_get_session(store_of(invocation), ticker_command_invocation_get_int(invocation,
		"session"), &error);
	if (session != NULL) {
		g_free(session->title);
		session->title = g_strdup(ticker_command_invocation_get_string(invocation, "title"));
	}
	if (session == NULL || !ticker_chat_store_update_session(store_of(invocation), session, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	row = session_row(invocation, session);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

static void
chat_cancel_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	gint64 id = ticker_command_invocation_get_int(invocation, "session");

	(void)user_data;
	if (!ticker_chat_agent_cancel(agent_of(invocation), id)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
			"nothing is running in chat session %" G_GINT64_FORMAT, id);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty("stopping the agent"));
}

static void
chat_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	gint64 id = ticker_command_invocation_get_int(invocation, "session");
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	/* a turn running on it is stopped first; its answer then finds no session */
	ticker_chat_agent_cancel(agent_of(invocation), id);
	if (!ticker_chat_store_delete_session(store_of(invocation), id, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("deleted chat session %" G_GINT64_FORMAT, id);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* ---------------------------------------------------------------------------
 * Sending
 * ------------------------------------------------------------------------- */

static void
sent(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autoptr(GPtrArray) steps = NULL;
	g_autoptr(GString) tools = g_string_new(NULL);
	LqlRecord *row;
	GError *error = NULL;
	guint i;

	answer = ticker_chat_agent_send_finish(TICKER_CHAT_AGENT(source), result, &error);
	if (answer == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	steps = ticker_chat_steps_from_json(answer->steps);
	for (i = 0; i < steps->len; i++) {
		TickerChatStep *step = g_ptr_array_index(steps, i);

		if (step->kind == TICKER_CHAT_STEP_TOOL)
			g_string_append_printf(tools, "%s%s", tools->len > 0 ? ", " : "", step->name);
	}
	row = lql_record_new();
	lql_record_take(row, "session", lql_value_new_int(answer->session_id));
	lql_record_take(row, "answer", lql_value_new_string(answer->text));
	lql_record_take(row, "tools", tools->len > 0 ? lql_value_new_string(tools->str) : lql_value_new_null());
	lql_record_take(row, "cost", answer->cost_micros >= 0 ? lql_value_new_double(answer->cost_micros / 1e6) :
		lql_value_new_null());
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

static void
chat_send_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar * const *files = ticker_command_invocation_get_strv(invocation, "image");
	g_autoptr(GPtrArray) images = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	g_autoptr(TickerChatSession) session = NULL;
	gint64 id = ticker_command_invocation_get_int(invocation, "session");
	GError *error = NULL;
	guint i;

	(void)user_data;
	for (i = 0; files != NULL && files[i] != NULL; i++) {
		TickerChatImage *image = ticker_chat_image_new_from_file(files[i], &error);

		if (image == NULL) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
		g_ptr_array_add(images, image);
	}
	/* settings given with the message apply to the session from now on */
	if (ticker_command_invocation_has_arg(invocation, "provider") ||
	    ticker_command_invocation_has_arg(invocation, "model") ||
	    ticker_command_invocation_has_arg(invocation, "effort") ||
	    ticker_command_invocation_has_arg(invocation, "permission")) {
		session = ticker_chat_store_get_session(store_of(invocation), id, &error);
		if (session == NULL || !apply_settings(invocation, session, &error) ||
		    !ticker_chat_store_update_session(store_of(invocation), session, &error)) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	}
	ticker_chat_agent_send_async(agent_of(invocation), id, ticker_command_invocation_get_string(invocation, "text"),
		images, ticker_command_invocation_get_cancellable(invocation), sent, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

static void
add_session(
	TickerCommand *command
){
	ticker_command_add_int(command, "session", "The chat session", TICKER_PARAM_FLAG_REQUIRED |
		TICKER_PARAM_FLAG_POSITIONAL, 1, G_MAXINT64, 1);
}

static void
add_settings(
	TickerCommand *command,
	gboolean       with_title
){
	ticker_command_add_string(command, "provider", "The CLI agent (see chat providers)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "model", "Its model (see chat models); \"\" for its default",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "effort", "low, medium, high, xhigh or max, as the agent takes; \"\" for "
		"its default", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "permission", "What the agent may do: read, changes or all",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	if (with_title)
		ticker_command_add_string(command, "title", "The session's title", TICKER_PARAM_KIND_PLAIN,
			TICKER_PARAM_FLAG_NONE, NULL);
}

void
ticker_commands_register_chat(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("chat.providers", "List the chat agents", TICKER_COMMAND_FLAG_READ_ONLY,
		chat_providers_run, NULL, NULL);
	ticker_command_set_description(command,
		"The CLI agents a chat can use, whether each is installed, its default model, the efforts it takes and "
		"whether it can be sent images. Each agent uses its own login.");
	ticker_command_add_example(command, "libreticker chat providers");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.models", "List a chat agent's models", TICKER_COMMAND_FLAG_READ_ONLY,
		chat_models_run, NULL, NULL);
	ticker_command_set_description(command, "The models an agent offers, its default first.");
	ticker_command_add_string(command, "provider", "The CLI agent", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker chat models claude-code");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.sessions", "List the chat sessions", TICKER_COMMAND_FLAG_READ_ONLY,
		chat_sessions_run, NULL, NULL);
	ticker_command_set_description(command, "Every chat session, the most recent first, with its agent, model, "
		"effort and permission, and whether a turn is running in it.");
	ticker_command_add_example(command, "libreticker chat sessions");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.show", "Show a chat session", TICKER_COMMAND_FLAG_READ_ONLY, chat_show_run,
		NULL, NULL);
	ticker_command_set_description(command, "A session's messages, oldest first: who, what, the libreticker tools "
		"the agent used, the images sent, what each turn cost.");
	add_session(command);
	ticker_command_add_example(command, "libreticker chat show 3");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.new", "Start a chat session", TICKER_COMMAND_FLAG_MUTATES, chat_new_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Starts a session with a CLI agent. What is not given comes from the chat section of config.yaml "
		"(Claude Code, its default model, read-only by default).");
	add_settings(command, TRUE);
	ticker_command_add_example(command, "libreticker chat new");
	ticker_command_add_example(command, "libreticker chat new --provider codex-cli --effort high --permission changes");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.send", "Send a message to the agent",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_NETWORK | TICKER_COMMAND_FLAG_LONG_RUNNING, chat_send_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Sends a message (and images) in a session and waits for the agent's answer. The agent reaches "
		"libreticker through its MCP server, limited to the session's permission. Settings given here apply to "
		"the session from now on.");
	add_session(command);
	ticker_command_add_string(command, "text", "What to say", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED |
		TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_strv(command, "image", "An image to send (PNG, JPEG, GIF, WebP; repeatable)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE);
	add_settings(command, FALSE);
	ticker_command_add_example(command, "libreticker chat send 3 \"What does KO yield, and when is its next "
		"ex-dividend day?\"");
	ticker_command_add_example(command, "libreticker chat send 3 \"What is on this chart?\" --image chart.png");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.set", "Change a chat session", TICKER_COMMAND_FLAG_MUTATES, chat_set_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Changes a session's agent, model, effort, permission or title. Another agent starts its own session: "
		"it is given the conversation so far instead of resuming.");
	add_session(command);
	add_settings(command, TRUE);
	ticker_command_add_example(command, "libreticker chat set 3 --permission changes");
	ticker_command_add_example(command, "libreticker chat set 3 --provider codex-cli --model \"\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.rename", "Rename a chat session", TICKER_COMMAND_FLAG_MUTATES, chat_rename_run,
		NULL, NULL);
	ticker_command_set_description(command, "Gives a session another title.");
	add_session(command);
	ticker_command_add_string(command, "title", "Its new title", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED |
		TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker chat rename 3 \"Dividend ideas\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.cancel", "Stop the agent", TICKER_COMMAND_FLAG_MUTATES, chat_cancel_run, NULL,
		NULL);
	ticker_command_set_description(command, "Stops the turn running in a session; \"Stopped.\" is kept in its place.");
	add_session(command);
	ticker_command_add_example(command, "libreticker --remote chat cancel 3");
	ticker_commands_add(registry, command);

	command = ticker_command_new("chat.delete", "Delete a chat session",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, chat_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes a session, its messages and its images (stopping a turn "
		"running in it).");
	add_session(command);
	ticker_command_add_example(command, "libreticker --yes chat delete 3");
	ticker_commands_add(registry, command);
}
