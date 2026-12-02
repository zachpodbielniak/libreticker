/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-chat-store.c - chat sessions, messages and images (see
 * ticker-chat-store.h).
 *
 * Every write goes through here. Adding a message with images is one
 * transaction: the image files are written first (content-addressed, so a
 * file already there is reused), then the rows; a failure removes nothing
 * that another message still refers to. Deleting a session removes its
 * rows (the foreign keys cascade) and then every image file no remaining
 * attachment refers to.
 */

#include <string.h>

#include <glib/gstdio.h>

#include "ticker.h"
#include "../store/ticker-store-private.h"
#include "../config/ticker-yaml-private.h"

G_DEFINE_ENUM_TYPE(TickerChatPermission, ticker_chat_permission,
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_PERMISSION_READ, "read"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_PERMISSION_CHANGES, "changes"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_PERMISSION_ALL, "all"))

G_DEFINE_ENUM_TYPE(TickerChatRole, ticker_chat_role,
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_ROLE_USER, "user"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_ROLE_ASSISTANT, "assistant"),
	G_DEFINE_ENUM_VALUE(TICKER_CHAT_ROLE_ERROR, "error"))

G_DEFINE_BOXED_TYPE(TickerChatSession, ticker_chat_session, ticker_chat_session_ref, ticker_chat_session_unref)
G_DEFINE_BOXED_TYPE(TickerChatAttachment, ticker_chat_attachment, ticker_chat_attachment_ref,
	ticker_chat_attachment_unref)
G_DEFINE_BOXED_TYPE(TickerChatMessage, ticker_chat_message, ticker_chat_message_ref, ticker_chat_message_unref)
G_DEFINE_BOXED_TYPE(TickerChatImage, ticker_chat_image, ticker_chat_image_copy, ticker_chat_image_free)

struct _TickerChatStore
{
	GObject parent_instance;

	TickerStore *store;
	gchar       *directory;
	gboolean     temporary;   /* made for an in-memory database: removed with the store */
};

G_DEFINE_FINAL_TYPE(TickerChatStore, ticker_chat_store, G_TYPE_OBJECT)

enum
{
	SIGNAL_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

#define SESSION_COLUMNS "id, title, provider, model, effort, permission, cli_session_id, created_at, updated_at"

/* ===========================================================================
 * Boxed values
 * ========================================================================= */

/**
 * ticker_chat_session_ref:
 * @self: a session
 *
 * Returns: (transfer full): @self
 */
TickerChatSession *
ticker_chat_session_ref(
	TickerChatSession *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_chat_session_unref:
 * @self: a session
 *
 * Drops a reference.
 */
void
ticker_chat_session_unref(
	TickerChatSession *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->title);
	g_free(self->provider);
	g_free(self->model);
	g_free(self->effort);
	g_free(self->cli_session_id);
	g_free(self);
}

/**
 * ticker_chat_attachment_ref:
 * @self: an attachment
 *
 * Returns: (transfer full): @self
 */
TickerChatAttachment *
ticker_chat_attachment_ref(
	TickerChatAttachment *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_chat_attachment_unref:
 * @self: an attachment
 *
 * Drops a reference.
 */
void
ticker_chat_attachment_unref(
	TickerChatAttachment *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->mime);
	g_free(self->path);
	g_free(self);
}

/**
 * ticker_chat_attachment_load:
 * @self: an attachment
 * @error: return location for a %TICKER_ERROR_IO error
 *
 * Returns: (transfer full) (nullable): its bytes
 */
GBytes *
ticker_chat_attachment_load(
	TickerChatAttachment  *self,
	GError               **error
){
	gchar *contents = NULL;
	gsize length = 0;
	g_autoptr(GError) cause = NULL;

	g_return_val_if_fail(self != NULL, NULL);

	if (!g_file_get_contents(self->path, &contents, &length, &cause)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "the image %s cannot be read: %s", self->name,
			cause->message);
		return NULL;
	}
	return g_bytes_new_take(contents, length);
}

/**
 * ticker_chat_message_ref:
 * @self: a message
 *
 * Returns: (transfer full): @self
 */
TickerChatMessage *
ticker_chat_message_ref(
	TickerChatMessage *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_chat_message_unref:
 * @self: a message
 *
 * Drops a reference.
 */
void
ticker_chat_message_unref(
	TickerChatMessage *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->text);
	g_free(self->steps);
	g_ptr_array_unref(self->attachments);
	g_free(self);
}

/**
 * ticker_chat_image_new:
 * @name: its name
 * @mime: its type
 * @data: its bytes
 *
 * Returns: (transfer full): an image to send
 */
TickerChatImage *
ticker_chat_image_new(
	const gchar *name,
	const gchar *mime,
	GBytes      *data
){
	TickerChatImage *self;

	g_return_val_if_fail(data != NULL, NULL);

	self = g_new0(TickerChatImage, 1);
	self->name = g_strdup(name != NULL && *name != '\0' ? name : "image");
	self->mime = g_strdup(mime != NULL ? mime : "application/octet-stream");
	self->data = g_bytes_ref(data);
	return self;
}

/**
 * ticker_chat_image_copy:
 * @self: an image
 *
 * Returns: (transfer full): a copy (sharing the bytes)
 */
TickerChatImage *
ticker_chat_image_copy(
	const TickerChatImage *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return ticker_chat_image_new(self->name, self->mime, self->data);
}

/**
 * ticker_chat_image_free:
 * @self: an image
 *
 * Frees it.
 */
void
ticker_chat_image_free(
	TickerChatImage *self
){
	if (self == NULL)
		return;
	g_free(self->name);
	g_free(self->mime);
	g_bytes_unref(self->data);
	g_free(self);
}

/* the image type its first bytes say, whatever the name claims; NULL for none */
static const gchar *
sniff_mime(
	GBytes *data
){
	gsize length;
	const guchar *p = g_bytes_get_data(data, &length);

	if (length >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0)
		return "image/png";
	if (length >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF)
		return "image/jpeg";
	if (length >= 6 && (memcmp(p, "GIF87a", 6) == 0 || memcmp(p, "GIF89a", 6) == 0))
		return "image/gif";
	if (length >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0)
		return "image/webp";
	return NULL;
}

/**
 * ticker_chat_image_new_from_file:
 * @path: an image file
 * @error: return location for a %TICKER_ERROR_IO or
 *   %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Reads an image, its type taken from its contents, and checks it
 * (ticker_chat_image_check()).
 *
 * Returns: (transfer full) (nullable): the image
 */
TickerChatImage *
ticker_chat_image_new_from_file(
	const gchar  *path,
	GError      **error
){
	g_autoptr(GError) cause = NULL;
	g_autoptr(GBytes) data = NULL;
	g_autofree gchar *name = NULL;
	TickerChatImage *image;
	gchar *contents = NULL;
	gsize length = 0;
	GStatBuf st;

	g_return_val_if_fail(path != NULL, NULL);

	/* refuse what is too large before reading it */
	if (g_stat(path, &st) == 0 && st.st_size > TICKER_CHAT_ATTACHMENT_MAX) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s is larger than %d MiB, the most an image may be", path, TICKER_CHAT_ATTACHMENT_MAX / (1024 * 1024));
		return NULL;
	}
	if (!g_file_get_contents(path, &contents, &length, &cause)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "%s", cause->message);
		return NULL;
	}
	data = g_bytes_new_take(contents, length);
	name = g_path_get_basename(path);
	image = ticker_chat_image_new(name, sniff_mime(data), data);
	if (!ticker_chat_image_check(image, error)) {
		ticker_chat_image_free(image);
		return NULL;
	}
	return image;
}

/**
 * ticker_chat_image_check:
 * @self: an image
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * An image is sent when it is a PNG, JPEG, GIF or WebP (by its bytes, not
 * only its name), not empty and at most %TICKER_CHAT_ATTACHMENT_MAX bytes.
 *
 * Returns: whether it may be sent
 */
gboolean
ticker_chat_image_check(
	const TickerChatImage  *self,
	GError                **error
){
	const gchar *actual;
	gsize length;

	g_return_val_if_fail(self != NULL, FALSE);

	length = g_bytes_get_size(self->data);
	if (length == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s is empty", self->name);
		return FALSE;
	}
	if (length > TICKER_CHAT_ATTACHMENT_MAX) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s is larger than %d MiB, the most an image may be", self->name,
			TICKER_CHAT_ATTACHMENT_MAX / (1024 * 1024));
		return FALSE;
	}
	actual = sniff_mime(self->data);
	if (actual == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s is not an image libreticker can send (PNG, JPEG, GIF or WebP)", self->name);
		return FALSE;
	}
	if (g_strcmp0(actual, self->mime) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s says it is %s but is %s", self->name,
			self->mime, actual);
		return FALSE;
	}
	return TRUE;
}

static guint32
be32(
	const guchar *p
){
	return ((guint32)p[0] << 24) | ((guint32)p[1] << 16) | ((guint32)p[2] << 8) | (guint32)p[3];
}

/**
 * ticker_chat_image_get_size:
 * @data: an image's bytes
 * @width: (out): its width, 0 when unknown
 * @height: (out): its height, 0 when unknown
 *
 * Reads the size from a PNG, GIF or JPEG header (WebP is not read).
 *
 * Returns: whether the size was found
 */
gboolean
ticker_chat_image_get_size(
	GBytes *data,
	gint   *width,
	gint   *height
){
	const guchar *p;
	gsize length;
	gsize i;

	g_return_val_if_fail(data != NULL && width != NULL && height != NULL, FALSE);

	*width = 0;
	*height = 0;
	p = g_bytes_get_data(data, &length);

	/* PNG: the IHDR chunk comes first */
	if (length >= 24 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(p + 12, "IHDR", 4) == 0) {
		*width = (gint)be32(p + 16);
		*height = (gint)be32(p + 20);
		return TRUE;
	}
	/* GIF: the logical screen, little-endian */
	if (length >= 10 && memcmp(p, "GIF8", 4) == 0) {
		*width = p[6] | (p[7] << 8);
		*height = p[8] | (p[9] << 8);
		return TRUE;
	}
	/* JPEG: walk the segments to the first start-of-frame */
	if (length >= 4 && p[0] == 0xFF && p[1] == 0xD8) {
		i = 2;
		while (i + 9 < length) {
			guint marker;
			guint segment;

			if (p[i] != 0xFF) {
				i++;
				continue;
			}
			marker = p[i + 1];
			segment = (p[i + 2] << 8) | p[i + 3];
			if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
				*height = (p[i + 5] << 8) | p[i + 6];
				*width = (p[i + 7] << 8) | p[i + 8];
				return TRUE;
			}
			if (segment < 2)
				break;
			i += 2 + segment;
		}
	}
	return FALSE;
}

/* ===========================================================================
 * The store
 * ========================================================================= */

static void
ticker_chat_store_finalize(
	GObject *object
){
	TickerChatStore *self = TICKER_CHAT_STORE(object);

	/* a temporary directory (an in-memory database) goes with it */
	if (self->temporary && self->directory != NULL) {
		g_autoptr(GDir) dir = g_dir_open(self->directory, 0, NULL);
		const gchar *name;

		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL) {
			g_autofree gchar *path = g_build_filename(self->directory, name, NULL);

			g_unlink(path);
		}
		g_rmdir(self->directory);
	}
	g_clear_object(&self->store);
	g_free(self->directory);

	G_OBJECT_CLASS(ticker_chat_store_parent_class)->finalize(object);
}

static void
ticker_chat_store_class_init(
	TickerChatStoreClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_chat_store_finalize;

	/**
	 * TickerChatStore::changed:
	 * @self: the chat store
	 * @session_id: the session that changed (created, renamed, deleted, a
	 *   message added)
	 *
	 * Something in the chat changed.
	 */
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
		NULL, G_TYPE_NONE, 1, G_TYPE_INT64);
}

static void
ticker_chat_store_init(
	TickerChatStore *self
){
	(void)self;
}

/**
 * ticker_chat_store_new:
 * @store: the store
 * @directory: (nullable): where image files go; %NULL for "<database>.chat"
 *   beside a file database, a temporary directory for an in-memory one
 *
 * Returns: (transfer full): the chat store
 */
TickerChatStore *
ticker_chat_store_new(
	TickerStore *store,
	const gchar *directory
){
	TickerChatStore *self;
	const gchar *path;

	g_return_val_if_fail(TICKER_IS_STORE(store), NULL);

	self = g_object_new(TICKER_TYPE_CHAT_STORE, NULL);
	self->store = g_object_ref(store);
	path = ticker_store_get_path(store);
	if (directory != NULL)
		self->directory = g_strdup(directory);
	else if (path != NULL && g_strcmp0(path, ":memory:") != 0)
		self->directory = g_strconcat(path, ".chat", NULL);
	/* an in-memory database's images are made when the first is sent */
	return self;
}

/* the directory, made (0700) when first needed */
static const gchar *
ensure_directory(
	TickerChatStore  *self,
	GError          **error
){
	if (self->directory == NULL) {
		self->directory = g_dir_make_tmp("libreticker-chat-XXXXXX", NULL);
		self->temporary = TRUE;
	}
	if (self->directory == NULL || g_mkdir_with_parents(self->directory, 0700) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "the chat directory %s cannot be made",
			self->directory != NULL ? self->directory : "(temporary)");
		return NULL;
	}
	return self->directory;
}

/**
 * ticker_chat_store_get_directory:
 * @self: the chat store
 *
 * Returns: (transfer none) (nullable): where image files go, %NULL until
 *   one is sent for an in-memory database
 */
const gchar *
ticker_chat_store_get_directory(
	TickerChatStore *self
){
	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	return self->directory;
}

static TickerChatSession *
session_from_row(
	OrmRow *row
){
	TickerChatSession *session = g_new0(TickerChatSession, 1);
	gint permission = 0;

	g_atomic_ref_count_init(&session->ref_count);
	session->id = orm_row_get_integer(row, 0);
	session->title = g_strdup(ticker_store_row_string(row, 1));
	session->provider = g_strdup(ticker_store_row_string(row, 2));
	session->model = g_strdup(ticker_store_row_string(row, 3));
	session->effort = g_strdup(ticker_store_row_string(row, 4));
	ticker_enum_from_nick(TICKER_TYPE_CHAT_PERMISSION, ticker_store_row_string(row, 5), &permission);
	session->permission = (TickerChatPermission)permission;
	session->cli_session_id = g_strdup(ticker_store_row_string(row, 6));
	session->created = orm_row_get_integer(row, 7);
	session->updated = orm_row_get_integer(row, 8);
	return session;
}

/**
 * ticker_chat_store_list_sessions:
 * @self: the chat store
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerChatSession) (nullable):
 *   every session, the most recently used first
 */
GPtrArray *
ticker_chat_store_list_sessions(
	TickerChatStore  *self,
	GError          **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *sessions;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT " SESSION_COLUMNS " FROM chat_sessions "
		"ORDER BY updated_at DESC, id DESC", NULL);
	if (result == NULL)
		return NULL;
	sessions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_session_unref);
	while (orm_result_next(result))
		g_ptr_array_add(sessions, session_from_row(orm_result_get_row(result)));
	return sessions;
}

/**
 * ticker_chat_store_get_session:
 * @self: the chat store
 * @id: a session's id
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the session
 */
TickerChatSession *
ticker_chat_store_get_session(
	TickerChatStore  *self,
	gint64            id,
	GError          **error
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT " SESSION_COLUMNS " FROM chat_sessions WHERE id = ?",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no chat session %" G_GINT64_FORMAT, id);
		return NULL;
	}
	return session_from_row(orm_result_get_row(result));
}

/* a title: trimmed, one line, at most 80 characters; "New chat" for none */
static gchar *
clean_title(
	const gchar *title
){
	g_autofree gchar *line = NULL;
	gchar *newline;

	if (title == NULL || !g_utf8_validate(title, -1, NULL))
		return g_strdup("New chat");
	line = g_strstrip(g_strdup(title));
	if ((newline = strpbrk(line, "\r\n")) != NULL)
		*newline = '\0';
	g_strstrip(line);
	if (*line == '\0')
		return g_strdup("New chat");
	if (g_utf8_strlen(line, -1) > 80) {
		g_autofree gchar *cut = g_utf8_substring(line, 0, 79);

		return g_strconcat(cut, "…", NULL);
	}
	return g_steal_pointer(&line);
}

static gint64
last_insert_id(
	TickerChatStore *self
){
	g_autoptr(OrmResult) result = ticker_store_query(self->store, NULL, "SELECT last_insert_rowid()", NULL);

	return result != NULL && orm_result_next(result) ? orm_row_get_integer(orm_result_get_row(result), 0) : 0;
}

/**
 * ticker_chat_store_create_session:
 * @self: the chat store
 * @title: (nullable): its title; %NULL or blank for "New chat"
 * @provider: the CLI agent's id
 * @model: (nullable): the model; %NULL for the provider's default
 * @effort: (nullable): the effort; %NULL for the default
 * @permission: what its agent may do
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the new session
 */
TickerChatSession *
ticker_chat_store_create_session(
	TickerChatStore       *self,
	const gchar           *title,
	const gchar           *provider,
	const gchar           *model,
	const gchar           *effort,
	TickerChatPermission   permission,
	GError               **error
){
	g_autofree gchar *clean = clean_title(title);
	gint64 now = g_get_real_time();
	gint64 id;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	if (provider == NULL || *provider == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a chat session needs a provider");
		return NULL;
	}
	if (!ticker_store_exec(self->store, error,
			"INSERT INTO chat_sessions (title, provider, model, effort, permission, created_at, updated_at) "
			"VALUES (?,?,?,?,?,?,?)", ticker_store_value_string(clean), ticker_store_value_string(provider),
			ticker_store_value_string(model != NULL && *model != '\0' ? model : NULL),
			ticker_store_value_string(effort != NULL && *effort != '\0' ? effort : NULL),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_CHAT_PERMISSION, permission)),
			ticker_store_value_int(now), ticker_store_value_int(now), NULL))
		return NULL;
	id = last_insert_id(self);
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, id);
	return ticker_chat_store_get_session(self, id, error);
}

/**
 * ticker_chat_store_update_session:
 * @self: the chat store
 * @session: a session, changed: its title, provider, model, effort,
 *   permission or agent session id are written
 * @error: return location for an error
 *
 * A changed provider forgets the agent's session: another CLI cannot
 * resume it.
 *
 * Returns: whether it was written
 */
gboolean
ticker_chat_store_update_session(
	TickerChatStore    *self,
	TickerChatSession  *session,
	GError            **error
){
	g_autoptr(TickerChatSession) stored = NULL;
	g_autofree gchar *clean = NULL;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), FALSE);
	g_return_val_if_fail(session != NULL, FALSE);

	stored = ticker_chat_store_get_session(self, session->id, error);
	if (stored == NULL)
		return FALSE;
	if (session->provider == NULL || *session->provider == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a chat session needs a provider");
		return FALSE;
	}
	if (g_strcmp0(stored->provider, session->provider) != 0)
		g_clear_pointer(&session->cli_session_id, g_free);
	clean = clean_title(session->title);
	g_free(session->title);
	session->title = g_strdup(clean);
	if (!ticker_store_exec(self->store, error,
			"UPDATE chat_sessions SET title = ?, provider = ?, model = ?, effort = ?, permission = ?, "
			"cli_session_id = ? WHERE id = ?", ticker_store_value_string(session->title),
			ticker_store_value_string(session->provider),
			ticker_store_value_string(session->model != NULL && *session->model != '\0' ? session->model : NULL),
			ticker_store_value_string(session->effort != NULL && *session->effort != '\0' ? session->effort : NULL),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_CHAT_PERMISSION, session->permission)),
			ticker_store_value_string(session->cli_session_id), ticker_store_value_int(session->id), NULL))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, session->id);
	return TRUE;
}

/* removes each of @paths no attachment refers to any more */
static void
remove_unreferenced(
	TickerChatStore *self,
	GPtrArray       *paths
){
	guint i;

	for (i = 0; i < paths->len; i++) {
		const gchar *path = g_ptr_array_index(paths, i);
		g_autoptr(OrmResult) result = ticker_store_query(self->store, NULL,
			"SELECT COUNT(*) FROM chat_attachments WHERE path = ?", ticker_store_value_string(path), NULL);

		if (result != NULL && orm_result_next(result) && orm_row_get_integer(orm_result_get_row(result), 0) == 0)
			g_unlink(path);
	}
}

/**
 * ticker_chat_store_delete_session:
 * @self: the chat store
 * @id: a session's id
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Deletes a session, its messages and the image files no other message
 * refers to.
 *
 * Returns: whether it was deleted
 */
gboolean
ticker_chat_store_delete_session(
	TickerChatStore  *self,
	gint64            id,
	GError          **error
){
	g_autoptr(TickerChatSession) session = NULL;
	g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), FALSE);

	session = ticker_chat_store_get_session(self, id, error);
	if (session == NULL)
		return FALSE;
	result = ticker_store_query(self->store, error, "SELECT a.path FROM chat_attachments a JOIN chat_messages m "
		"ON a.message_id = m.id WHERE m.session_id = ?", ticker_store_value_int(id), NULL);
	if (result == NULL)
		return FALSE;
	while (orm_result_next(result))
		g_ptr_array_add(paths, g_strdup(ticker_store_row_string(orm_result_get_row(result), 0)));
	if (!ticker_store_begin(self->store, error))
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM chat_attachments WHERE message_id IN "
			"(SELECT id FROM chat_messages WHERE session_id = ?)", ticker_store_value_int(id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM chat_messages WHERE session_id = ?",
			ticker_store_value_int(id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM chat_sessions WHERE id = ?", ticker_store_value_int(id),
			NULL)) {
		ticker_store_rollback(self->store);
		return FALSE;
	}
	if (!ticker_store_commit(self->store, error))
		return FALSE;
	remove_unreferenced(self, paths);
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, id);
	return TRUE;
}

static TickerChatAttachment *
attachment_from_row(
	OrmRow *row
){
	TickerChatAttachment *attachment = g_new0(TickerChatAttachment, 1);

	g_atomic_ref_count_init(&attachment->ref_count);
	attachment->id = orm_row_get_integer(row, 0);
	attachment->name = g_strdup(ticker_store_row_string(row, 2));
	attachment->mime = g_strdup(ticker_store_row_string(row, 3));
	attachment->path = g_strdup(ticker_store_row_string(row, 4));
	attachment->size = orm_row_get_integer(row, 5);
	attachment->width = (gint)orm_row_get_integer(row, 6);
	attachment->height = (gint)orm_row_get_integer(row, 7);
	return attachment;
}

static TickerChatMessage *
message_new(
	void
){
	TickerChatMessage *message = g_new0(TickerChatMessage, 1);

	g_atomic_ref_count_init(&message->ref_count);
	message->attachments = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_attachment_unref);
	message->cost_micros = -1;
	return message;
}

/**
 * ticker_chat_store_list_messages:
 * @self: the chat store
 * @session_id: a session's id
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type TickerChatMessage) (nullable):
 *   its messages, oldest first, with their images
 */
GPtrArray *
ticker_chat_store_list_messages(
	TickerChatStore  *self,
	gint64            session_id,
	GError          **error
){
	g_autoptr(TickerChatSession) session = NULL;
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(OrmResult) attachments = NULL;
	g_autoptr(GHashTable) by_id = g_hash_table_new(g_int64_hash, g_int64_equal);
	GPtrArray *messages;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	session = ticker_chat_store_get_session(self, session_id, error);
	if (session == NULL)
		return NULL;
	result = ticker_store_query(self->store, error, "SELECT id, role, text, steps, cost_micros, created_at "
		"FROM chat_messages WHERE session_id = ? ORDER BY id", ticker_store_value_int(session_id), NULL);
	if (result == NULL)
		return NULL;
	messages = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_message_unref);
	while (orm_result_next(result)) {
		OrmRow *row = orm_result_get_row(result);
		TickerChatMessage *message = message_new();
		gint role = 0;

		message->id = orm_row_get_integer(row, 0);
		message->session_id = session_id;
		ticker_enum_from_nick(TICKER_TYPE_CHAT_ROLE, ticker_store_row_string(row, 1), &role);
		message->role = (TickerChatRole)role;
		message->text = g_strdup(ticker_store_row_string(row, 2));
		message->steps = g_strdup(ticker_store_row_string(row, 3));
		message->cost_micros = orm_row_get_integer(row, 4);
		message->created = orm_row_get_integer(row, 5);
		if (message->text == NULL)
			message->text = g_strdup("");
		g_ptr_array_add(messages, message);
		g_hash_table_insert(by_id, &message->id, message);
	}

	/* the images, each to its message */
	attachments = ticker_store_query(self->store, error, "SELECT a.id, a.message_id, a.name, a.mime, a.path, a.size, "
		"a.width, a.height FROM chat_attachments a JOIN chat_messages m ON a.message_id = m.id "
		"WHERE m.session_id = ? ORDER BY a.id", ticker_store_value_int(session_id), NULL);
	if (attachments == NULL) {
		g_ptr_array_unref(messages);
		return NULL;
	}
	while (orm_result_next(attachments)) {
		OrmRow *row = orm_result_get_row(attachments);
		gint64 message_id = orm_row_get_integer(row, 1);
		TickerChatMessage *message = g_hash_table_lookup(by_id, &message_id);

		if (message != NULL)
			g_ptr_array_add(message->attachments, attachment_from_row(row));
	}
	return messages;
}

/* writes @image as <directory>/<sha256>.<ext>, 0600, unless it is there */
static gchar *
write_image(
	TickerChatStore  *self,
	TickerChatImage  *image,
	GError          **error
){
	static const struct
	{
		const gchar *mime;
		const gchar *ext;
	} exts[] = { { "image/png", "png" }, { "image/jpeg", "jpg" }, { "image/gif", "gif" }, { "image/webp", "webp" } };
	g_autofree gchar *digest = NULL;
	g_autofree gchar *file = NULL;
	g_autoptr(GError) cause = NULL;
	const gchar *directory;
	const gchar *ext = "bin";
	gchar *path;
	guint i;

	directory = ensure_directory(self, error);
	if (directory == NULL)
		return NULL;
	for (i = 0; i < G_N_ELEMENTS(exts); i++)
		if (g_strcmp0(image->mime, exts[i].mime) == 0)
			ext = exts[i].ext;
	digest = g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, image->data);
	file = g_strconcat(digest, ".", ext, NULL);
	path = g_build_filename(directory, file, NULL);
	if (g_file_test(path, G_FILE_TEST_EXISTS))
		return path;
	if (!g_file_set_contents_full(path, g_bytes_get_data(image->data, NULL), (gssize)g_bytes_get_size(image->data),
			G_FILE_SET_CONTENTS_CONSISTENT, 0600, &cause)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "the image %s cannot be saved: %s", image->name,
			cause->message);
		g_free(path);
		return NULL;
	}
	return path;
}

/**
 * ticker_chat_store_add_message:
 * @self: the chat store
 * @session_id: a session's id
 * @role: who it is from
 * @text: its text
 * @steps: (nullable): what the agent did, as JSON
 * @cost_micros: what the turn cost, -1 when unknown
 * @images: (element-type TickerChatImage) (nullable): images sent with it;
 *   each is checked (ticker_chat_image_check())
 * @error: return location for an error
 *
 * Stores a message and its images in one transaction, and marks the
 * session used now.
 *
 * Returns: (transfer full) (nullable): the stored message
 */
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
){
	g_autoptr(TickerChatSession) session = NULL;
	g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
	TickerChatMessage *message;
	gint64 now = g_get_real_time();
	guint i;

	g_return_val_if_fail(TICKER_IS_CHAT_STORE(self), NULL);

	session = ticker_chat_store_get_session(self, session_id, error);
	if (session == NULL)
		return NULL;
	if (text == NULL || !g_utf8_validate(text, -1, NULL)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a message must be UTF-8 text");
		return NULL;
	}

	/* the images: checked, then their files */
	for (i = 0; images != NULL && i < images->len; i++) {
		TickerChatImage *image = g_ptr_array_index(images, i);
		gchar *path;

		if (!ticker_chat_image_check(image, error))
			return NULL;
		path = write_image(self, image, error);
		if (path == NULL)
			return NULL;
		g_ptr_array_add(paths, path);
	}

	/* the rows */
	if (!ticker_store_begin(self->store, error))
		return NULL;
	message = message_new();
	message->session_id = session_id;
	message->role = role;
	message->text = g_strdup(text);
	message->steps = g_strdup(steps);
	message->cost_micros = cost_micros;
	message->created = now;
	if (!ticker_store_exec(self->store, error, "INSERT INTO chat_messages (session_id, role, text, steps, "
			"cost_micros, created_at) VALUES (?,?,?,?,?,?)", ticker_store_value_int(session_id),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_CHAT_ROLE, role)),
			ticker_store_value_string(text), ticker_store_value_string(steps), ticker_store_value_int(cost_micros),
			ticker_store_value_int(now), NULL))
		goto failed;
	message->id = last_insert_id(self);
	for (i = 0; images != NULL && i < images->len; i++) {
		TickerChatImage *image = g_ptr_array_index(images, i);
		TickerChatAttachment *attachment = g_new0(TickerChatAttachment, 1);

		g_atomic_ref_count_init(&attachment->ref_count);
		attachment->name = g_strdup(image->name);
		attachment->mime = g_strdup(image->mime);
		attachment->path = g_strdup(g_ptr_array_index(paths, i));
		attachment->size = (gint64)g_bytes_get_size(image->data);
		ticker_chat_image_get_size(image->data, &attachment->width, &attachment->height);
		g_ptr_array_add(message->attachments, attachment);
		if (!ticker_store_exec(self->store, error, "INSERT INTO chat_attachments (message_id, name, mime, path, "
				"size, width, height) VALUES (?,?,?,?,?,?,?)", ticker_store_value_int(message->id),
				ticker_store_value_string(attachment->name), ticker_store_value_string(attachment->mime),
				ticker_store_value_string(attachment->path), ticker_store_value_int(attachment->size),
				ticker_store_value_int(attachment->width), ticker_store_value_int(attachment->height), NULL))
			goto failed;
		attachment->id = last_insert_id(self);
	}
	if (!ticker_store_exec(self->store, error, "UPDATE chat_sessions SET updated_at = ? WHERE id = ?",
			ticker_store_value_int(now), ticker_store_value_int(session_id), NULL) ||
	    !ticker_store_commit(self->store, error))
		goto failed;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, session_id);
	return message;

failed:
	ticker_store_rollback(self->store);
	ticker_chat_message_unref(message);
	remove_unreferenced(self, paths);
	return NULL;
}
