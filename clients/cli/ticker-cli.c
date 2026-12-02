/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-cli.c - what is the CLI's own: its exit statuses. Parsing the
 * words of a command is the library's (ticker-command-line.c), shared
 * with every client that takes typed commands.
 */

#include "ticker-cli.h"

/**
 * ticker_cli_exit_code:
 * @error: (nullable): why a command failed
 *
 * Returns: the exit status for @error (see the TICKER_CLI_EXIT_* values)
 */
gint
ticker_cli_exit_code(
	const GError *error
){
	if (error == NULL)
		return TICKER_CLI_EXIT_OK;
	if (error->domain == G_OPTION_ERROR)
		return TICKER_CLI_EXIT_USAGE;
	if (error->domain != TICKER_ERROR)
		return TICKER_CLI_EXIT_FAILED;
	switch ((TickerError)error->code) {
	case TICKER_ERROR_INVALID_ARGUMENT:
	case TICKER_ERROR_QUERY:
		return TICKER_CLI_EXIT_USAGE;
	case TICKER_ERROR_NOT_FOUND:
		return TICKER_CLI_EXIT_NOT_FOUND;
	case TICKER_ERROR_NETWORK:
	case TICKER_ERROR_RATE_LIMITED:
	case TICKER_ERROR_AUTH:
	case TICKER_ERROR_UNSUPPORTED:
		return TICKER_CLI_EXIT_PROVIDER;
	case TICKER_ERROR_CONFIRMATION_REQUIRED:
		return TICKER_CLI_EXIT_CONFIRMATION;
	case TICKER_ERROR_CONFIG:
	case TICKER_ERROR_STORE:
	case TICKER_ERROR_IO:
		return TICKER_CLI_EXIT_SETUP;
	case TICKER_ERROR_FAILED:
	case TICKER_ERROR_CONFLICT:
	case TICKER_ERROR_CURRENCY_MISMATCH:
	case TICKER_ERROR_OVERFLOW:
	case TICKER_ERROR_PARSE:
	case TICKER_ERROR_CANCELLED:
		break;
	}
	return TICKER_CLI_EXIT_FAILED;
}
