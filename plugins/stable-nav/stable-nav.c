/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * stable-nav.c - a libreticker provider plugin: money market funds at
 * their stable $1.00 net asset value.
 *
 * Core positions and sweep funds (SPAXX, FDRXX, VMFXX, SWVXX, ...) hold
 * their price at $1.00, yet the quote providers often know nothing of
 * them, which leaves the cash of an account unvalued. This plugin answers
 * quotes for them, and nothing else, so every other symbol falls through
 * to the next provider.
 *
 * Settings (plugins.settings.stable-nav in config.yaml):
 *   symbols: [SPAXX, FDRXX]   # replaces the built-in list
 *   extra: [MYMMF]            # adds to it
 *
 * It is also the worked example of a plugin: a TickerLocalProvider
 * subclass defined here, added in the register function, exported with
 * TICKER_PLUGIN_DEFINE(). Build it as a shared object without linking
 * libreticker: the host program provides the library.
 */

#include <ticker.h>

/* well-known stable-NAV money market and sweep funds */
static const gchar * const default_symbols[] = {
	"SPAXX", "FDRXX", "FZFXX", "SPRXX", "FZDXX", "FTEXX", "VMFXX", "VMRXX", "VUSXX",
	"SWVXX", "SNVXX", "SNOXX", "SNSXX", "TTTXX", NULL
};

#define STABLE_NAV_TYPE_PROVIDER (stable_nav_provider_get_type())

G_DECLARE_FINAL_TYPE(StableNavProvider, stable_nav_provider, STABLE_NAV, PROVIDER, TickerLocalProvider)

struct _StableNavProvider
{
	TickerLocalProvider parent_instance;

	GHashTable *symbols;   /* the funds it prices */
};

G_DEFINE_FINAL_TYPE(StableNavProvider, stable_nav_provider, TICKER_TYPE_LOCAL_PROVIDER)

/* a quote of exactly 1.00 for a fund it knows; NOT_FOUND for the rest */
static TickerQuote *
stable_nav_lookup_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	StableNavProvider *self = STABLE_NAV_PROVIDER(provider);
	g_autofree gchar *normal = ticker_symbol_normalize(symbol);
	TickerDecimal one = ticker_decimal_from_units(TICKER_DECIMAL_SCALE);
	TickerQuote *quote;

	if (normal == NULL || !g_hash_table_contains(self->symbols, normal)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s is not a stable-NAV fund", symbol);
		return NULL;
	}
	quote = ticker_quote_new(normal, "USD", &one);
	quote->previous_close = one;
	quote->has_previous_close = TRUE;
	quote->open = quote->high = quote->low = one;
	quote->has_range = TRUE;
	quote->market_time = g_get_real_time();
	ticker_quote_set_provider(quote, "stable-nav");
	return quote;
}

static void
stable_nav_provider_finalize(
	GObject *object
){
	g_hash_table_unref(STABLE_NAV_PROVIDER(object)->symbols);

	G_OBJECT_CLASS(stable_nav_provider_parent_class)->finalize(object);
}

static void
stable_nav_provider_class_init(
	StableNavProviderClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = stable_nav_provider_finalize;
	TICKER_LOCAL_PROVIDER_CLASS(klass)->lookup_quote = stable_nav_lookup_quote;
}

static void
stable_nav_provider_init(
	StableNavProvider *self
){
	self->symbols = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

/* adds each valid symbol of @list; FALSE (and @error) on one that is not */
static gboolean
add_symbols(
	StableNavProvider    *self,
	const gchar * const  *list,
	GError              **error
){
	guint i;

	for (i = 0; list != NULL && list[i] != NULL; i++) {
		gchar *normal = ticker_symbol_normalize(list[i]);

		if (normal == NULL || !ticker_symbol_is_valid(normal)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "'%s' is not a symbol", list[i]);
			g_free(normal);
			return FALSE;
		}
		g_hash_table_add(self->symbols, normal);
	}
	return TRUE;
}

static gboolean
stable_nav_register(
	TickerPlugin  *plugin,
	GError       **error
){
	g_autoptr(StableNavProvider) provider = NULL;
	g_auto(GStrv) symbols = ticker_plugin_dup_setting_strv(plugin, "symbols");
	g_auto(GStrv) extra = ticker_plugin_dup_setting_strv(plugin, "extra");

	provider = g_object_new(STABLE_NAV_TYPE_PROVIDER, "name", "stable-nav",
		"label", "Stable-NAV money market funds", NULL);
	if (!add_symbols(provider, symbols != NULL ? (const gchar * const *)symbols : default_symbols, error) ||
	    !add_symbols(provider, (const gchar * const *)extra, error))
		return FALSE;
	ticker_plugin_add_provider(plugin, TICKER_PROVIDER(provider));
	return TRUE;
}

TICKER_PLUGIN_DEFINE("stable-nav", "Money market funds at their stable $1.00 NAV", "1.0.0", stable_nav_register)
