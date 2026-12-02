/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-widget-private.h - loading the widget and dashboard catalogues.
 * Not installed.
 */

#ifndef TICKER_WIDGET_PRIVATE_H
#define TICKER_WIDGET_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

GPtrArray *
ticker_widgets_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

GPtrArray *
ticker_dashboards_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

G_END_DECLS

#endif /* TICKER_WIDGET_PRIVATE_H */
