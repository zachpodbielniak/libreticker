/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* a test plugin that is not one: it exports no ticker_plugin_info */

#include <gmodule.h>

G_MODULE_EXPORT int not_a_plugin = 1;
