/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-demo-provider.h - a deterministic synthetic market for demos,
 * screenshots and first runs.
 *
 * Every number it serves is generated: prices follow a seeded random walk
 * ending at a plausible current price, dividends follow a growth schedule
 * (with the cuts, specials and splits real histories have), fundamentals
 * are derived from those. The same anchor day always gives the same data.
 * It is labelled "demo" everywhere it appears; it is not market data.
 */

#ifndef TICKER_DEMO_PROVIDER_H
#define TICKER_DEMO_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-local-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_DEMO_PROVIDER (ticker_demo_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerDemoProvider, ticker_demo_provider, TICKER, DEMO_PROVIDER,
	TickerLocalProvider)

TickerDemoProvider *
ticker_demo_provider_new(
	TickerDay anchor
);

TickerDay
ticker_demo_provider_get_anchor(
	TickerDemoProvider *self
);

GStrv
ticker_demo_provider_list_symbols(
	TickerDemoProvider *self
);

G_END_DECLS

#endif /* TICKER_DEMO_PROVIDER_H */
