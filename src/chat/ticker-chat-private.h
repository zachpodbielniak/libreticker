/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-private.h - inside the chat layer: ai-glib clients. Public
 * headers never name an ai-glib type.
 */

#ifndef TICKER_CHAT_PRIVATE_H
#define TICKER_CHAT_PRIVATE_H

#include <ai-glib.h>

#include "ticker-chat-providers.h"

G_BEGIN_DECLS

AiCliClient *
ticker_chat_provider_new_client(
	const TickerChatProvider  *provider,
	GError                   **error
);

G_END_DECLS

#endif /* TICKER_CHAT_PRIVATE_H */
