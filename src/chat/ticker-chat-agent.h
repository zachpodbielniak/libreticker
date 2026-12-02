/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-agent.h - running a chat turn with a CLI agent that can call
 * back into libreticker.
 *
 * A turn stores what the person wrote (and the images they sent), starts
 * the session's CLI agent through ai-glib with libreticker's own MCP server
 * added to it (libreticker-mcp on the same database and configuration,
 * limited to what the session's permission allows), streams what the
 * agent does as steps, and stores its answer. The agent's own tools (a
 * shell, file edits) are not allowed: only libreticker's.
 */

#ifndef TICKER_CHAT_AGENT_H
#define TICKER_CHAT_AGENT_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "ticker-chat-store.h"
#include "../config/ticker-config.h"

G_BEGIN_DECLS

/**
 * TickerChatStepKind:
 * @TICKER_CHAT_STEP_TEXT: answer text, as it streams
 * @TICKER_CHAT_STEP_THINKING: the agent's reasoning, where it shows it
 * @TICKER_CHAT_STEP_TOOL: a libreticker tool called (its name and input)
 * @TICKER_CHAT_STEP_TOOL_RESULT: what a tool answered (shortened)
 * @TICKER_CHAT_STEP_STATUS: a status line from the agent
 * @TICKER_CHAT_STEP_ERROR: something that went wrong
 *
 * What a step of a turn is.
 */
typedef enum
{
	TICKER_CHAT_STEP_TEXT = 0,
	TICKER_CHAT_STEP_THINKING,
	TICKER_CHAT_STEP_TOOL,
	TICKER_CHAT_STEP_TOOL_RESULT,
	TICKER_CHAT_STEP_STATUS,
	TICKER_CHAT_STEP_ERROR
} TickerChatStepKind;

GType
ticker_chat_step_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_STEP_KIND (ticker_chat_step_kind_get_type())

/**
 * TickerChatStep:
 * @kind: what it is
 * @name: (nullable): the tool's name, for tools
 * @text: its text: the delta, the tool's input or answer, the status
 *
 * One thing the agent did during a turn.
 */
typedef struct
{
	TickerChatStepKind  kind;
	gchar              *name;
	gchar              *text;
} TickerChatStep;

GType
ticker_chat_step_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_STEP (ticker_chat_step_get_type())

TickerChatStep *
ticker_chat_step_new(
	TickerChatStepKind  kind,
	const gchar        *name,
	const gchar        *text
);

TickerChatStep *
ticker_chat_step_copy(
	const TickerChatStep *self
);

void
ticker_chat_step_free(
	TickerChatStep *self
);

GPtrArray *
ticker_chat_steps_from_json(
	const gchar *json
);

#define TICKER_TYPE_CHAT_TURN (ticker_chat_turn_get_type())

G_DECLARE_FINAL_TYPE(TickerChatTurn, ticker_chat_turn, TICKER, CHAT_TURN, GObject)

gint64
ticker_chat_turn_get_session_id(
	TickerChatTurn *self
);

const gchar *
ticker_chat_turn_get_text(
	TickerChatTurn *self
);

GPtrArray *
ticker_chat_turn_get_steps(
	TickerChatTurn *self
);

gboolean
ticker_chat_turn_is_running(
	TickerChatTurn *self
);

void
ticker_chat_turn_cancel(
	TickerChatTurn *self
);

#define TICKER_TYPE_CHAT_AGENT (ticker_chat_agent_get_type())

G_DECLARE_FINAL_TYPE(TickerChatAgent, ticker_chat_agent, TICKER, CHAT_AGENT, GObject)

TickerChatAgent *
ticker_chat_agent_new(
	TickerChatStore *store,
	TickerConfig    *config
);

gchar *
ticker_chat_agent_find_mcp_server(
	void
);

guint
ticker_chat_agent_get_timeout(
	TickerChatAgent *self
);

void
ticker_chat_agent_set_timeout(
	TickerChatAgent *self,
	guint            seconds
);

TickerChatTurn *
ticker_chat_agent_get_turn(
	TickerChatAgent *self,
	gint64           session_id
);

void
ticker_chat_agent_stop_all(
	TickerChatAgent *self
);

gboolean
ticker_chat_agent_cancel(
	TickerChatAgent *self,
	gint64           session_id
);

void
ticker_chat_agent_send_async(
	TickerChatAgent     *self,
	gint64               session_id,
	const gchar         *text,
	GPtrArray           *images,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerChatMessage *
ticker_chat_agent_send_finish(
	TickerChatAgent  *self,
	GAsyncResult     *result,
	GError          **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatStep, ticker_chat_step_free)

G_END_DECLS

#endif /* TICKER_CHAT_AGENT_H */
