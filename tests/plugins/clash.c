/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin: a provider named like a built-in one */

#include <ticker.h>

#define CLASH_TYPE_PROVIDER (clash_provider_get_type())

G_DECLARE_FINAL_TYPE(ClashProvider, clash_provider, CLASH, PROVIDER, TickerLocalProvider)

struct _ClashProvider
{
	TickerLocalProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(ClashProvider, clash_provider, TICKER_TYPE_LOCAL_PROVIDER)

static TickerQuote *
clash_lookup_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	(void)provider;
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s: unknown", symbol);
	return NULL;
}

static void
clash_provider_class_init(
	ClashProviderClass *klass
){
	TICKER_LOCAL_PROVIDER_CLASS(klass)->lookup_quote = clash_lookup_quote;
}

static void
clash_provider_init(
	ClashProvider *self
){
	(void)self;
}

static gboolean
clash_register(
	TickerPlugin  *plugin,
	GError       **error
){
	g_autoptr(GObject) provider = g_object_new(CLASH_TYPE_PROVIDER, "name", "demo", "label", "A provider named like a built-in one", NULL);

	(void)error;
	ticker_plugin_add_provider(plugin, TICKER_PROVIDER(provider));
	return TRUE;
}

TICKER_PLUGIN_DEFINE("clash", "A provider named like a built-in one", "0", clash_register)
