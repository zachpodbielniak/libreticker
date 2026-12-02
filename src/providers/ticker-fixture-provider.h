/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-fixture-provider.h - market data from YAML files, one per symbol.
 *
 * The tests run on it, and it serves data a person maintains by hand
 * (a private fund, a delisted holding). See docs/user/providers.org for
 * the file format.
 */

#ifndef TICKER_FIXTURE_PROVIDER_H
#define TICKER_FIXTURE_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../provider/ticker-local-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_FIXTURE_PROVIDER (ticker_fixture_provider_get_type())

G_DECLARE_FINAL_TYPE(TickerFixtureProvider, ticker_fixture_provider, TICKER, FIXTURE_PROVIDER,
	TickerLocalProvider)

TickerFixtureProvider *
ticker_fixture_provider_new(
	const gchar *directory
);

const gchar *
ticker_fixture_provider_get_directory(
	TickerFixtureProvider *self
);

void
ticker_fixture_provider_reload(
	TickerFixtureProvider *self
);

G_END_DECLS

#endif /* TICKER_FIXTURE_PROVIDER_H */
