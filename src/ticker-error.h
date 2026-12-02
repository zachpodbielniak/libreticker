/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-error.h - the libticker error domain.
 *
 * One domain covers the library: the codes are what a command reports to
 * every client (CLI exit status, toast, MCP error), so they are stable and
 * never renumbered. New codes are appended.
 */

#ifndef TICKER_ERROR_H
#define TICKER_ERROR_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * TICKER_ERROR:
 *
 * The error domain of libticker.
 */
#define TICKER_ERROR (ticker_error_quark())

/**
 * TickerError:
 * @TICKER_ERROR_FAILED: an unexpected failure with no better code
 * @TICKER_ERROR_INVALID_ARGUMENT: a request carried a missing or malformed value
 * @TICKER_ERROR_NOT_FOUND: the named symbol, account, widget or record does not exist
 * @TICKER_ERROR_UNSUPPORTED: the provider or object cannot perform the operation
 * @TICKER_ERROR_CONFLICT: a record changed since it was read (optimistic version)
 * @TICKER_ERROR_CURRENCY_MISMATCH: arithmetic was attempted across currencies
 * @TICKER_ERROR_OVERFLOW: an exact decimal computation left the representable range
 * @TICKER_ERROR_PARSE: input text (CSV, YAML, a provider payload) could not be parsed
 * @TICKER_ERROR_IO: a file could not be read or written
 * @TICKER_ERROR_STORE: the database refused an operation
 * @TICKER_ERROR_NETWORK: a provider could not be reached
 * @TICKER_ERROR_RATE_LIMITED: a provider refused because of its rate limit or quota
 * @TICKER_ERROR_AUTH: a provider refused the configured credentials
 * @TICKER_ERROR_CANCELLED: the operation was cancelled
 * @TICKER_ERROR_CONFIRMATION_REQUIRED: a destructive command was invoked without confirm
 * @TICKER_ERROR_QUERY: an LQL query failed to prepare or run
 * @TICKER_ERROR_CONFIG: the configuration is invalid
 *
 * Error codes in the %TICKER_ERROR domain.
 */
typedef enum
{
	TICKER_ERROR_FAILED = 0,
	TICKER_ERROR_INVALID_ARGUMENT,
	TICKER_ERROR_NOT_FOUND,
	TICKER_ERROR_UNSUPPORTED,
	TICKER_ERROR_CONFLICT,
	TICKER_ERROR_CURRENCY_MISMATCH,
	TICKER_ERROR_OVERFLOW,
	TICKER_ERROR_PARSE,
	TICKER_ERROR_IO,
	TICKER_ERROR_STORE,
	TICKER_ERROR_NETWORK,
	TICKER_ERROR_RATE_LIMITED,
	TICKER_ERROR_AUTH,
	TICKER_ERROR_CANCELLED,
	TICKER_ERROR_CONFIRMATION_REQUIRED,
	TICKER_ERROR_QUERY,
	TICKER_ERROR_CONFIG
} TickerError;

GQuark
ticker_error_quark(
	void
);

GType
ticker_error_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ERROR (ticker_error_get_type())

const gchar *
ticker_error_code_nick(
	gint code
);

gboolean
ticker_error_is_retryable(
	const GError *error
);

G_END_DECLS

#endif /* TICKER_ERROR_H */
