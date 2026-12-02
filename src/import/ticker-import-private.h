/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-import-private.h - loading the importers described in YAML (built
 * in under data/importers/, the user's in ~/.config/libreticker/importers/).
 * Not installed.
 */

#ifndef TICKER_IMPORT_PRIVATE_H
#define TICKER_IMPORT_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

/* the mapped importers (TickerMappedImporter): built in, then the user's;
 * a user file replaces a built-in one of the same name; a broken file
 * goes into @problems */
GPtrArray *
ticker_mapped_importers_load(
	const gchar *user_dir,
	GPtrArray   *problems
);

G_END_DECLS

#endif /* TICKER_IMPORT_PRIVATE_H */
