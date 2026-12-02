/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-error.c - the libticker error domain.
 */

#include "ticker.h"

G_DEFINE_QUARK(ticker-error-quark, ticker_error)

G_DEFINE_ENUM_TYPE(TickerError, ticker_error,
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_FAILED, "failed"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_INVALID_ARGUMENT, "invalid-argument"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_NOT_FOUND, "not-found"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_UNSUPPORTED, "unsupported"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_CONFLICT, "conflict"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_CURRENCY_MISMATCH, "currency-mismatch"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_OVERFLOW, "overflow"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_PARSE, "parse"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_IO, "io"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_STORE, "store"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_NETWORK, "network"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_RATE_LIMITED, "rate-limited"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_AUTH, "auth"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_CANCELLED, "cancelled"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_CONFIRMATION_REQUIRED, "confirmation-required"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_QUERY, "query"),
	G_DEFINE_ENUM_VALUE(TICKER_ERROR_CONFIG, "config"))

/**
 * ticker_error_code_nick:
 * @code: a #TickerError code
 *
 * The stable short name of an error code, as clients print it and the MCP
 * adapter reports it.
 *
 * Returns: (transfer none): the nick, or "unknown" for a foreign code
 */
const gchar *
ticker_error_code_nick(
	gint code
){
	GEnumClass *klass;
	GEnumValue *value;

	klass = (GEnumClass *)g_type_class_ref(TICKER_TYPE_ERROR);
	value = g_enum_get_value(klass, code);
	g_type_class_unref(klass);

	return value != NULL ? value->value_nick : "unknown";
}

/**
 * ticker_error_is_retryable:
 * @error: (nullable): an error
 *
 * Whether trying again later (or another provider now) could succeed: a
 * network failure or a rate limit, as opposed to a bad request.
 *
 * Returns: %TRUE for transient failures
 */
gboolean
ticker_error_is_retryable(
	const GError *error
){
	if (error == NULL)
		return FALSE;
	if (error->domain == TICKER_ERROR)
		return error->code == TICKER_ERROR_NETWORK ||
		       error->code == TICKER_ERROR_RATE_LIMITED;
	if (error->domain == G_IO_ERROR)
		return error->code == G_IO_ERROR_TIMED_OUT ||
		       error->code == G_IO_ERROR_CONNECTION_REFUSED ||
		       error->code == G_IO_ERROR_HOST_UNREACHABLE ||
		       error->code == G_IO_ERROR_NETWORK_UNREACHABLE;
	return FALSE;
}
