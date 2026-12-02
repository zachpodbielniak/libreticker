/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-catalog-private.h - loading YAML-defined items: built-in ones
 * from the library's resources, then the person's own from
 * $XDG_CONFIG_HOME/libreticker/<kind>/.
 *
 * Themes, widgets and dashboards are catalogues of this kind. A broken
 * file never hides the others: it is skipped and described in the
 * problems list, which commands report as warnings. Not installed.
 */

#ifndef TICKER_CATALOG_PRIVATE_H
#define TICKER_CATALOG_PRIVATE_H

#include "ticker-yaml-private.h"

G_BEGIN_DECLS

/*
 * TickerCatalogLoader:
 * Builds one item from a parsed document; NULL with an error when the
 * document is not a valid item.
 */
typedef gpointer (*TickerCatalogLoader)(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
);

/*
 * TickerCatalogName:
 * The unique name of an item, by which a user file replaces a built-in.
 */
typedef const gchar *(*TickerCatalogName)(
	gpointer item
);

GPtrArray *
ticker_catalog_load(
	const gchar         *kind,
	const gchar         *user_dir,
	TickerCatalogLoader  loader,
	TickerCatalogName    name_of,
	GDestroyNotify       free_item,
	GPtrArray           *problems
);

G_END_DECLS

#endif /* TICKER_CATALOG_PRIVATE_H */
