/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-client-image.h - a result's chart, or a dashboard, as an image:
 * the CLI's `--format svg|png` and the TUI's `:export`.
 */

#ifndef TICKER_CLIENT_IMAGE_H
#define TICKER_CLIENT_IMAGE_H

#include <ticker.h>

G_BEGIN_DECLS

#define TICKER_CLIENT_IMAGE_MIN_SIDE       (100)
#define TICKER_CLIENT_IMAGE_MAX_SIDE       (8000)
#define TICKER_CLIENT_IMAGE_DEFAULT_WIDTH  (960)
#define TICKER_CLIENT_IMAGE_DEFAULT_HEIGHT (540)

/**
 * TickerClientImageFormat:
 * @TICKER_CLIENT_IMAGE_SVG: an SVG document (text)
 * @TICKER_CLIENT_IMAGE_PNG: a PNG image (binary)
 *
 * The image formats `--format` takes besides the text ones.
 */
typedef enum
{
	TICKER_CLIENT_IMAGE_SVG = 0,
	TICKER_CLIENT_IMAGE_PNG
} TickerClientImageFormat;

gboolean
ticker_client_image_format_from_string(
	const gchar          *text,
	TickerClientImageFormat *format
);

gboolean
ticker_client_image_available(
	GError **error
);

gboolean
ticker_client_image_format_from_path(
	const gchar             *path,
	TickerClientImageFormat *format
);

gboolean
ticker_client_image_parse_size(
	const gchar  *text,
	guint        *width,
	guint        *height,
	GError      **error
);

GBytes *
ticker_client_image_render(
	TickerCommandResult   *result,
	TickerClientImageFormat   format,
	guint                  width,
	guint                  height,
	TickerTheme           *theme,
	GError               **error
);

G_END_DECLS

#endif /* TICKER_CLIENT_IMAGE_H */
