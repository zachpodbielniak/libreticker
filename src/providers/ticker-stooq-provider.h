/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-stooq-provider.h - Stooq (keyless): daily price history and latest quotes as CSV.
 *
 * See docs/user/providers.org for what it supplies, its limits and keys.
 */

#ifndef TICKER_STOOQ_PROVIDER_H
#define TICKER_STOOQ_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-http-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_STOOQ_PROVIDER (ticker_stooq_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerStooqProvider, ticker_stooq_provider, TICKER, STOOQ_PROVIDER,
	TickerHttpProvider)

TickerStooqProvider *
ticker_stooq_provider_new(
	void
);

G_END_DECLS

#endif /* TICKER_STOOQ_PROVIDER_H */
