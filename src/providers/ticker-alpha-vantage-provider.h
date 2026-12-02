/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-alpha-vantage-provider.h - Alpha Vantage (API key): quotes, daily history, dividends with all four dates, splits, fundamentals, profiles and search.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_ALPHA_VANTAGE_PROVIDER_H
#define TICKER_ALPHA_VANTAGE_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_ALPHA_VANTAGE_PROVIDER (ticker_alpha_vantage_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerAlphaVantageProvider, ticker_alpha_vantage_provider, TICKER, ALPHA_VANTAGE_PROVIDER,
	TickerHttpProvider)

TickerAlphaVantageProvider *
ticker_alpha_vantage_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_ALPHA_VANTAGE_PROVIDER_H */
