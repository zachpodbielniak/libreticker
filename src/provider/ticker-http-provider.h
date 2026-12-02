/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-http-provider.h - the base of every provider that speaks HTTP.
 *
 * TickerHttpProvider owns what every web API needs and no adapter should
 * write twice: one HTTP session with the configured User-Agent, the API
 * key (as a query parameter or a header), a request rate limit, retries
 * with backoff on 429 and 5xx answers and on dropped connections, a
 * timeout, cancellation, and the mapping of HTTP statuses to %TICKER_ERROR
 * codes the market service understands (401/403: AUTH, 404: NOT_FOUND,
 * 429: RATE_LIMITED, 5xx and transport failures: NETWORK).
 *
 * An adapter derives from it, implements #TickerProvider for what its API
 * offers, builds URLs and parses the answers; nothing else.
 *
 * Setting LIBRETICKER_NO_NETWORK (any non-empty value) makes every request
 * to a host other than 127.0.0.1 or localhost fail at once with
 * %TICKER_ERROR_NETWORK: the hermetic test suite sets it.
 */

#ifndef TICKER_HTTP_PROVIDER_H
#define TICKER_HTTP_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

G_BEGIN_DECLS

#define TICKER_TYPE_HTTP_PROVIDER (ticker_http_provider_get_type())

G_DECLARE_DERIVABLE_TYPE(TickerHttpProvider, ticker_http_provider, TICKER, HTTP_PROVIDER, GObject)

/**
 * TickerHttpProviderClass:
 * @parent_class: the parent class
 * @check_body: looks at an answer the server gave with a success status
 *   and fails with a %TICKER_ERROR when the body says it is an error (some
 *   APIs answer "200 OK" with a rate-limit note); optional
 *
 * The class of HTTP providers.
 */
struct _TickerHttpProviderClass
{
	GObjectClass parent_class;

	gboolean
	(*check_body)(
		TickerHttpProvider  *self,
		guint                status,
		GBytes              *body,
		GError             **error
	);

	/*< private >*/
	gpointer padding[8];
};

const gchar *
ticker_http_provider_get_base_url(
	TickerHttpProvider *self
);

void
ticker_http_provider_set_base_url(
	TickerHttpProvider *self,
	const gchar        *base_url
);

const gchar *
ticker_http_provider_get_api_key(
	TickerHttpProvider *self
);

void
ticker_http_provider_set_api_key(
	TickerHttpProvider *self,
	const gchar        *api_key
);

void
ticker_http_provider_set_user_agent(
	TickerHttpProvider *self,
	const gchar        *user_agent
);

void
ticker_http_provider_set_rate_limit(
	TickerHttpProvider *self,
	guint               per_minute
);

void
ticker_http_provider_set_rate_burst(
	TickerHttpProvider *self,
	guint               burst
);

void
ticker_http_provider_set_retry(
	TickerHttpProvider *self,
	guint               max_retries,
	guint               base_delay_ms
);

guint
ticker_http_provider_get_request_count(
	TickerHttpProvider *self
);

void
ticker_http_provider_get_async(
	TickerHttpProvider  *self,
	const gchar         *url,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GBytes *
ticker_http_provider_get_finish(
	TickerHttpProvider  *self,
	GAsyncResult        *result,
	GError             **error
);

G_END_DECLS

#endif /* TICKER_HTTP_PROVIDER_H */
