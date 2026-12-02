/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin built for another plugin API: refused */

#include <ticker.h>

static gboolean
bad_api_register(
	TickerPlugin  *plugin,
	GError       **error
){
	(void)plugin;
	(void)error;
	return TRUE;
}

G_MODULE_EXPORT const TickerPluginInfo ticker_plugin_info = {
	999, "bad-api", "Built for API 999", "0", bad_api_register
};
