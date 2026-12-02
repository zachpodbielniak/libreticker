/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-plugin.h - provider plugins: shared objects loaded with GModule
 * that add data providers to every libreticker client.
 *
 * A plugin is one .so exporting a TickerPluginInfo named ticker_plugin_info
 * (TICKER_PLUGIN_DEFINE() writes it). Its register function receives a
 * TickerPlugin and adds providers to it -- usually subclasses of
 * TickerLocalProvider or TickerHttpProvider. A plugin links against nothing
 * of libreticker's: the host program exports the library's symbols, so the
 * plugin's types derive from the very same GTypes. A plugin built against
 * another TICKER_PLUGIN_API_VERSION is refused, not loaded.
 *
 * Plugins are looked for, in order, in $LIBRETICKER_PLUGIN_PATH (':'
 * separated), plugins.directories in the configuration,
 * $XDG_DATA_HOME/libreticker/plugins and the system directory
 * (LIBDIR/libreticker/plugins, or $LIBRETICKER_PLUGIN_SYSTEM_DIR). The
 * first plugin of a name wins.
 */

#ifndef TICKER_PLUGIN_H
#define TICKER_PLUGIN_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gmodule.h>

#include "../config/ticker-config.h"
#include "../provider/ticker-provider.h"

G_BEGIN_DECLS

/**
 * TICKER_PLUGIN_API_VERSION:
 *
 * The plugin interface's version; a plugin must have been built with the
 * same one. Raised (with the minor version) whenever the interface or a
 * type plugins derive from changes incompatibly.
 */
#define TICKER_PLUGIN_API_VERSION (1)

/**
 * TickerPluginState:
 * @TICKER_PLUGIN_LOADED: registered; its providers are in use
 * @TICKER_PLUGIN_DISABLED: found, but plugins.disabled names it
 * @TICKER_PLUGIN_FAILED: could not be loaded or registered (see its error)
 * @TICKER_PLUGIN_SHADOWED: another plugin of the same name came first
 *
 * What became of a plugin found.
 */
typedef enum
{
	TICKER_PLUGIN_LOADED = 0,
	TICKER_PLUGIN_DISABLED,
	TICKER_PLUGIN_FAILED,
	TICKER_PLUGIN_SHADOWED
} TickerPluginState;

GType
ticker_plugin_state_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PLUGIN_STATE (ticker_plugin_state_get_type())

#define TICKER_TYPE_PLUGIN (ticker_plugin_get_type())

G_DECLARE_FINAL_TYPE(TickerPlugin, ticker_plugin, TICKER, PLUGIN, GObject)

/**
 * TickerPluginRegisterFunc:
 * @plugin: the plugin being loaded
 * @error: return location for an error
 *
 * A plugin's entry point: adds its providers with
 * ticker_plugin_add_provider(), reading its settings if it has any.
 *
 * Returns: whether it registered
 */
typedef gboolean (*TickerPluginRegisterFunc)(TickerPlugin *plugin, GError **error);

/**
 * TickerPluginInfo: (skip)
 * @api_version: %TICKER_PLUGIN_API_VERSION, as built
 * @name: a unique name: lower case, digits and '-'
 * @description: what it provides, in a sentence
 * @version: its own version
 * @register_plugin: its entry point
 *
 * What a plugin exports as ticker_plugin_info.
 */
typedef struct
{
	guint                     api_version;
	const gchar              *name;
	const gchar              *description;
	const gchar              *version;
	TickerPluginRegisterFunc  register_plugin;
} TickerPluginInfo;

/**
 * TICKER_PLUGIN_DEFINE:
 * @name: the plugin's name
 * @description: what it provides
 * @version: its version
 * @register_func: its #TickerPluginRegisterFunc
 *
 * Exports the plugin's #TickerPluginInfo; write it once, at file scope.
 */
#define TICKER_PLUGIN_DEFINE(name, description, version, register_func) \
	G_MODULE_EXPORT const TickerPluginInfo ticker_plugin_info = { \
		TICKER_PLUGIN_API_VERSION, name, description, version, register_func \
	};

TickerPlugin *
ticker_plugin_load(
	const gchar  *path,
	TickerConfig *config
);

GPtrArray *
ticker_plugin_discover(
	TickerConfig *config
);

GStrv
ticker_plugin_dup_search_path(
	TickerConfig *config
);

const gchar *
ticker_plugin_get_name(
	TickerPlugin *self
);

const gchar *
ticker_plugin_get_description(
	TickerPlugin *self
);

const gchar *
ticker_plugin_get_version(
	TickerPlugin *self
);

const gchar *
ticker_plugin_get_path(
	TickerPlugin *self
);

TickerPluginState
ticker_plugin_get_state(
	TickerPlugin *self
);

const gchar *
ticker_plugin_get_message(
	TickerPlugin *self
);

TickerConfig *
ticker_plugin_get_config(
	TickerPlugin *self
);

void
ticker_plugin_add_provider(
	TickerPlugin   *self,
	TickerProvider *provider
);

GPtrArray *
ticker_plugin_get_providers(
	TickerPlugin *self
);

gchar *
ticker_plugin_dup_setting(
	TickerPlugin *self,
	const gchar  *key
);

GStrv
ticker_plugin_dup_setting_strv(
	TickerPlugin *self,
	const gchar  *key
);

G_END_DECLS

#endif /* TICKER_PLUGIN_H */
