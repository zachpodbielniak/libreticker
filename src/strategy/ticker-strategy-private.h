/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-strategy-private.h - loading the strategies catalogue. Not
 * installed.
 */

#ifndef TICKER_STRATEGY_PRIVATE_H
#define TICKER_STRATEGY_PRIVATE_H

#include "ticker.h"
#include "../config/ticker-yaml-private.h"

G_BEGIN_DECLS

/* data/strategies, then $XDG_CONFIG_HOME/libreticker/strategies (or
 * @user_dir); a broken file is described in @problems */
GPtrArray *
ticker_strategies_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

G_END_DECLS

#endif /* TICKER_STRATEGY_PRIVATE_H */
