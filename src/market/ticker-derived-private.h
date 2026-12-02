/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-derived-private.h - fundamentals worked out from other data,
 * for when no provider reports them (the keyless providers do not).
 *
 *   eps_ttm             the trailing four quarters of reported diluted EPS
 *                       (the last full year, plus the quarters reported
 *                       since, minus the same quarters a year before), or
 *                       the last full year's when the quarters are missing
 *   pe_ttm              price / eps_ttm, when EPS is positive
 *   shares_outstanding  the latest reported (SEC dei)
 *   market_cap          price * shares_outstanding
 *   dividend_rate       the forward dividend rate (ticker-dividends.c)
 *   dividend_yield      dividend_rate / price
 *   payout_ratio        trailing-twelve-month dividends / eps_ttm
 *   high_52w, low_52w   the highest high and lowest low of the last year
 *
 * Not installed.
 */

#ifndef TICKER_DERIVED_PRIVATE_H
#define TICKER_DERIVED_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

/* the computation itself; any input may be NULL. NULL when nothing at all
 * could be worked out. */
TickerFundamentals *
ticker_fundamentals_derive(
	const gchar         *symbol,
	TickerQuote         *quote,
	TickerBarSeries     *year_of_bars,
	TickerMetricSeries  *eps,
	TickerMetricSeries  *shares,
	TickerDividendStats *dividends,
	TickerDay            today
);

/* gathers the inputs through the market service and derives */
void
ticker_derived_fundamentals_async(
	TickerMarketService *market,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerFundamentals *
ticker_derived_fundamentals_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
);

/* the trailing twelve months of a quarterly-and-yearly metric, or NaN */
gdouble
ticker_metric_trailing_year(
	TickerMetricSeries *series
);

G_END_DECLS

#endif /* TICKER_DERIVED_PRIVATE_H */
