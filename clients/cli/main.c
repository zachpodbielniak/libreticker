/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libreticker, the command-line client.
 *
 * The CLI is a thin shell over libticker: process options are parsed here,
 * everything else is a library call.
 */

#include <stdio.h>
#include <stdlib.h>

#include <ticker.h>

#define LIBRETICKER_LICENSE_TEXT \
	"libreticker - track stocks, dividends, accounts and portfolios\n" \
	"Copyright (C) 2026 Zach Podbielniak\n" \
	"\n" \
	"This program is free software: you can redistribute it and/or modify\n" \
	"it under the terms of the GNU Affero General Public License as published\n" \
	"by the Free Software Foundation, either version 3 of the License, or\n" \
	"(at your option) any later version.\n" \
	"\n" \
	"This program is distributed in the hope that it will be useful,\n" \
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n" \
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n" \
	"GNU Affero General Public License for more details.\n" \
	"\n" \
	"You should have received a copy of the GNU Affero General Public License\n" \
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n"

#define LIBRETICKER_EXAMPLES \
	"Examples:\n" \
	"  libreticker --version\n" \
	"  libreticker --license\n"

/* process-wide option values, filled by GOptionContext */
static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL }
};

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;

	context = g_option_context_new("- track stocks, dividends and portfolios");
	g_option_context_add_main_entries(context, option_entries, NULL);
	g_option_context_set_description(context, LIBRETICKER_EXAMPLES);

	if (!g_option_context_parse(context, &argc, &argv, &error)) {
		g_printerr("libreticker: %s\n", error->message);
		return 2;
	}

	if (opt_version) {
		g_print("libreticker %s (%s)\n", ticker_version_string(),
			ticker_version_git_sha());
		return 0;
	}
	if (opt_license) {
		fputs(LIBRETICKER_LICENSE_TEXT, stdout);
		return 0;
	}

	g_printerr("libreticker: nothing to do; see --help\n");
	return 2;
}
