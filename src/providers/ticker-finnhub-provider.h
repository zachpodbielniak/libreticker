/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-finnhub-provider.h - Finnhub (API key): quotes, fundamentals, profiles and search.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_FINNHUB_PROVIDER_H
#define TICKER_FINNHUB_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_FINNHUB_PROVIDER (ticker_finnhub_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerFinnhubProvider, ticker_finnhub_provider, TICKER, FINNHUB_PROVIDER,
	TickerHttpProvider)

TickerFinnhubProvider *
ticker_finnhub_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_FINNHUB_PROVIDER_H */
