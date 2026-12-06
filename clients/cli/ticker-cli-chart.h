/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-cli-chart.h - `--format svg|png`: a result's chart as an image.
 */

#ifndef TICKER_CLI_CHART_H
#define TICKER_CLI_CHART_H

#include <ticker.h>

G_BEGIN_DECLS

#define TICKER_CLI_CHART_MIN_SIDE       (100)
#define TICKER_CLI_CHART_MAX_SIDE       (8000)
#define TICKER_CLI_CHART_DEFAULT_WIDTH  (960)
#define TICKER_CLI_CHART_DEFAULT_HEIGHT (540)

/**
 * TickerCliChartFormat:
 * @TICKER_CLI_CHART_SVG: an SVG document (text)
 * @TICKER_CLI_CHART_PNG: a PNG image (binary)
 *
 * The image formats `--format` takes besides the text ones.
 */
typedef enum
{
	TICKER_CLI_CHART_SVG = 0,
	TICKER_CLI_CHART_PNG
} TickerCliChartFormat;

gboolean
ticker_cli_chart_format_from_string(
	const gchar          *text,
	TickerCliChartFormat *format
);

gboolean
ticker_cli_chart_parse_size(
	const gchar  *text,
	guint        *width,
	guint        *height,
	GError      **error
);

GBytes *
ticker_cli_chart_render(
	TickerCommandResult   *result,
	TickerCliChartFormat   format,
	guint                  width,
	guint                  height,
	TickerTheme           *theme,
	GError               **error
);

G_END_DECLS

#endif /* TICKER_CLI_CHART_H */
