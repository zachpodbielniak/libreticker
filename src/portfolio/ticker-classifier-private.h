/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-classifier-private.h - loading the classifiers: the built-in
 * ones and the tag lists of the "tags" catalogue. Not installed.
 */

#ifndef TICKER_CLASSIFIER_PRIVATE_H
#define TICKER_CLASSIFIER_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

/* the dividend and profile classifiers, then every tag list (built-in,
 * then $XDG_CONFIG_HOME/libreticker/tags/ or @user_dir); a broken list is
 * described in @problems */
GPtrArray *
ticker_classifiers_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

/* the screens of the "screens" catalogue: built-in (data/screens), then
 * the user's YAML ones */
GPtrArray *
ticker_screens_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

/* the strategies catalogue (data/strategies, the user's YAML) as target
 * presets: portfolios holding only targets, named by the strategy */
GPtrArray *
ticker_presets_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

G_END_DECLS

#endif /* TICKER_CLASSIFIER_PRIVATE_H */
