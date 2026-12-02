/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-theme-private.h - loading the theme catalogue. Not installed.
 */

#ifndef TICKER_THEME_PRIVATE_H
#define TICKER_THEME_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

GPtrArray *
ticker_themes_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

G_END_DECLS

#endif /* TICKER_THEME_PRIVATE_H */
