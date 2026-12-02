/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin whose register function fails, as one missing an API key would */

#include <ticker.h>

static gboolean
refuses_register(
	TickerPlugin  *plugin,
	GError       **error
){
	(void)plugin;
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_AUTH, "no API key in secrets.yaml");
	return FALSE;
}

TICKER_PLUGIN_DEFINE("refuses", "Refuses to register", "0", refuses_register)
