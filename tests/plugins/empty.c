/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin that registers no provider */

#include <ticker.h>

static gboolean
empty_register(
	TickerPlugin  *plugin,
	GError       **error
){
	(void)plugin;
	(void)error;
	return TRUE;
}

TICKER_PLUGIN_DEFINE("empty", "Adds nothing", "0", empty_register)
