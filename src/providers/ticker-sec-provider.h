/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-sec-provider.h - SEC EDGAR (keyless, needs a contact in the User-Agent): reported metric histories (EPS, revenue, dividends declared per share) from XBRL company facts, company profiles and symbol search.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_SEC_PROVIDER_H
#define TICKER_SEC_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_SEC_PROVIDER (ticker_sec_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerSecProvider, ticker_sec_provider, TICKER, SEC_PROVIDER,
	TickerHttpProvider)

TickerSecProvider *
ticker_sec_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_SEC_PROVIDER_H */
