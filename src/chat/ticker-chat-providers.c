/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-providers.c - the CLI agent catalog and model lists (see
 * ticker-chat-providers.h).
 *
 * The catalog is fixed here: which agents, what they are called, which
 * efforts each CLI understands (ai-glib passes the effort through, as
 * --effort, --reasoning-effort, --variant or a codex override), and which
 * can be sent images (the others get ai-glib's text placeholder). Models
 * and defaults come from ai-glib, which lists them per provider.
 */

#include <string.h>

#include "ticker.h"
#include "ticker-chat-private.h"

G_DEFINE_BOXED_TYPE(TickerChatProvider, ticker_chat_provider, ticker_chat_provider_copy, ticker_chat_provider_free)

static const gchar * const efforts_claude[] = { "low", "medium", "high", "xhigh", "max", NULL };
static const gchar * const efforts_codex[] = { "low", "medium", "high", "xhigh", NULL };
static const gchar * const efforts_three[] = { "low", "medium", "high", NULL };
static const gchar * const efforts_none[] = { NULL };

static const struct
{
	const gchar         *id;
	const gchar         *label;
	const gchar         *executable;
	const gchar * const *efforts;
	gboolean             images;
} catalog[] = {
	{ "claude-code", "Claude Code", "claude", efforts_claude, TRUE },
	{ "codex-cli", "Codex", "codex", efforts_codex, FALSE },
	{ "opencode", "OpenCode", "opencode", efforts_three, FALSE },
	{ "gemini", "Gemini CLI", "gemini", efforts_none, FALSE },
	{ "grok-build", "Grok Build", "grok", efforts_three, FALSE },
	{ "cursor", "Cursor Agent", "cursor-agent", efforts_none, FALSE },
	{ "antigravity", "Antigravity", "agy", efforts_three, FALSE },
};

/* what ai-glib calls each, where it differs */
static const gchar *
factory_name(
	const gchar *id
){
	return g_strcmp0(id, "gemini") == 0 ? "acp" : id;
}

/**
 * ticker_chat_provider_copy:
 * @self: a provider
 *
 * Returns: (transfer full): a copy
 */
TickerChatProvider *
ticker_chat_provider_copy(
	const TickerChatProvider *self
){
	TickerChatProvider *copy;

	g_return_val_if_fail(self != NULL, NULL);

	copy = g_new0(TickerChatProvider, 1);
	copy->id = g_strdup(self->id);
	copy->label = g_strdup(self->label);
	copy->executable = g_strdup(self->executable);
	copy->efforts = g_strdupv(self->efforts);
	copy->default_model = g_strdup(self->default_model);
	copy->images = self->images;
	return copy;
}

/**
 * ticker_chat_provider_free:
 * @self: a provider
 *
 * Frees it.
 */
void
ticker_chat_provider_free(
	TickerChatProvider *self
){
	if (self == NULL)
		return;
	g_free(self->id);
	g_free(self->label);
	g_free(self->executable);
	g_strfreev(self->efforts);
	g_free(self->default_model);
	g_free(self);
}

/* the provider at @index of the catalog, its default model from ai-glib */
static TickerChatProvider *
provider_at(
	guint index
){
	TickerChatProvider *self = g_new0(TickerChatProvider, 1);
	g_autoptr(AiCliClient) client = NULL;

	self->id = g_strdup(catalog[index].id);
	self->label = g_strdup(catalog[index].label);
	self->executable = g_strdup(catalog[index].executable);
	self->efforts = g_strdupv((gchar **)catalog[index].efforts);
	self->images = catalog[index].images;
	client = ticker_chat_provider_new_client(self, NULL);
	if (client != NULL && ai_provider_get_default_model(AI_PROVIDER(client)) != NULL)
		self->default_model = g_strdup(ai_provider_get_default_model(AI_PROVIDER(client)));
	else
		self->default_model = g_strdup("default");
	return self;
}

/**
 * ticker_chat_providers_list:
 *
 * Returns: (transfer full) (element-type TickerChatProvider): every CLI
 *   agent the chat knows, installed or not
 */
GPtrArray *
ticker_chat_providers_list(
	void
){
	GPtrArray *providers = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_provider_free);
	guint i;

	for (i = 0; i < G_N_ELEMENTS(catalog); i++)
		g_ptr_array_add(providers, provider_at(i));
	return providers;
}

/**
 * ticker_chat_provider_lookup:
 * @id: a provider's id
 *
 * Returns: (transfer full) (nullable): the provider, %NULL for none
 */
TickerChatProvider *
ticker_chat_provider_lookup(
	const gchar *id
){
	guint i;

	for (i = 0; id != NULL && i < G_N_ELEMENTS(catalog); i++)
		if (g_strcmp0(catalog[i].id, id) == 0)
			return provider_at(i);
	return NULL;
}

/* $LIBRETICKER_CHAT_CLAUDE_CODE for "claude-code" */
static gchar *
override_variable(
	const gchar *id
){
	g_autofree gchar *upper = g_ascii_strup(id, -1);

	g_strdelimit(upper, "-", '_');
	return g_strconcat("LIBRETICKER_CHAT_", upper, NULL);
}

/**
 * ticker_chat_provider_find_executable:
 * @self: a provider
 *
 * Where its program is: $LIBRETICKER_CHAT_<ID> when set, else its
 * executable on PATH.
 *
 * Returns: (transfer full) (nullable): the path, %NULL when not installed
 */
gchar *
ticker_chat_provider_find_executable(
	const TickerChatProvider *self
){
	g_autofree gchar *variable = NULL;
	const gchar *forced;

	g_return_val_if_fail(self != NULL, NULL);

	variable = override_variable(self->id);
	forced = g_getenv(variable);
	if (forced != NULL && *forced != '\0')
		return g_file_test(forced, G_FILE_TEST_IS_EXECUTABLE) ? g_strdup(forced) : NULL;
	return g_find_program_in_path(self->executable);
}

/**
 * ticker_chat_provider_takes_effort:
 * @self: a provider
 * @effort: (nullable): an effort
 *
 * Returns: whether @effort is one it takes (%NULL, the default, always is)
 */
gboolean
ticker_chat_provider_takes_effort(
	const TickerChatProvider *self,
	const gchar              *effort
){
	g_return_val_if_fail(self != NULL, FALSE);

	return effort == NULL || *effort == '\0' || g_strv_contains((const gchar * const *)self->efforts, effort);
}

/*
 * ticker_chat_provider_new_client:
 * The ai-glib client for @provider, its executable set when it is found
 * (ai-glib otherwise looks itself). Gemini runs as an ACP agent.
 */
AiCliClient *
ticker_chat_provider_new_client(
	const TickerChatProvider  *provider,
	GError                   **error
){
	g_autofree gchar *executable = NULL;
	g_autoptr(GError) cause = NULL;
	GObject *client;

	g_return_val_if_fail(provider != NULL, NULL);

	executable = ticker_chat_provider_find_executable(provider);
	if (g_strcmp0(provider->id, "gemini") == 0) {
		const gchar *argv[] = { executable != NULL ? executable : provider->executable, "--experimental-acp", NULL };

		client = G_OBJECT(ai_acp_client_new_for_command(argv));
	} else {
		client = ai_provider_factory_new_from_string(factory_name(provider->id), NULL, &cause);
	}
	if (client == NULL || !AI_IS_CLI_CLIENT(client)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED, "%s cannot be driven: %s", provider->label,
			cause != NULL ? cause->message : "not a CLI agent");
		g_clear_object(&client);
		return NULL;
	}
	if (executable != NULL && g_strcmp0(provider->id, "gemini") != 0)
		ai_cli_client_set_executable_path(AI_CLI_CLIENT(client), executable);
	return AI_CLI_CLIENT(client);
}

static void
models_listed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	TickerChatProvider *provider = g_task_get_task_data(task);
	GStrvBuilder *builder = g_strv_builder_new();
	GList *models;
	GList *l;
	GError *error = NULL;

	/* the default first, then the rest as listed, each once */
	models = ai_provider_list_models_finish(AI_PROVIDER(source), result, &error);
	if (models == NULL && error != NULL) {
		g_strv_builder_unref(builder);
		g_prefix_error(&error, "%s: ", provider->label);
		g_task_return_error(task, error);
		return;
	}
	g_strv_builder_add(builder, provider->default_model);
	for (l = models; l != NULL; l = l->next)
		if (l->data != NULL && g_strcmp0(l->data, provider->default_model) != 0)
			g_strv_builder_add(builder, l->data);
	g_list_free_full(models, g_free);
	g_task_return_pointer(task, g_strv_builder_end(builder), (GDestroyNotify)g_strfreev);
	g_strv_builder_unref(builder);
}

/**
 * ticker_chat_list_models_async:
 * @provider: a provider's id
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * The models a provider offers: a fixed list for most CLIs, asked of the
 * CLI for OpenCode. The default comes first.
 */
void
ticker_chat_list_models_async(
	const gchar         *provider,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerChatProvider *found = ticker_chat_provider_lookup(provider);
	g_autoptr(AiCliClient) client = NULL;
	GTask *task;
	GError *error = NULL;

	task = g_task_new(NULL, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_chat_list_models_async);
	if (found == NULL) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no chat provider '%s'",
			provider != NULL ? provider : "");
		g_object_unref(task);
		return;
	}
	g_task_set_task_data(task, found, (GDestroyNotify)ticker_chat_provider_free);
	client = ticker_chat_provider_new_client(found, &error);
	if (client == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	ai_provider_list_models_async(AI_PROVIDER(client), cancellable, models_listed, task);
}

/**
 * ticker_chat_list_models_finish:
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the models, the default first
 */
GStrv
ticker_chat_list_models_finish(
	GAsyncResult  *result,
	GError       **error
){
	g_return_val_if_fail(G_IS_TASK(result), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
