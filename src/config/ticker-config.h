/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-config.h - libreticker's configuration.
 *
 * Read from $XDG_CONFIG_HOME/libreticker/config.yaml; every key is
 * optional and a missing file means all defaults. API keys never live in
 * the configuration: they come from secrets.yaml beside it (which must not
 * be readable by group or others) or from LIBRETICKER_<PROVIDER>_KEY
 * environment variables. See docs/user/configuration.org.
 */

#ifndef TICKER_CONFIG_H
#define TICKER_CONFIG_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../provider/ticker-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_CONFIG (ticker_config_get_type())

G_DECLARE_FINAL_TYPE(TickerConfig, ticker_config, TICKER, CONFIG, GObject)

TickerConfig *
ticker_config_new(
	void
);

TickerConfig *
ticker_config_load(
	const gchar  *path,
	GError      **error
);

TickerConfig *
ticker_config_load_default(
	GError **error
);

gchar *
ticker_config_default_dir(
	void
);

const gchar *
ticker_config_get_path(
	TickerConfig *self
);

const gchar *
ticker_config_get_database(
	TickerConfig *self
);

void
ticker_config_set_database(
	TickerConfig *self,
	const gchar  *path
);

const gchar *
ticker_config_get_base_currency(
	TickerConfig *self
);

const gchar *
ticker_config_get_theme(
	TickerConfig *self
);

void
ticker_config_set_theme(
	TickerConfig *self,
	const gchar  *theme
);

gboolean
ticker_config_get_demo(
	TickerConfig *self
);

void
ticker_config_set_demo(
	TickerConfig *self,
	gboolean      demo
);

const gchar *
ticker_config_get_fixture_directory(
	TickerConfig *self
);

const gchar *
ticker_config_get_user_agent(
	TickerConfig *self
);

GStrv
ticker_config_get_provider_order(
	TickerConfig             *self,
	TickerProviderCapability  capability
);

void
ticker_config_set_provider_order(
	TickerConfig             *self,
	TickerProviderCapability  capability,
	const gchar * const      *providers
);

gint64
ticker_config_get_cache_ttl(
	TickerConfig             *self,
	TickerProviderCapability  capability
);

gchar *
ticker_config_dup_secret(
	TickerConfig *self,
	const gchar  *provider
);

gchar *
ticker_config_to_yaml(
	TickerConfig *self
);

gboolean
ticker_config_get_plugins_enabled(
	TickerConfig *self
);

void
ticker_config_set_plugins_enabled(
	TickerConfig *self,
	gboolean      enabled
);

const gchar * const *
ticker_config_get_plugin_directories(
	TickerConfig *self
);

void
ticker_config_set_plugin_directories(
	TickerConfig        *self,
	const gchar * const *directories
);

gboolean
ticker_config_plugin_is_disabled(
	TickerConfig *self,
	const gchar  *name
);

gchar *
ticker_config_dup_plugin_setting(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key
);

GStrv
ticker_config_dup_plugin_setting_strv(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key
);

void
ticker_config_set_plugin_setting(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key,
	const gchar  *value
);

void
ticker_config_add_plugin_provider(
	TickerConfig *self,
	const gchar  *name
);

const gchar *
ticker_config_get_chat_default(
	TickerConfig *self,
	const gchar  *key
);

G_END_DECLS

#endif /* TICKER_CONFIG_H */
