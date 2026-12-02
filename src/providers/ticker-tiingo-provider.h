/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tiingo-provider.h - Tiingo (API key): daily history with dividends and splits, quotes and profiles.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_TIINGO_PROVIDER_H
#define TICKER_TIINGO_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_TIINGO_PROVIDER (ticker_tiingo_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerTiingoProvider, ticker_tiingo_provider, TICKER, TIINGO_PROVIDER,
	TickerHttpProvider)

TickerTiingoProvider *
ticker_tiingo_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_TIINGO_PROVIDER_H */
