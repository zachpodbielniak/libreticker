/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-markdown.h - an agent's markdown, made fit to show: Pango markup
 * for the GTK client, plain text for the terminal.
 */

#ifndef TICKER_MARKDOWN_H
#define TICKER_MARKDOWN_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

gchar *
ticker_markdown_to_pango(
	const gchar *markdown
);

gchar *
ticker_markdown_to_text(
	const gchar *markdown
);

G_END_DECLS

#endif /* TICKER_MARKDOWN_H */
