/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-chat.c - the chat: sessions, messages and images in the store,
 * markdown for GTK and the terminal, the provider catalog, turns with a
 * CLI agent (tests/fixtures/chat/fake-claude standing in for Claude Code,
 * libreticker-mcp from the build), and the chat.* commands.
 *
 * Turns cover the agent answering (tools, thinking, cost, its session
 * resumed), what it is given (the MCP config, permissions, the allowed
 * tools, images), and every way a turn ends badly: an agent missing,
 * failing, talking nonsense, hanging until stopped or timed out; no MCP
 * server; a second turn at once; a session deleted underneath.
 */

#include <string.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

/* the start of a 3x2 PNG and of a 3x2 JPEG: enough for their headers */
static const guchar png_bytes[] = {
	0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 3, 0, 0, 0, 2, 8, 6, 0, 0,
	0, 0x12, 0x34, 0x56, 0x78
};
static const guchar jpeg_bytes[] = {
	0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0,
	0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x02, 0x00, 0x03, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01,
	0xFF, 0xD9
};

typedef struct
{
	gchar         *dir;        /* everything this test writes */
	gchar         *log;        /* what fake-claude records */
	TickerContext *context;
	TickerChatStore *chat;
	TickerChatAgent *agent;
} Fixture;

static gchar *
fake_claude(
	void
){
	return g_build_filename(TICKER_TEST_SRCDIR, "fixtures", "chat", "fake-claude", NULL);
}

static void
fixture_setup(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerConfig) config = ticker_config_new();
	g_autofree gchar *claude = fake_claude();
	g_autofree gchar *database = NULL;
	g_autofree gchar *state = NULL;

	(void)data;
	fixture->dir = g_dir_make_tmp("ticker-chat-XXXXXX", NULL);
	fixture->log = g_build_filename(fixture->dir, "log", NULL);
	database = g_build_filename(fixture->dir, "ticker.db", NULL);
	state = g_build_filename(fixture->dir, "state", NULL);
	g_setenv("XDG_STATE_HOME", state, TRUE);
	g_setenv("LIBRETICKER_CHAT_CLAUDE_CODE", claude, TRUE);
	g_setenv("FAKE_CLAUDE_LOG", fixture->log, TRUE);
	g_unsetenv("FAKE_CLAUDE_MODE");
	g_unsetenv("FAKE_CLAUDE_TEXT");
	g_unsetenv("FAKE_CLAUDE_SESSION");
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	ticker_config_set_database(config, database);
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
	g_assert_nonnull(fixture->context);
	fixture->chat = ticker_context_get_chat_store(fixture->context);
	fixture->agent = ticker_context_get_chat_agent(fixture->context);
}

/* removes @path and everything in it */
static void
remove_tree(
	const gchar *path
){
	g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
	const gchar *name;

	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *child = g_build_filename(path, name, NULL);

		if (g_file_test(child, G_FILE_TEST_IS_DIR) && !g_file_test(child, G_FILE_TEST_IS_SYMLINK))
			remove_tree(child);
		else
			g_unlink(child);
	}
	g_rmdir(path);
}

static void
fixture_teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&fixture->context);
	remove_tree(fixture->dir);
	g_free(fixture->dir);
	g_free(fixture->log);
}

static TickerChatSession *
new_session(
	Fixture              *fixture,
	TickerChatPermission  permission
){
	g_autoptr(GError) error = NULL;
	TickerChatSession *session = ticker_chat_store_create_session(fixture->chat, NULL, "claude-code", NULL, NULL,
		permission, &error);

	g_assert_no_error(error);
	return session;
}

static TickerChatImage *
png(
	void
){
	g_autoptr(GBytes) data = g_bytes_new_static(png_bytes, sizeof(png_bytes));

	return ticker_chat_image_new("shot.png", "image/png", data);
}

/* a file fake-claude wrote, "" when it did not */
static gchar *
logged(
	Fixture     *fixture,
	const gchar *name
){
	g_autofree gchar *path = g_build_filename(fixture->log, name, NULL);
	gchar *contents = NULL;

	if (!g_file_get_contents(path, &contents, NULL, NULL))
		return g_strdup("");
	return contents;
}

/* whether fake-claude was run with @flag followed by @value (or alone when NULL) */
static gboolean
ran_with(
	Fixture     *fixture,
	const gchar *flag,
	const gchar *value
){
	g_autofree gchar *argv = logged(fixture, "argv");
	g_auto(GStrv) lines = g_strsplit(argv, "\n", -1);
	guint i;

	for (i = 0; lines[i] != NULL; i++)
		if (g_strcmp0(lines[i], flag) == 0 && (value == NULL || g_strcmp0(lines[i + 1], value) == 0))
			return TRUE;
	return FALSE;
}

typedef struct
{
	GPtrArray *steps;
	guint      finished;
} Seen;

static void
on_step(
	TickerChatTurn *turn,
	TickerChatStep *step,
	gpointer        user_data
){
	(void)turn;
	g_ptr_array_add(((Seen *)user_data)->steps, ticker_chat_step_copy(step));
}

static void
on_finished(
	TickerChatTurn *turn,
	gpointer        user_data
){
	(void)turn;
	((Seen *)user_data)->finished++;
}

/* a turn to its end; the answer, or NULL with @error */
static TickerChatMessage *
send(
	Fixture      *fixture,
	gint64        session,
	const gchar  *text,
	GPtrArray    *images,
	Seen         *seen,
	GError      **error
){
	TickerTestWait wait;
	TickerChatTurn *turn;
	TickerChatMessage *answer;

	ticker_test_wait_init(&wait);
	ticker_chat_agent_send_async(fixture->agent, session, text, images, NULL, ticker_test_wait_callback, &wait);
	turn = ticker_chat_agent_get_turn(fixture->agent, session);
	if (turn != NULL && seen != NULL) {
		g_signal_connect(turn, "step", G_CALLBACK(on_step), seen);
		g_signal_connect(turn, "finished", G_CALLBACK(on_finished), seen);
	}
	answer = ticker_chat_agent_send_finish(fixture->agent, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return answer;
}

static GPtrArray *
messages_of(
	Fixture *fixture,
	gint64   session
){
	g_autoptr(GError) error = NULL;
	GPtrArray *messages = ticker_chat_store_list_messages(fixture->chat, session, &error);

	g_assert_no_error(error);
	return messages;
}

/* ===========================================================================
 * The store
 * ========================================================================= */

static void
test_sessions(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) first = NULL;
	g_autoptr(TickerChatSession) second = NULL;
	g_autoptr(TickerChatSession) found = NULL;
	g_autoptr(GPtrArray) sessions = NULL;
	g_autoptr(TickerChatMessage) message = NULL;

	(void)data;
	/* titles: a default, one line, unicode kept, long ones cut */
	first = ticker_chat_store_create_session(fixture->chat, "  \n ", "claude-code", NULL, NULL,
		TICKER_CHAT_PERMISSION_READ, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(first->title, ==, "New chat");
	g_assert_null(first->model);
	g_assert_cmpint(first->permission, ==, TICKER_CHAT_PERMISSION_READ);
	second = ticker_chat_store_create_session(fixture->chat, "Dividends — ünïcode <b>& \"quotes\"\nsecond line",
		"codex-cli", "gpt-6-astra", "high", TICKER_CHAT_PERMISSION_CHANGES, &error);
	g_assert_cmpstr(second->title, ==, "Dividends — ünïcode <b>& \"quotes\"");
	g_assert_cmpstr(second->model, ==, "gpt-6-astra");
	{
		g_autofree gchar *long_title = g_strnfill(200, 'x');
		g_autoptr(TickerChatSession) long_one = ticker_chat_store_create_session(fixture->chat, long_title,
			"claude-code", "", "", TICKER_CHAT_PERMISSION_ALL, &error);

		g_assert_cmpint(g_utf8_strlen(long_one->title, -1), ==, 80);
		g_assert_true(g_str_has_suffix(long_one->title, "…"));
		g_assert_null(long_one->model);
		g_assert_null(long_one->effort);
		g_assert_true(ticker_chat_store_delete_session(fixture->chat, long_one->id, &error));
	}

	/* the most recently used first: a message moves a session up */
	message = ticker_chat_store_add_message(fixture->chat, first->id, TICKER_CHAT_ROLE_USER, "hello", NULL, -1,
		NULL, &error);
	g_assert_no_error(error);
	sessions = ticker_chat_store_list_sessions(fixture->chat, &error);
	g_assert_cmpuint(sessions->len, ==, 2);
	g_assert_cmpint(((TickerChatSession *)g_ptr_array_index(sessions, 0))->id, ==, first->id);

	/* another provider forgets the agent's session */
	g_free(first->cli_session_id);
	first->cli_session_id = g_strdup("abc");
	g_assert_true(ticker_chat_store_update_session(fixture->chat, first, &error));
	found = ticker_chat_store_get_session(fixture->chat, first->id, &error);
	g_assert_cmpstr(found->cli_session_id, ==, "abc");
	g_free(found->provider);
	found->provider = g_strdup("codex-cli");
	g_assert_true(ticker_chat_store_update_session(fixture->chat, found, &error));
	g_clear_pointer(&found, ticker_chat_session_unref);
	found = ticker_chat_store_get_session(fixture->chat, first->id, &error);
	g_assert_null(found->cli_session_id);

	/* what is refused */
	g_assert_null(ticker_chat_store_create_session(fixture->chat, "x", "", NULL, NULL, TICKER_CHAT_PERMISSION_READ,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_chat_store_get_session(fixture->chat, 999, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(ticker_chat_store_add_message(fixture->chat, 999, TICKER_CHAT_ROLE_USER, "x", NULL, -1, NULL,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(ticker_chat_store_add_message(fixture->chat, first->id, TICKER_CHAT_ROLE_USER, "\xff\xfe", NULL,
		-1, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_chat_store_delete_session(fixture->chat, 999, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

static void
test_images(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) one = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(TickerChatSession) two = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(GPtrArray) images = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	g_autoptr(TickerChatMessage) message = NULL;
	g_autoptr(TickerChatMessage) again = NULL;
	g_autoptr(GBytes) loaded = NULL;
	g_autoptr(GPtrArray) messages = NULL;
	TickerChatAttachment *attachment;
	GStatBuf st;
	gint width;
	gint height;

	(void)data;
	/* sizes from the headers */
	{
		g_autoptr(GBytes) p = g_bytes_new_static(png_bytes, sizeof(png_bytes));
		g_autoptr(GBytes) j = g_bytes_new_static(jpeg_bytes, sizeof(jpeg_bytes));
		g_autoptr(GBytes) junk = g_bytes_new_static("junk", 4);

		g_assert_true(ticker_chat_image_get_size(p, &width, &height));
		g_assert_cmpint(width, ==, 3);
		g_assert_cmpint(height, ==, 2);
		g_assert_true(ticker_chat_image_get_size(j, &width, &height));
		g_assert_cmpint(width, ==, 3);
		g_assert_cmpint(height, ==, 2);
		g_assert_false(ticker_chat_image_get_size(junk, &width, &height));
		g_assert_cmpint(width, ==, 0);
	}

	/* stored: a 0600 file in a 0700 directory, its size read */
	g_ptr_array_add(images, png());
	message = ticker_chat_store_add_message(fixture->chat, one->id, TICKER_CHAT_ROLE_USER, "look", NULL, -1, images,
		&error);
	g_assert_no_error(error);
	g_assert_cmpuint(message->attachments->len, ==, 1);
	attachment = g_ptr_array_index(message->attachments, 0);
	g_assert_cmpstr(attachment->name, ==, "shot.png");
	g_assert_cmpint(attachment->width, ==, 3);
	g_assert_cmpint(attachment->size, ==, sizeof(png_bytes));
	g_assert_cmpint(g_stat(attachment->path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	g_assert_cmpint(g_stat(ticker_chat_store_get_directory(fixture->chat), &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0700);
	loaded = ticker_chat_attachment_load(attachment, &error);
	g_assert_cmpuint(g_bytes_get_size(loaded), ==, sizeof(png_bytes));
	messages = messages_of(fixture, one->id);
	g_assert_cmpuint(((TickerChatMessage *)g_ptr_array_index(messages, 0))->attachments->len, ==, 1);

	/* the same image in another session: one file, kept while either has it */
	again = ticker_chat_store_add_message(fixture->chat, two->id, TICKER_CHAT_ROLE_USER, "same", NULL, -1, images,
		&error);
	g_assert_cmpstr(((TickerChatAttachment *)g_ptr_array_index(again->attachments, 0))->path, ==, attachment->path);
	g_assert_true(ticker_chat_store_delete_session(fixture->chat, one->id, &error));
	g_assert_true(g_file_test(attachment->path, G_FILE_TEST_EXISTS));
	g_assert_true(ticker_chat_store_delete_session(fixture->chat, two->id, &error));
	g_assert_false(g_file_test(attachment->path, G_FILE_TEST_EXISTS));

	/* refused: empty, not an image, a type that lies, too large; nothing kept */
	{
		g_autoptr(TickerChatSession) three = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
		g_autoptr(GBytes) empty = g_bytes_new_static("", 0);
		g_autoptr(GBytes) text = g_bytes_new_static("just text", 9);
		g_autoptr(GBytes) jpeg = g_bytes_new_static(jpeg_bytes, sizeof(jpeg_bytes));
		g_autoptr(GBytes) huge = g_bytes_new_take(g_malloc0(TICKER_CHAT_ATTACHMENT_MAX + 1),
			TICKER_CHAT_ATTACHMENT_MAX + 1);
		TickerChatImage *bad[4];
		const gchar *says[] = { "is empty", "not an image", "says it is image/png but is image/jpeg", "larger than" };
		guint i;

		bad[0] = ticker_chat_image_new("e.png", "image/png", empty);
		bad[1] = ticker_chat_image_new("t.png", "image/png", text);
		bad[2] = ticker_chat_image_new("j.png", "image/png", jpeg);
		bad[3] = ticker_chat_image_new("h.png", "image/png", huge);
		for (i = 0; i < G_N_ELEMENTS(bad); i++) {
			g_autoptr(GPtrArray) one_bad = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
			g_autoptr(GPtrArray) none = NULL;

			g_ptr_array_add(one_bad, bad[i]);
			g_assert_null(ticker_chat_store_add_message(fixture->chat, three->id, TICKER_CHAT_ROLE_USER, "x", NULL,
				-1, one_bad, &error));
			g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
			if (strstr(error->message, says[i]) == NULL)
				g_error("expected '%s' in '%s'", says[i], error->message);
			g_clear_error(&error);
			none = messages_of(fixture, three->id);
			g_assert_cmpuint(none->len, ==, 0);
		}
	}

	/* from a file: its type from its bytes; a missing or oversized file */
	{
		g_autofree gchar *path = g_build_filename(fixture->dir, "pic.jpeg", NULL);
		g_autofree gchar *not_image = g_build_filename(fixture->dir, "notes.png", NULL);
		g_autoptr(TickerChatImage) image = NULL;

		g_assert_true(g_file_set_contents(path, (const gchar *)jpeg_bytes, sizeof(jpeg_bytes), NULL));
		image = ticker_chat_image_new_from_file(path, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(image->mime, ==, "image/jpeg");
		g_assert_cmpstr(image->name, ==, "pic.jpeg");
		g_assert_true(g_file_set_contents(not_image, "hello", -1, NULL));
		g_assert_null(ticker_chat_image_new_from_file(not_image, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_clear_error(&error);
		g_assert_null(ticker_chat_image_new_from_file("/nonexistent/x.png", &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_IO);
	}
}

/* ===========================================================================
 * Markdown
 * ========================================================================= */

static void
noop_start(
	GMarkupParseContext  *context,
	const gchar          *name,
	const gchar         **attribute_names,
	const gchar         **attribute_values,
	gpointer              user_data,
	GError              **error
){
	(void)context;
	(void)name;
	(void)attribute_names;
	(void)attribute_values;
	(void)user_data;
	(void)error;
}

/* Pango markup is well-formed XML once wrapped */
static void
assert_well_formed(
	const gchar *markup
){
	static const GMarkupParser parser = { noop_start, NULL, NULL, NULL, NULL };
	g_autofree gchar *wrapped = g_strconcat("<markup>", markup, "</markup>", NULL);
	g_autoptr(GMarkupParseContext) context = g_markup_parse_context_new(&parser, 0, NULL, NULL);
	g_autoptr(GError) error = NULL;

	g_markup_parse_context_parse(context, wrapped, -1, &error);
	if (error == NULL)
		g_markup_parse_context_end_parse(context, &error);
	if (error != NULL)
		g_error("not well-formed (%s): %s", error->message, markup);
}

static void
test_markdown(
	void
){
	const gchar *source =
		"# Income\n\n"
		"KO yields **2.9%**, *about* `0.51` a quarter. See [KO](https://example.org/?a=1&b=2).\n\n"
		"- one <script>alert(1)</script>\n- two & \"three\"\n\n"
		"1. first\n2. second\n\n"
		"> quoted\n\n"
		"| sym | yield |\n|---|---|\n| KO | 2.9% |\n\n"
		"```\ncode <here>\n```\n\n"
		"<div>raw</div>\n";
	g_autofree gchar *pango = ticker_markdown_to_pango(source);
	g_autofree gchar *text = ticker_markdown_to_text(source);
	g_autofree gchar *empty = ticker_markdown_to_pango(NULL);
	g_autofree gchar *invalid = ticker_markdown_to_text("\xff\xfe");

	assert_well_formed(pango);
	g_assert_nonnull(strstr(pango, "<b>2.9%</b>"));
	g_assert_nonnull(strstr(pango, "<i>about</i>"));
	g_assert_nonnull(strstr(pango, "<tt>0.51</tt>"));
	g_assert_nonnull(strstr(pango, "<a href=\"https://example.org/?a=1&amp;b=2\">KO</a>"));
	g_assert_nonnull(strstr(pango, "&lt;script&gt;"));
	g_assert_null(strstr(pango, "<script>"));
	g_assert_nonnull(strstr(pango, "• two &amp; &quot;three&quot;"));
	g_assert_nonnull(strstr(pango, "1. first\n2. second"));
	g_assert_nonnull(strstr(pango, "<tt>| sym | yield |\n|---|---|\n| KO | 2.9% |</tt>"));
	g_assert_nonnull(strstr(pango, "<tt>code &lt;here&gt;</tt>"));
	g_assert_nonnull(strstr(pango, "&lt;div&gt;raw&lt;/div&gt;"));
	g_assert_nonnull(strstr(pango, "weight=\"bold\""));

	g_assert_true(g_str_has_prefix(text, "Income\n\nKO yields 2.9%, about `0.51` a quarter."));
	g_assert_nonnull(strstr(text, "See KO <https://example.org/?a=1&b=2>."));
	g_assert_nonnull(strstr(text, "• one <script>alert(1)</script>"));
	g_assert_nonnull(strstr(text, "│ quoted"));
	g_assert_nonnull(strstr(text, "    code <here>"));
	g_assert_nonnull(strstr(text, "| KO | 2.9% |"));
	g_assert_cmpstr(empty, ==, "");
	g_assert_cmpstr(invalid, ==, "");

	/* hostile text from the agent never becomes markup */
	{
		g_autofree gchar *hostile = ticker_markdown_to_pango("</span><span size='999999'>x & y <<>> \x01");

		assert_well_formed(hostile);
		g_assert_null(strstr(hostile, "<span size"));
	}
}

/* ===========================================================================
 * Providers
 * ========================================================================= */

static void
on_models(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	(void)source;
	*(GAsyncResult **)user_data = g_object_ref(result);
}

static void
test_providers(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) providers = ticker_chat_providers_list();
	g_autoptr(TickerChatProvider) claude = ticker_chat_provider_lookup("claude-code");
	g_autoptr(TickerChatProvider) cursor = ticker_chat_provider_lookup("cursor");
	g_autofree gchar *found = NULL;
	g_autoptr(GError) error = NULL;
	GAsyncResult *result = NULL;
	g_auto(GStrv) models = NULL;

	(void)fixture;
	(void)data;
	g_assert_cmpuint(providers->len, ==, 7);
	g_assert_null(ticker_chat_provider_lookup("nope"));
	g_assert_null(ticker_chat_provider_lookup(NULL));
	g_assert_cmpstr(claude->label, ==, "Claude Code");
	g_assert_true(claude->images);
	g_assert_cmpstr(claude->default_model, ==, "sonnet");
	g_assert_true(ticker_chat_provider_takes_effort(claude, "max"));
	g_assert_true(ticker_chat_provider_takes_effort(claude, NULL));
	g_assert_false(ticker_chat_provider_takes_effort(claude, "ludicrous"));
	g_assert_false(ticker_chat_provider_takes_effort(cursor, "low"));

	/* the executable: the override when set (and executable), else none */
	found = ticker_chat_provider_find_executable(claude);
	g_assert_true(g_str_has_suffix(found, "fake-claude"));
	g_setenv("LIBRETICKER_CHAT_CLAUDE_CODE", "/nonexistent/claude", TRUE);
	g_clear_pointer(&found, g_free);
	found = ticker_chat_provider_find_executable(claude);
	g_assert_null(found);

	/* models: the default first */
	ticker_chat_list_models_async("claude-code", NULL, on_models, &result);
	while (result == NULL)
		g_main_context_iteration(NULL, TRUE);
	models = ticker_chat_list_models_finish(result, &error);
	g_object_unref(result);
	g_assert_no_error(error);
	g_assert_cmpstr(models[0], ==, "sonnet");
	g_assert_true(g_strv_contains((const gchar * const *)models, "opus"));
	result = NULL;
	ticker_chat_list_models_async("nope", NULL, on_models, &result);
	while (result == NULL)
		g_main_context_iteration(NULL, TRUE);
	g_assert_null(ticker_chat_list_models_finish(result, &error));
	g_object_unref(result);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

/* ===========================================================================
 * Turns
 * ========================================================================= */

static void
test_turn(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autoptr(TickerChatSession) after = NULL;
	g_autoptr(GPtrArray) messages = NULL;
	g_autoptr(GPtrArray) steps = NULL;
	g_autofree gchar *mcp = NULL;
	g_autofree gchar *mode = NULL;
	g_autofree gchar *cwd = NULL;
	g_autofree gchar *stdin_text = NULL;
	g_autofree gchar *database = g_build_filename(fixture->dir, "ticker.db", NULL);
	Seen seen = { g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_step_free), 0 };
	gboolean text_streamed = FALSE;
	guint i;

	(void)data;
	answer = send(fixture, session->id, "What does KO yield?", NULL, &seen, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(answer->text, ==, "KO yields **2.9%**.");
	g_assert_cmpint(answer->role, ==, TICKER_CHAT_ROLE_ASSISTANT);
	g_assert_cmpint(answer->cost_micros, ==, 12300);
	g_assert_null(ticker_chat_agent_get_turn(fixture->agent, session->id));
	g_assert_cmpuint(seen.finished, ==, 1);

	/* the steps: thinking, the tool (its prefix gone) and its answer */
	steps = ticker_chat_steps_from_json(answer->steps);
	g_assert_cmpuint(steps->len, >=, 3);
	{
		gboolean thought = FALSE;
		gboolean tool = FALSE;
		gboolean result = FALSE;

		for (i = 0; i < steps->len; i++) {
			TickerChatStep *step = g_ptr_array_index(steps, i);

			thought |= step->kind == TICKER_CHAT_STEP_THINKING && strstr(step->text, "look KO up") != NULL;
			tool |= step->kind == TICKER_CHAT_STEP_TOOL && g_strcmp0(step->name, "dividends_summary") == 0 &&
				strstr(step->text, "\"KO\"") != NULL;
			result |= step->kind == TICKER_CHAT_STEP_TOOL_RESULT && strstr(step->text, "0.029") != NULL;
		}
		g_assert_true(thought);
		g_assert_true(tool);
		g_assert_true(result);
	}
	for (i = 0; i < seen.steps->len; i++)
		text_streamed |= ((TickerChatStep *)g_ptr_array_index(seen.steps, i))->kind == TICKER_CHAT_STEP_TEXT;
	g_assert_true(text_streamed);

	/* both messages kept; the session titled and its agent session kept */
	messages = messages_of(fixture, session->id);
	g_assert_cmpuint(messages->len, ==, 2);
	g_assert_cmpstr(((TickerChatMessage *)g_ptr_array_index(messages, 0))->text, ==, "What does KO yield?");
	after = ticker_chat_store_get_session(fixture->chat, session->id, &error);
	g_assert_cmpstr(after->title, ==, "What does KO yield?");
	g_assert_cmpstr(after->cli_session_id, ==, "fake-session-1");

	/* what the agent was given: only libreticker's tools, the MCP server on
	 * this database at the session's permission, in a 0600 file */
	g_assert_true(ran_with(fixture, "--allowedTools", "mcp__libreticker__*"));
	g_assert_true(ran_with(fixture, "--permission-mode", "dontAsk"));
	g_assert_true(ran_with(fixture, "--strict-mcp-config", NULL));
	g_assert_true(ran_with(fixture, "--disallowedTools", "Bash"));
	g_assert_false(ran_with(fixture, "--dangerously-skip-permissions", NULL));
	g_assert_false(ran_with(fixture, "--resume", NULL));
	mcp = logged(fixture, "mcp.json");
	g_assert_nonnull(strstr(mcp, "libreticker-mcp\""));
	g_assert_nonnull(strstr(mcp, database));
	g_assert_nonnull(strstr(mcp, "\"--allow\",\n        \"read\""));
	g_assert_nonnull(strstr(mcp, "\"--demo\""));
	mode = logged(fixture, "mcp.mode");
	g_assert_cmpstr(g_strstrip(mode), ==, "600");
	cwd = logged(fixture, "cwd");
	g_assert_nonnull(strstr(cwd, "libreticker/chat/"));
	stdin_text = logged(fixture, "stdin");
	g_assert_nonnull(strstr(stdin_text, "What does KO yield?"));
	g_ptr_array_unref(seen.steps);
}

static void
test_resume(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(TickerChatSession) changed = NULL;
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autofree gchar *stdin_text = NULL;
	g_autofree gchar *mcp = NULL;

	(void)data;
	answer = send(fixture, session->id, "first", NULL, NULL, &error);
	g_assert_no_error(error);
	g_clear_pointer(&answer, ticker_chat_message_unref);

	/* a new agent runner on the same store (a restart) resumes it, with the
	 * permission raised in between */
	changed = ticker_chat_store_get_session(fixture->chat, session->id, &error);
	changed->permission = TICKER_CHAT_PERMISSION_CHANGES;
	g_assert_true(ticker_chat_store_update_session(fixture->chat, changed, &error));
	{
		g_autoptr(TickerChatAgent) restarted = ticker_chat_agent_new(fixture->chat,
			ticker_context_get_config(fixture->context));
		TickerTestWait wait;

		ticker_test_wait_init(&wait);
		ticker_chat_agent_send_async(restarted, session->id, "second", NULL, NULL, ticker_test_wait_callback, &wait);
		answer = ticker_chat_agent_send_finish(restarted, ticker_test_wait_run(&wait), &error);
		ticker_test_wait_clear(&wait);
	}
	g_assert_no_error(error);
	g_assert_true(ran_with(fixture, "--resume", "fake-session-1"));
	mcp = logged(fixture, "mcp.json");
	g_assert_nonnull(strstr(mcp, "\"--allow\",\n        \"changes\""));
	/* resumed: no conversation put in front, but what it may do now */
	stdin_text = logged(fixture, "stdin");
	g_assert_null(strstr(stdin_text, "conversation so far"));
	g_assert_nonnull(strstr(stdin_text, "(libreticker: In this session you may also make changes"));
	g_clear_pointer(&answer, ticker_chat_message_unref);
	g_clear_pointer(&stdin_text, g_free);

	/* another provider and back: the agent session is gone, the conversation
	 * goes in front instead */
	g_free(changed->provider);
	changed->provider = g_strdup("codex-cli");
	g_assert_true(ticker_chat_store_update_session(fixture->chat, changed, &error));
	g_free(changed->provider);
	changed->provider = g_strdup("claude-code");
	g_assert_true(ticker_chat_store_update_session(fixture->chat, changed, &error));
	answer = send(fixture, session->id, "third", NULL, NULL, &error);
	g_assert_no_error(error);
	g_assert_false(ran_with(fixture, "--resume", NULL));
	stdin_text = logged(fixture, "stdin");
	g_assert_nonnull(strstr(stdin_text, "conversation so far"));
	g_assert_nonnull(strstr(stdin_text, "Person: first"));
	g_assert_nonnull(strstr(stdin_text, "You: KO yields"));
}

static void
test_turn_image(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(GPtrArray) images = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_chat_image_free);
	g_autoptr(TickerChatMessage) answer = NULL;
	g_autoptr(GPtrArray) messages = NULL;
	g_autofree gchar *stdin_text = NULL;
	g_autofree gchar *encoded = g_base64_encode(png_bytes, sizeof(png_bytes));

	(void)data;
	g_ptr_array_add(images, png());
	/* an image alone is something to send */
	answer = send(fixture, session->id, "", images, NULL, &error);
	g_assert_no_error(error);
	stdin_text = logged(fixture, "stdin");
	g_assert_nonnull(strstr(stdin_text, "image/png"));
	g_assert_nonnull(strstr(stdin_text, encoded));
	messages = messages_of(fixture, session->id);
	g_assert_cmpuint(((TickerChatMessage *)g_ptr_array_index(messages, 0))->attachments->len, ==, 1);
}

/* a turn that fails: the error returned, kept as an error message */
static void
assert_fails(
	Fixture     *fixture,
	gint64       session,
	GQuark       domain,
	gint         code,
	const gchar *says
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatMessage) answer = send(fixture, session, "hello", NULL, NULL, &error);
	g_autoptr(GPtrArray) messages = NULL;
	TickerChatMessage *last;

	g_assert_null(answer);
	g_assert_nonnull(error);
	if (domain != 0)
		g_assert_error(error, domain, code);
	if (says != NULL && strstr(error->message, says) == NULL)
		g_error("expected '%s' in '%s'", says, error->message);
	messages = messages_of(fixture, session);
	last = g_ptr_array_index(messages, messages->len - 1);
	g_assert_cmpint(last->role, ==, TICKER_CHAT_ROLE_ERROR);
	g_assert_null(ticker_chat_agent_get_turn(fixture->agent, session));
}

static void
test_failures(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autofree gchar *claude = fake_claude();
	g_autoptr(GError) error = NULL;

	(void)data;
	/* the agent is not installed */
	g_setenv("LIBRETICKER_CHAT_CLAUDE_CODE", "/nonexistent/claude", TRUE);
	assert_fails(fixture, session->id, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "Claude Code is not installed");
	g_setenv("LIBRETICKER_CHAT_CLAUDE_CODE", claude, TRUE);

	/* libreticker-mcp cannot be found */
	g_setenv("LIBRETICKER_MCP", "/nonexistent/libreticker-mcp", TRUE);
	assert_fails(fixture, session->id, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "libreticker-mcp was not found");
	g_unsetenv("LIBRETICKER_MCP");
	if (g_getenv("TICKER_MCP") != NULL)
		g_setenv("LIBRETICKER_MCP", g_getenv("TICKER_MCP"), TRUE);

	/* the agent fails, says nothing sensible, or nothing at all */
	g_setenv("FAKE_CLAUDE_MODE", "fail", TRUE);
	assert_fails(fixture, session->id, 0, 0, NULL);
	g_setenv("FAKE_CLAUDE_MODE", "garbage", TRUE);
	{
		g_autoptr(TickerChatMessage) answer = send(fixture, session->id, "hello", NULL, NULL, &error);

		/* ai-glib may read nonsense as no answer or as an error: never a crash, always kept */
		g_assert_true(answer != NULL || error != NULL);
		g_clear_error(&error);
	}
	g_setenv("FAKE_CLAUDE_MODE", "empty", TRUE);
	{
		g_autoptr(TickerChatMessage) answer = send(fixture, session->id, "hello", NULL, NULL, &error);

		g_assert_true(answer != NULL || error != NULL);
		if (answer != NULL)
			g_assert_cmpstr(answer->text, ==, "(no answer)");
		g_clear_error(&error);
	}
	g_unsetenv("FAKE_CLAUDE_MODE");

	/* an effort the agent does not take, a provider that does not exist */
	{
		g_autoptr(TickerChatSession) odd = ticker_chat_store_get_session(fixture->chat, session->id, &error);

		g_free(odd->effort);
		odd->effort = g_strdup("ludicrous");
		g_assert_true(ticker_chat_store_update_session(fixture->chat, odd, &error));
		assert_fails(fixture, session->id, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "does not take the effort");
		g_clear_pointer(&odd->effort, g_free);
		g_free(odd->provider);
		odd->provider = g_strdup("nope");
		g_assert_true(ticker_chat_store_update_session(fixture->chat, odd, &error));
		assert_fails(fixture, session->id, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no chat provider 'nope'");
	}

	/* nothing to send; a session that does not exist */
	{
		g_autoptr(TickerChatMessage) none = send(fixture, session->id, "   ", NULL, NULL, &error);

		g_assert_null(none);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_clear_error(&error);
	}
	{
		g_autoptr(TickerChatMessage) none = send(fixture, 999, "hello", NULL, NULL, &error);

		g_assert_null(none);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	}
}

/* runs the main loop until fake-claude has started (it logged its argv) */
static void
wait_until_started(
	Fixture *fixture
){
	g_autofree gchar *argv = g_build_filename(fixture->log, "argv", NULL);
	gint64 deadline = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;

	g_unlink(argv);
	while (!g_file_test(argv, G_FILE_TEST_EXISTS) && g_get_monotonic_time() < deadline)
		g_main_context_iteration(NULL, FALSE), g_usleep(10000);
	g_assert_true(g_file_test(argv, G_FILE_TEST_EXISTS));
}

static void
test_cancel(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(GPtrArray) messages = NULL;
	TickerTestWait wait;
	TickerTestWait second;
	TickerChatMessage *answer;

	(void)data;
	g_setenv("FAKE_CLAUDE_MODE", "hang", TRUE);
	ticker_test_wait_init(&wait);
	ticker_chat_agent_send_async(fixture->agent, session->id, "take your time", NULL, NULL, ticker_test_wait_callback,
		&wait);
	g_assert_nonnull(ticker_chat_agent_get_turn(fixture->agent, session->id));
	g_assert_true(ticker_chat_turn_is_running(ticker_chat_agent_get_turn(fixture->agent, session->id)));

	/* a second turn at once is refused */
	ticker_test_wait_init(&second);
	ticker_chat_agent_send_async(fixture->agent, session->id, "and another", NULL, NULL, ticker_test_wait_callback,
		&second);
	g_assert_null(ticker_chat_agent_send_finish(fixture->agent, ticker_test_wait_run(&second), &error));
	ticker_test_wait_clear(&second);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);

	/* stopped: the process killed, "Stopped." kept */
	wait_until_started(fixture);
	g_assert_true(ticker_chat_agent_cancel(fixture->agent, session->id));
	answer = ticker_chat_agent_send_finish(fixture->agent, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_null(answer);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error(&error);
	messages = messages_of(fixture, session->id);
	g_assert_cmpstr(((TickerChatMessage *)g_ptr_array_index(messages, messages->len - 1))->text, ==, "Stopped.");
	g_assert_false(ticker_chat_agent_cancel(fixture->agent, session->id));

	/* timed out */
	ticker_chat_agent_set_timeout(fixture->agent, 1);
	g_assert_cmpuint(ticker_chat_agent_get_timeout(fixture->agent), ==, 1);
	assert_fails(fixture, session->id, 0, 0, NULL);
}

static void
test_delete_while_running(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(TickerCommandResult) result = NULL;
	g_auto(GStrv) words = NULL;
	TickerCommandLine parse = { NULL, NULL, NULL };
	TickerTestWait wait;
	g_autofree gchar *line = g_strdup_printf("chat delete %" G_GINT64_FORMAT, session->id);

	(void)data;
	g_setenv("FAKE_CLAUDE_MODE", "hang", TRUE);
	ticker_test_wait_init(&wait);
	ticker_chat_agent_send_async(fixture->agent, session->id, "slow", NULL, NULL, ticker_test_wait_callback, &wait);
	wait_until_started(fixture);

	/* deleting it stops the turn; the turn then has nowhere to keep its end */
	words = ticker_command_line_split(line, NULL);
	g_assert_true(ticker_command_line_parse(ticker_context_get_commands(fixture->context),
		(const gchar * const *)words, "test", &parse, &error));
	ticker_command_request_set_confirmed(parse.request, TRUE);
	result = ticker_context_invoke_sync(fixture->context, parse.request, NULL, &error);
	ticker_command_line_clear(&parse);
	g_assert_no_error(error);
	g_assert_null(ticker_chat_agent_send_finish(fixture->agent, ticker_test_wait_run(&wait), &error));
	ticker_test_wait_clear(&wait);
	g_assert_nonnull(error);
	g_clear_error(&error);
	g_assert_null(ticker_chat_store_get_session(fixture->chat, session->id, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

/* closing libreticker mid-turn: the agent killed, the session told, once */
static void
test_stop_all(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerChatSession) session = new_session(fixture, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(GPtrArray) messages = NULL;
	TickerTestWait wait;

	(void)data;
	g_setenv("FAKE_CLAUDE_MODE", "hang", TRUE);
	ticker_test_wait_init(&wait);
	ticker_chat_agent_send_async(fixture->agent, session->id, "slow", NULL, NULL, ticker_test_wait_callback, &wait);
	wait_until_started(fixture);
	ticker_chat_agent_stop_all(fixture->agent);
	g_assert_null(ticker_chat_agent_get_turn(fixture->agent, session->id));
	g_assert_null(ticker_chat_agent_send_finish(fixture->agent, ticker_test_wait_run(&wait), &error));
	ticker_test_wait_clear(&wait);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	messages = messages_of(fixture, session->id);
	/* the question and one note: the turn's own end added nothing */
	g_assert_cmpuint(messages->len, ==, 2);
	g_assert_nonnull(strstr(((TickerChatMessage *)g_ptr_array_index(messages, 1))->text, "libreticker was closed"));
	/* nothing running: nothing to do */
	ticker_chat_agent_stop_all(fixture->agent);
}

/* ===========================================================================
 * The commands
 * ========================================================================= */

static TickerCommandResult *
run_line(
	Fixture      *fixture,
	const gchar  *line,
	gboolean      confirmed,
	GError      **error
){
	g_auto(GStrv) words = ticker_command_line_split(line, NULL);
	TickerCommandLine parse = { NULL, NULL, NULL };
	TickerCommandResult *result;

	g_assert_nonnull(words);
	if (!ticker_command_line_parse(ticker_context_get_commands(fixture->context), (const gchar * const *)words,
			"test", &parse, error))
		return NULL;
	ticker_command_request_set_confirmed(parse.request, confirmed);
	result = ticker_context_invoke_sync(fixture->context, parse.request, NULL, error);
	ticker_command_line_clear(&parse);
	return result;
}

static LqlValue *
field(
	TickerCommandResult *result,
	const gchar         *name
){
	return lql_record_get(ticker_command_result_get_record(result), name);
}

static void
test_commands(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autofree gchar *image = g_build_filename(fixture->dir, "chart.png", NULL);
	g_autofree gchar *send_line = NULL;
	LqlTable *table;

	(void)data;
	/* providers and models */
	result = run_line(fixture, "chat providers", FALSE, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 7);
	g_assert_true(lql_value_get_boolean(lql_record_get(lql_table_get_row(table, 0), "installed")));
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "chat models claude-code", FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(ticker_command_result_get_table(result), 0),
		"model")), ==, "sonnet");
	g_clear_pointer(&result, ticker_command_result_unref);

	/* new: the configured defaults (Claude Code, read-only); refused settings */
	result = run_line(fixture, "chat new --title Ideas", FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpint(lql_value_get_int(field(result, "session")), ==, 1);
	g_assert_cmpstr(lql_value_get_string(field(result, "provider")), ==, "claude-code");
	g_assert_cmpstr(lql_value_get_string(field(result, "permission")), ==, "read");
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "chat new --provider nope", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_nonnull(strstr(error->message, "claude-code, codex-cli"));
	g_clear_error(&error);
	g_assert_null(run_line(fixture, "chat new --provider cursor --effort high", FALSE, &error));
	g_assert_nonnull(strstr(error->message, "it takes none"));
	g_clear_error(&error);
	g_assert_null(run_line(fixture, "chat new --permission root", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* send, with an image */
	g_assert_true(g_file_set_contents(image, (const gchar *)png_bytes, sizeof(png_bytes), NULL));
	send_line = g_strdup_printf("chat send 1 \"What is on this chart?\" --image %s --effort high", image);
	result = run_line(fixture, send_line, FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "answer")), ==, "KO yields **2.9%**.");
	g_assert_cmpstr(lql_value_get_string(field(result, "tools")), ==, "dividends_summary");
	g_assert_cmpfloat(lql_value_get_double(field(result, "cost")), ==, 0.0123);
	g_assert_true(ran_with(fixture, "--effort", "high"));
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "chat send 1 hi --image /nonexistent.png", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_IO);
	g_clear_error(&error);

	/* show, sessions */
	result = run_line(fixture, "chat show 1", FALSE, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_assert_nonnull(strstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "images")), ".png"));
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "chat sessions", FALSE, &error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 1);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "effort")), ==, "high");
	g_assert_false(lql_value_get_boolean(lql_record_get(lql_table_get_row(table, 0), "running")));
	g_clear_pointer(&result, ticker_command_result_unref);

	/* set and rename; a provider change resets model and effort */
	result = run_line(fixture, "chat set 1 --permission changes --model opus", FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "permission")), ==, "changes");
	g_assert_cmpstr(lql_value_get_string(field(result, "model")), ==, "opus");
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "chat set 1 --provider codex-cli", FALSE, &error);
	g_assert_no_error(error);
	g_assert_true(lql_value_is_null(field(result, "model")));
	g_assert_true(lql_value_is_null(field(result, "effort")));
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(fixture, "chat rename 1 \"Dividend <ideas>\"", FALSE, &error);
	g_assert_cmpstr(lql_value_get_string(field(result, "title")), ==, "Dividend <ideas>");
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "chat set 1 --effort max", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* cancel with nothing running; delete asks first */
	g_assert_null(run_line(fixture, "chat cancel 1", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(run_line(fixture, "chat delete 1", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIRMATION_REQUIRED);
	g_clear_error(&error);
	result = run_line(fixture, "chat delete 1", TRUE, &error);
	g_assert_no_error(error);
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "chat show 1", FALSE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

/* the chat section of config.yaml */
static void
test_config(
	void
){
	g_autofree gchar *dir = g_dir_make_tmp("ticker-chat-config-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename(dir, "config.yaml", NULL);
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerConfig) defaults = ticker_config_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *shown = NULL;

	g_assert_cmpstr(ticker_config_get_chat_default(defaults, "provider"), ==, "claude-code");
	g_assert_cmpstr(ticker_config_get_chat_default(defaults, "permission"), ==, "read");
	g_assert_null(ticker_config_get_chat_default(defaults, "model"));
	g_assert_null(ticker_config_get_chat_default(defaults, "nope"));
	g_assert_true(g_file_set_contents(path, "chat:\n  provider: codex-cli\n  model: gpt-6-sol\n  effort: high\n"
		"  permission: changes\n", -1, NULL));
	config = ticker_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_config_get_chat_default(config, "provider"), ==, "codex-cli");
	g_assert_cmpstr(ticker_config_get_chat_default(config, "effort"), ==, "high");
	shown = ticker_config_to_yaml(config);
	g_assert_nonnull(strstr(shown, "chat:\n  provider: \"codex-cli\"\n  model: \"gpt-6-sol\"\n  effort: \"high\"\n"
		"  permission: changes\n"));
	g_clear_object(&config);
	g_assert_true(g_file_set_contents(path, "chat:\n  permission: root\n", -1, NULL));
	g_assert_null(ticker_config_load(path, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	g_clear_error(&error);
	g_assert_true(g_file_set_contents(path, "chat:\n  modle: x\n", -1, NULL));
	g_assert_null(ticker_config_load(path, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	g_unlink(path);
	g_rmdir(dir);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	/* the MCP server from the build */
	if (g_getenv("TICKER_MCP") != NULL)
		g_setenv("LIBRETICKER_MCP", g_getenv("TICKER_MCP"), TRUE);

#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/chat/sessions", test_sessions);
	ADD("/chat/images", test_images);
	g_test_add_func("/chat/markdown", test_markdown);
	ADD("/chat/providers", test_providers);
	ADD("/chat/turn", test_turn);
	ADD("/chat/resume", test_resume);
	ADD("/chat/turn-image", test_turn_image);
	ADD("/chat/failures", test_failures);
	ADD("/chat/cancel", test_cancel);
	ADD("/chat/delete-while-running", test_delete_while_running);
	ADD("/chat/stop-all", test_stop_all);
	ADD("/chat/commands", test_commands);
	g_test_add_func("/chat/config", test_config);
#undef ADD
	return g_test_run();
}
