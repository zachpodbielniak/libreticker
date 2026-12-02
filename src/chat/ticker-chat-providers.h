/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-providers.h - the CLI agents a chat can talk to, and their
 * models.
 *
 * Each provider is a command-line AI agent run as a subprocess (through
 * ai-glib): Claude Code, Codex, OpenCode, Gemini (over ACP), Grok Build,
 * Cursor, Antigravity. libreticker never holds their credentials: each
 * uses its own login. A provider's executable is looked up on PATH, or
 * named by $LIBRETICKER_CHAT_<ID> (CLAUDE_CODE, CODEX_CLI, ...).
 */

#ifndef TICKER_CHAT_PROVIDERS_H
#define TICKER_CHAT_PROVIDERS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

G_BEGIN_DECLS

/**
 * TickerChatProvider:
 * @id: its id ("claude-code")
 * @label: its name for people ("Claude Code")
 * @executable: the program it runs ("claude")
 * @efforts: (array zero-terminated=1): the efforts it takes, lowest first;
 *   empty when it takes none
 * @default_model: the model used when none is chosen
 * @images: whether it can be sent images
 *
 * A CLI agent the chat can use.
 */
typedef struct
{
	gchar     *id;
	gchar     *label;
	gchar     *executable;
	gchar    **efforts;
	gchar     *default_model;
	gboolean   images;
} TickerChatProvider;

GType
ticker_chat_provider_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_PROVIDER (ticker_chat_provider_get_type())

TickerChatProvider *
ticker_chat_provider_copy(
	const TickerChatProvider *self
);

void
ticker_chat_provider_free(
	TickerChatProvider *self
);

GPtrArray *
ticker_chat_providers_list(
	void
);

TickerChatProvider *
ticker_chat_provider_lookup(
	const gchar *id
);

gchar *
ticker_chat_provider_find_executable(
	const TickerChatProvider *self
);

gboolean
ticker_chat_provider_takes_effort(
	const TickerChatProvider *self,
	const gchar              *effort
);

void
ticker_chat_list_models_async(
	const gchar         *provider,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GStrv
ticker_chat_list_models_finish(
	GAsyncResult  *result,
	GError       **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatProvider, ticker_chat_provider_free)

G_END_DECLS

#endif /* TICKER_CHAT_PROVIDERS_H */
