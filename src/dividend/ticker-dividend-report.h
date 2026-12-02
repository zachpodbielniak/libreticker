/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dividend-report.h - dividend statistics and calendars for a set
 * of symbols, fetched through the market service.
 *
 * Both read each symbol's whole dividend history (merged across the
 * providers, cached); the statistics also read its quote (for the yield)
 * and fundamentals (the trailing EPS, for the payout ratio). A symbol
 * whose history cannot be had is reported in @failures and left out; a
 * missing quote or EPS only leaves the yield or payout ratio unknown.
 */

#ifndef TICKER_DIVIDEND_REPORT_H
#define TICKER_DIVIDEND_REPORT_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "../market/ticker-market-service.h"
#include "ticker-dividends.h"

G_BEGIN_DECLS

void
ticker_dividend_stats_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            today,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_dividend_stats_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
);

void
ticker_dividend_calendar_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_dividend_calendar_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
);

G_END_DECLS

#endif /* TICKER_DIVIDEND_REPORT_H */
