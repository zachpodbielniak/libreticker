/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-yahoo-provider.h - Yahoo Finance (keyless): quotes, daily history, dividends, splits, profiles and search from the chart and search endpoints.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_YAHOO_PROVIDER_H
#define TICKER_YAHOO_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_YAHOO_PROVIDER (ticker_yahoo_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerYahooProvider, ticker_yahoo_provider, TICKER, YAHOO_PROVIDER,
	TickerHttpProvider)

TickerYahooProvider *
ticker_yahoo_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_YAHOO_PROVIDER_H */
