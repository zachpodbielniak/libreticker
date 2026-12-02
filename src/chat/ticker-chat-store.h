/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-store.h - chat sessions with an AI agent: their settings,
 * their messages and the images sent with them.
 *
 * Sessions, messages and attachment records live in the store (migration
 * 6); the image bytes live in files under the store's chat directory (for
 * a file database "<database>.chat/", mode 0700, files 0600), named by
 * their SHA-256 so the same image sent twice is kept once.
 */

#ifndef TICKER_CHAT_STORE_H
#define TICKER_CHAT_STORE_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../store/ticker-store.h"

G_BEGIN_DECLS

/**
 * TICKER_CHAT_ATTACHMENT_MAX:
 *
 * The largest image a message may carry, in bytes (32 MiB).
 */
#define TICKER_CHAT_ATTACHMENT_MAX (32 * 1024 * 1024)

/**
 * TickerChatPermission:
 * @TICKER_CHAT_PERMISSION_READ: the agent may only read (quotes, holdings,
 *   queries, forecasts...)
 * @TICKER_CHAT_PERMISSION_CHANGES: it may also change what can be undone
 *   (watchlists, portfolios, alerts, imports)
 * @TICKER_CHAT_PERMISSION_ALL: it may run every command; those that cannot
 *   be undone still need it to confirm
 *
 * What a session's agent may do in libreticker.
 */
typedef enum
{
	TICKER_CHAT_PERMISSION_READ = 0,
	TICKER_CHAT_PERMISSION_CHANGES,
	TICKER_CHAT_PERMISSION_ALL
} TickerChatPermission;

GType
ticker_chat_permission_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_PERMISSION (ticker_chat_permission_get_type())

/**
 * TickerChatRole:
 * @TICKER_CHAT_ROLE_USER: what the person wrote
 * @TICKER_CHAT_ROLE_ASSISTANT: what the agent answered
 * @TICKER_CHAT_ROLE_ERROR: a turn that failed, and why
 *
 * Who a message is from.
 */
typedef enum
{
	TICKER_CHAT_ROLE_USER = 0,
	TICKER_CHAT_ROLE_ASSISTANT,
	TICKER_CHAT_ROLE_ERROR
} TickerChatRole;

GType
ticker_chat_role_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_ROLE (ticker_chat_role_get_type())

/**
 * TickerChatSession:
 * @id: the stored id
 * @title: its title
 * @provider: the CLI agent (a #TickerChatProvider id: "claude-code", ...)
 * @model: (nullable): the model; %NULL for the provider's default
 * @effort: (nullable): the effort ("low" ... "max"); %NULL for the default
 * @permission: what its agent may do
 * @cli_session_id: (nullable): the agent's own session, resumed next turn
 * @created: when it was made (microseconds since the epoch)
 * @updated: when it last had a message
 *
 * A chat session.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64                id;
	gchar                *title;
	gchar                *provider;
	gchar                *model;
	gchar                *effort;
	TickerChatPermission  permission;
	gchar                *cli_session_id;
	gint64                created;
	gint64                updated;
} TickerChatSession;

GType
ticker_chat_session_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_SESSION (ticker_chat_session_get_type())

TickerChatSession *
ticker_chat_session_ref(
	TickerChatSession *self
);

void
ticker_chat_session_unref(
	TickerChatSession *self
);

/**
 * TickerChatAttachment:
 * @id: the stored id
 * @name: its name as sent ("pasted-2026-12-02.png")
 * @mime: its type (image/png, image/jpeg, image/gif, image/webp)
 * @path: the file holding its bytes
 * @size: its size in bytes
 * @width: its width in pixels, 0 when unknown
 * @height: its height in pixels, 0 when unknown
 *
 * An image sent with a message.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64  id;
	gchar  *name;
	gchar  *mime;
	gchar  *path;
	gint64  size;
	gint    width;
	gint    height;
} TickerChatAttachment;

GType
ticker_chat_attachment_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_ATTACHMENT (ticker_chat_attachment_get_type())

TickerChatAttachment *
ticker_chat_attachment_ref(
	TickerChatAttachment *self
);

void
ticker_chat_attachment_unref(
	TickerChatAttachment *self
);

GBytes *
ticker_chat_attachment_load(
	TickerChatAttachment  *self,
	GError               **error
);

/**
 * TickerChatMessage:
 * @id: the stored id
 * @session_id: its session
 * @role: who it is from
 * @text: its text (markdown, from an agent)
 * @steps: (nullable): what the agent did on the way, as JSON: an array of
 *   {"kind", "name", "text"} objects (tools used, thinking, status)
 * @cost_micros: what the turn cost in millionths of a dollar, -1 unknown
 * @created: when (microseconds since the epoch)
 * @attachments: (element-type TickerChatAttachment): its images
 *
 * A message of a chat session.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64          id;
	gint64          session_id;
	TickerChatRole  role;
	gchar          *text;
	gchar          *steps;
	gint64          cost_micros;
	gint64          created;
	GPtrArray      *attachments;
} TickerChatMessage;

GType
ticker_chat_message_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_MESSAGE (ticker_chat_message_get_type())

TickerChatMessage *
ticker_chat_message_ref(
	TickerChatMessage *self
);

void
ticker_chat_message_unref(
	TickerChatMessage *self
);

/**
 * TickerChatImage:
 * @name: its name
 * @mime: its type
 * @data: its bytes
 *
 * An image to send: what ticker_chat_store_add_message() stores.
 */
typedef struct
{
	gchar  *name;
	gchar  *mime;
	GBytes *data;
} TickerChatImage;

GType
ticker_chat_image_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_CHAT_IMAGE (ticker_chat_image_get_type())

TickerChatImage *
ticker_chat_image_new(
	const gchar *name,
	const gchar *mime,
	GBytes      *data
);

TickerChatImage *
ticker_chat_image_new_from_file(
	const gchar  *path,
	GError      **error
);

TickerChatImage *
ticker_chat_image_copy(
	const TickerChatImage *self
);

void
ticker_chat_image_free(
	TickerChatImage *self
);

gboolean
ticker_chat_image_check(
	const TickerChatImage  *self,
	GError                **error
);

gboolean
ticker_chat_image_get_size(
	GBytes *data,
	gint   *width,
	gint   *height
);

#define TICKER_TYPE_CHAT_STORE (ticker_chat_store_get_type())

G_DECLARE_FINAL_TYPE(TickerChatStore, ticker_chat_store, TICKER, CHAT_STORE, GObject)

TickerChatStore *
ticker_chat_store_new(
	TickerStore *store,
	const gchar *directory
);

const gchar *
ticker_chat_store_get_directory(
	TickerChatStore *self
);

GPtrArray *
ticker_chat_store_list_sessions(
	TickerChatStore  *self,
	GError          **error
);

TickerChatSession *
ticker_chat_store_get_session(
	TickerChatStore  *self,
	gint64            id,
	GError          **error
);

TickerChatSession *
ticker_chat_store_create_session(
	TickerChatStore       *self,
	const gchar           *title,
	const gchar           *provider,
	const gchar           *model,
	const gchar           *effort,
	TickerChatPermission   permission,
	GError               **error
);

gboolean
ticker_chat_store_update_session(
	TickerChatStore    *self,
	TickerChatSession  *session,
	GError            **error
);

gboolean
ticker_chat_store_delete_session(
	TickerChatStore  *self,
	gint64            id,
	GError          **error
);

GPtrArray *
ticker_chat_store_list_messages(
	TickerChatStore  *self,
	gint64            session_id,
	GError          **error
);

TickerChatMessage *
ticker_chat_store_add_message(
	TickerChatStore  *self,
	gint64            session_id,
	TickerChatRole    role,
	const gchar      *text,
	const gchar      *steps,
	gint64            cost_micros,
	GPtrArray        *images,
	GError          **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatSession, ticker_chat_session_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatAttachment, ticker_chat_attachment_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatMessage, ticker_chat_message_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerChatImage, ticker_chat_image_free)

G_END_DECLS

#endif /* TICKER_CHAT_STORE_H */
