/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-cli.h - the command line, generated from the command registry.
 *
 * Separate from main.c so the tests run the same parser the program does.
 */

#ifndef TICKER_CLI_H
#define TICKER_CLI_H

#include <ticker.h>

G_BEGIN_DECLS

/* exit statuses; see docs/user/cli.org */
#define TICKER_CLI_EXIT_OK            (0)
#define TICKER_CLI_EXIT_FAILED        (1)
#define TICKER_CLI_EXIT_USAGE         (2)
#define TICKER_CLI_EXIT_NOT_FOUND     (3)
#define TICKER_CLI_EXIT_PROVIDER      (4)
#define TICKER_CLI_EXIT_CONFIRMATION  (5)
#define TICKER_CLI_EXIT_SETUP         (6)

gint
ticker_cli_exit_code(
	const GError *error
);

G_END_DECLS

#endif /* TICKER_CLI_H */
