/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-markdown.c - CommonMark (cmark) to Pango markup and to plain text.
 *
 * Both renderers walk cmark's tree. Everything that came from the agent is
 * escaped before it reaches Pango, so its text can never become markup;
 * raw HTML is shown as text. A paragraph whose every line starts with '|'
 * (a pipe table, which CommonMark does not parse) is kept as written, in a
 * monospace block, so its columns stay aligned.
 */

#include <string.h>

#include <cmark.h>

#include "ticker.h"

typedef enum
{
	FORMAT_PANGO = 0,
	FORMAT_TEXT
} Format;

typedef struct
{
	Format       format;
	GString     *out;
	const gchar *source;
	GPtrArray   *lines;       /* the source's lines, for tables kept as written */
	GArray      *lists;       /* per open list: the next number, 0 for bullets */
	guint        quote_depth;
} Render;

static void
append_escaped(
	Render      *r,
	const gchar *text
){
	g_autofree gchar *escaped = NULL;

	if (text == NULL)
		return;
	if (r->format == FORMAT_TEXT) {
		g_string_append(r->out, text);
		return;
	}
	escaped = g_markup_escape_text(text, -1);
	g_string_append(r->out, escaped);
}

/* what starts each line inside block quotes and list items */
static void
append_indent(
	Render *r
){
	guint i;

	for (i = 0; i < r->quote_depth; i++)
		g_string_append(r->out, r->format == FORMAT_PANGO ? "<span foreground=\"#888888\">│</span> " : "│ ");
	for (i = 1; i < r->lists->len; i++)
		g_string_append(r->out, "   ");
}

/* a blank line between blocks, not before the first */
static void
separate_block(
	Render *r
){
	if (r->out->len > 0 && !g_str_has_suffix(r->out->str, "\n\n")) {
		if (!g_str_has_suffix(r->out->str, "\n"))
			g_string_append_c(r->out, '\n');
		g_string_append_c(r->out, '\n');
	}
}

/* a paragraph that is a pipe table: every source line starts with '|' */
static gboolean
is_table(
	Render     *r,
	cmark_node *node
){
	gint first = cmark_node_get_start_line(node);
	gint last = cmark_node_get_end_line(node);
	gint line;

	if (first < 1 || last < first || (guint)last > r->lines->len || last == first)
		return FALSE;
	for (line = first; line <= last; line++) {
		const gchar *text = g_ptr_array_index(r->lines, line - 1);

		while (*text == ' ')
			text++;
		if (*text != '|')
			return FALSE;
	}
	return TRUE;
}

static void
append_table(
	Render     *r,
	cmark_node *node
){
	gint line;

	if (r->format == FORMAT_PANGO)
		g_string_append(r->out, "<tt>");
	for (line = cmark_node_get_start_line(node); line <= cmark_node_get_end_line(node); line++) {
		g_autofree gchar *text = g_strdup(g_ptr_array_index(r->lines, line - 1));

		if (line > cmark_node_get_start_line(node))
			g_string_append_c(r->out, '\n');
		append_indent(r);
		append_escaped(r, g_strstrip(text));
	}
	if (r->format == FORMAT_PANGO)
		g_string_append(r->out, "</tt>");
}

static gchar *
render(
	const gchar *markdown,
	Format       format
){
	g_auto(GStrv) split = NULL;
	cmark_node *document;
	cmark_iter *iter;
	cmark_event_type event;
	Render r;
	guint i;
	gboolean skip_children = FALSE;
	cmark_node *skipping = NULL;

	if (markdown == NULL || !g_utf8_validate(markdown, -1, NULL))
		return g_strdup("");

	r.format = format;
	r.out = g_string_new(NULL);
	r.source = markdown;
	r.lists = g_array_new(FALSE, TRUE, sizeof(gint));
	r.quote_depth = 0;
	r.lines = g_ptr_array_new();
	split = g_strsplit(markdown, "\n", -1);
	for (i = 0; split[i] != NULL; i++)
		g_ptr_array_add(r.lines, split[i]);

	document = cmark_parse_document(markdown, strlen(markdown), CMARK_OPT_DEFAULT);
	iter = cmark_iter_new(document);
	while ((event = cmark_iter_next(iter)) != CMARK_EVENT_DONE) {
		cmark_node *node = cmark_iter_get_node(iter);
		gboolean entering = event == CMARK_EVENT_ENTER;

		/* a table kept as written: its inline children are not walked */
		if (skip_children) {
			if (node == skipping && !entering)
				skip_children = FALSE;
			continue;
		}

		switch (cmark_node_get_type(node)) {
		case CMARK_NODE_PARAGRAPH:
			if (entering) {
				/* a list item's first paragraph follows its marker */
				if (cmark_node_get_type(cmark_node_parent(node)) != CMARK_NODE_ITEM ||
				    cmark_node_previous(node) != NULL) {
					separate_block(&r);
					append_indent(&r);
				}
				if (is_table(&r, node)) {
					append_table(&r, node);
					skip_children = TRUE;
					skipping = node;
				}
			}
			break;
		case CMARK_NODE_HEADING:
			if (entering) {
				separate_block(&r);
				append_indent(&r);
				if (format == FORMAT_PANGO)
					g_string_append_printf(r.out, "<span weight=\"bold\" size=\"%s\">",
						cmark_node_get_heading_level(node) <= 1 ? "x-large" :
						cmark_node_get_heading_level(node) == 2 ? "large" : "medium");
			} else if (format == FORMAT_PANGO) {
				g_string_append(r.out, "</span>");
			}
			break;
		case CMARK_NODE_BLOCK_QUOTE:
			if (entering)
				r.quote_depth++;
			else
				r.quote_depth--;
			break;
		case CMARK_NODE_LIST:
			if (entering) {
				gint next = cmark_node_get_list_type(node) == CMARK_ORDERED_LIST ?
					cmark_node_get_list_start(node) : 0;

				if (r.lists->len == 0)
					separate_block(&r);
				g_array_append_val(r.lists, next);
			} else {
				g_array_set_size(r.lists, r.lists->len - 1);
			}
			break;
		case CMARK_NODE_ITEM:
			if (entering) {
				gint *next = &g_array_index(r.lists, gint, r.lists->len - 1);

				if (r.out->len > 0 && !g_str_has_suffix(r.out->str, "\n"))
					g_string_append_c(r.out, '\n');
				append_indent(&r);
				if (*next > 0)
					g_string_append_printf(r.out, "%d. ", (*next)++);
				else
					g_string_append(r.out, "• ");
			}
			break;
		case CMARK_NODE_CODE_BLOCK:
			if (entering) {
				g_auto(GStrv) code = g_strsplit(cmark_node_get_literal(node) != NULL ?
					cmark_node_get_literal(node) : "", "\n", -1);
				guint n = g_strv_length(code);

				separate_block(&r);
				/* the literal ends with a newline: no empty last line */
				if (n > 0 && *code[n - 1] == '\0')
					n--;
				if (format == FORMAT_PANGO)
					g_string_append(r.out, "<tt>");
				for (i = 0; i < n; i++) {
					if (i > 0)
						g_string_append_c(r.out, '\n');
					append_indent(&r);
					if (format == FORMAT_TEXT)
						g_string_append(r.out, "    ");
					append_escaped(&r, code[i]);
				}
				if (format == FORMAT_PANGO)
					g_string_append(r.out, "</tt>");
			}
			break;
		case CMARK_NODE_HTML_BLOCK:
			if (entering) {
				g_autofree gchar *html = g_strdup(cmark_node_get_literal(node));

				separate_block(&r);
				append_indent(&r);
				append_escaped(&r, html != NULL ? g_strchomp(html) : "");
			}
			break;
		case CMARK_NODE_THEMATIC_BREAK:
			if (entering) {
				separate_block(&r);
				append_indent(&r);
				g_string_append(r.out, "────────");
			}
			break;
		case CMARK_NODE_TEXT:
		case CMARK_NODE_HTML_INLINE:
			append_escaped(&r, cmark_node_get_literal(node));
			break;
		case CMARK_NODE_CODE:
			if (format == FORMAT_PANGO)
				g_string_append(r.out, "<tt>");
			else
				g_string_append_c(r.out, '`');
			append_escaped(&r, cmark_node_get_literal(node));
			if (format == FORMAT_PANGO)
				g_string_append(r.out, "</tt>");
			else
				g_string_append_c(r.out, '`');
			break;
		case CMARK_NODE_SOFTBREAK:
			g_string_append_c(r.out, ' ');
			break;
		case CMARK_NODE_LINEBREAK:
			g_string_append_c(r.out, '\n');
			append_indent(&r);
			break;
		case CMARK_NODE_EMPH:
			if (format == FORMAT_PANGO)
				g_string_append(r.out, entering ? "<i>" : "</i>");
			break;
		case CMARK_NODE_STRONG:
			if (format == FORMAT_PANGO)
				g_string_append(r.out, entering ? "<b>" : "</b>");
			break;
		case CMARK_NODE_LINK:
		case CMARK_NODE_IMAGE:
			/* the text, then the address it names */
			if (entering) {
				if (format == FORMAT_PANGO && cmark_node_get_type(node) == CMARK_NODE_LINK) {
					g_autofree gchar *href = g_markup_escape_text(cmark_node_get_url(node) != NULL ?
						cmark_node_get_url(node) : "", -1);

					g_string_append_printf(r.out, "<a href=\"%s\">", href);
				}
			} else if (format == FORMAT_PANGO && cmark_node_get_type(node) == CMARK_NODE_LINK) {
				g_string_append(r.out, "</a>");
			} else if (cmark_node_get_url(node) != NULL && *cmark_node_get_url(node) != '\0') {
				g_string_append(r.out, " <");
				append_escaped(&r, cmark_node_get_url(node));
				g_string_append(r.out, ">");
			}
			break;
		default:
			break;
		}
	}
	cmark_iter_free(iter);
	cmark_node_free(document);
	g_array_unref(r.lists);
	g_ptr_array_unref(r.lines);

	/* no trailing blank lines */
	while (r.out->len > 0 && r.out->str[r.out->len - 1] == '\n')
		g_string_truncate(r.out, r.out->len - 1);
	return g_string_free(r.out, FALSE);
}

/**
 * ticker_markdown_to_pango:
 * @markdown: (nullable): CommonMark text
 *
 * Pango markup for a #GtkLabel: headings, emphasis, code, lists, quotes,
 * links and pipe tables (in monospace). Text is escaped; raw HTML shows as
 * text.
 *
 * Returns: (transfer full): the markup ("" for %NULL or invalid UTF-8)
 */
gchar *
ticker_markdown_to_pango(
	const gchar *markdown
){
	return render(markdown, FORMAT_PANGO);
}

/**
 * ticker_markdown_to_text:
 * @markdown: (nullable): CommonMark text
 *
 * Plain text for a terminal: bullets as "•", code blocks indented, links
 * followed by their address, pipe tables as written.
 *
 * Returns: (transfer full): the text ("" for %NULL or invalid UTF-8)
 */
gchar *
ticker_markdown_to_text(
	const gchar *markdown
){
	return render(markdown, FORMAT_TEXT);
}
