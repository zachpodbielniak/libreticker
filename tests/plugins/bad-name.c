/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin with a name that is not one */

#include <ticker.h>

static gboolean
bad_name_register(
	TickerPlugin  *plugin,
	GError       **error
){
	(void)plugin;
	(void)error;
	return TRUE;
}

TICKER_PLUGIN_DEFINE("Bad Name", "An invalid name", "0", bad_name_register)
