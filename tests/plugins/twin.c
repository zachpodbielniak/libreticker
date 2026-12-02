/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin: a second plugin named stable-nav */

#include <ticker.h>

#define TWIN_TYPE_PROVIDER (twin_provider_get_type())

G_DECLARE_FINAL_TYPE(TwinProvider, twin_provider, TWIN, PROVIDER, TickerLocalProvider)

struct _TwinProvider
{
	TickerLocalProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(TwinProvider, twin_provider, TICKER_TYPE_LOCAL_PROVIDER)

static TickerQuote *
twin_lookup_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	(void)provider;
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s: unknown", symbol);
	return NULL;
}

static void
twin_provider_class_init(
	TwinProviderClass *klass
){
	TICKER_LOCAL_PROVIDER_CLASS(klass)->lookup_quote = twin_lookup_quote;
}

static void
twin_provider_init(
	TwinProvider *self
){
	(void)self;
}

static gboolean
twin_register(
	TickerPlugin  *plugin,
	GError       **error
){
	g_autoptr(GObject) provider = g_object_new(TWIN_TYPE_PROVIDER, "name", "stable-nav-twin", "label", "A second plugin named stable-nav", NULL);

	(void)error;
	ticker_plugin_add_provider(plugin, TICKER_PROVIDER(provider));
	return TRUE;
}

TICKER_PLUGIN_DEFINE("stable-nav", "A second plugin named stable-nav", "0", twin_register)
