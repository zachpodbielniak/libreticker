/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-catalog.c - loading YAML-defined items from resources and the
 * person's configuration directory.
 */

#include <stdlib.h>
#include <string.h>

#include "ticker-catalog-private.h"

/* the built-in resource bundle, generated from data/ (ticker-resources.c) */
GResource *ticker_data_get_resource(void);

/* loads one document into @items, or notes why it could not */
static void
load_one(
	YamlNode            *root_node,
	const gchar         *origin,
	gboolean             builtin,
	TickerCatalogLoader  loader,
	TickerCatalogName    name_of,
	GDestroyNotify       free_item,
	GPtrArray           *items,
	GPtrArray           *problems
){
	GError *error;
	YamlMapping *root;
	gpointer item;
	guint i;

	error = NULL;
	root = ticker_yaml_as_mapping(root_node, origin, "the document", &error);
	item = root != NULL ? loader(root, origin, builtin, &error) : NULL;
	if (item == NULL) {
		if (problems != NULL)
			g_ptr_array_add(problems, g_strdup(error != NULL ? error->message : origin));
		g_clear_error(&error);
		return;
	}
	/* a later item with the same name (a user file) replaces an earlier one */
	for (i = 0; i < items->len; i++) {
		if (g_strcmp0(name_of(g_ptr_array_index(items, i)), name_of(item)) == 0) {
			free_item(g_ptr_array_index(items, i));
			g_ptr_array_index(items, i) = item;
			return;
		}
	}
	g_ptr_array_add(items, item);
}

/* sorts names so the order is the same on every machine */
static gint
compare_names(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/**
 * ticker_catalog_load: (skip)
 * @kind: the catalogue: "themes", "widgets", "dashboards"
 * @user_dir: (nullable): the person's directory of such files, or %NULL
 * @loader: builds an item from a document
 * @name_of: an item's unique name
 * @free_item: frees an item
 * @problems: (nullable) (element-type utf8): receives a message per file
 *   that could not be loaded
 *
 * Loads the YAML files under /org/libreticker/<kind>/ in the resources,
 * then those in @user_dir (.yaml and .yml), each set in file-name order. A user item
 * with a built-in's name replaces it.
 *
 * Returns: (transfer full): the items, element-free function @free_item
 */
GPtrArray *
ticker_catalog_load(
	const gchar         *kind,
	const gchar         *user_dir,
	TickerCatalogLoader  loader,
	TickerCatalogName    name_of,
	GDestroyNotify       free_item,
	GPtrArray           *problems
){
	g_autofree gchar *prefix = NULL;
	g_auto(GStrv) children = NULL;
	GPtrArray *items;
	guint i;

	items = g_ptr_array_new_with_free_func(free_item);

	/* built-ins; referencing the bundle keeps it linked from the archive */
	(void)ticker_data_get_resource();
	prefix = g_strdup_printf("/org/libreticker/%s/", kind);
	children = g_resources_enumerate_children(prefix, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
	if (children != NULL) {
		qsort(children, g_strv_length(children), sizeof(gchar *), compare_names);
		for (i = 0; children[i] != NULL; i++) {
			g_autofree gchar *path = g_strconcat(prefix, children[i], NULL);
			g_autoptr(YamlNode) root = NULL;
			GError *error = NULL;

			root = ticker_yaml_load_resource(path, &error);
			if (root == NULL) {
				if (problems != NULL)
					g_ptr_array_add(problems, g_strdup(error->message));
				g_error_free(error);
				continue;
			}
			load_one(root, path, TRUE, loader, name_of, free_item, items, problems);
		}
	}

	/* the person's own */
	if (user_dir != NULL) {
		g_autoptr(GDir) dir = g_dir_open(user_dir, 0, NULL);
		g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
		const gchar *name;

		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
			if (g_str_has_suffix(name, ".yaml") || g_str_has_suffix(name, ".yml"))
				g_ptr_array_add(names, g_strdup(name));
		g_ptr_array_sort(names, compare_names);
		for (i = 0; i < names->len; i++) {
			g_autofree gchar *path = g_build_filename(user_dir, g_ptr_array_index(names, i), NULL);
			g_autoptr(YamlNode) root = NULL;
			GError *error = NULL;

			root = ticker_yaml_load_file(path, &error);
			if (root == NULL) {
				if (problems != NULL)
					g_ptr_array_add(problems, g_strdup(error->message));
				g_error_free(error);
				continue;
			}
			load_one(root, path, FALSE, loader, name_of, free_item, items, problems);
		}
	}
	return items;
}
