/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-fmp-provider.h - Financial Modeling Prep (API key): quotes, daily history, dividends with all four dates, splits, profiles and search.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_FMP_PROVIDER_H
#define TICKER_FMP_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_FMP_PROVIDER (ticker_fmp_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerFmpProvider, ticker_fmp_provider, TICKER, FMP_PROVIDER,
	TickerHttpProvider)

TickerFmpProvider *
ticker_fmp_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_FMP_PROVIDER_H */
