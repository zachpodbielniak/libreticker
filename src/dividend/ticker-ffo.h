/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ffo.h - funds from operations: how well a REIT's dividend is
 * covered, which earnings per share do not tell.
 *
 * A REIT depreciates its buildings, which mostly hold or gain value, so its
 * net income -- and EPS, and a payout ratio over EPS -- understates what it
 * earns: a REIT paying "150% of EPS" can be well covered. REITs are judged
 * on FFO and AFFO instead:
 *
 *   FFO  = net income to common + real estate depreciation and amortization
 *          + impairments of real estate - gains on sales of real estate
 *          (NAREIT's definition)
 *   AFFO = FFO - recurring capital improvements - straight-line rent
 *          (an estimate: each REIT defines its own AFFO, outside its
 *          financial statements; this one uses what XBRL carries)
 *
 * Both per share (diluted weighted shares) and as payout ratios: the
 * trailing twelve months' dividends over each.
 */

#ifndef TICKER_FFO_H
#define TICKER_FFO_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../market/ticker-market-service.h"

G_BEGIN_DECLS

/**
 * TickerFfo:
 * @symbol: the symbol
 * @as_of: the end of the latest period the figures cover, or
 *   %TICKER_DAY_NONE
 * @net_income: trailing-year net income to common shareholders
 * @depreciation: trailing-year depreciation and amortization
 * @impairments: trailing-year impairments of real estate (0 when none reported)
 * @gains: trailing-year gains on sales of real estate (0 when none reported)
 * @ffo: funds from operations, trailing year
 * @shares: diluted weighted shares, latest period
 * @ffo_per_share: @ffo over @shares
 * @capital_improvements: trailing-year capital improvements
 * @straight_line_rent: trailing-year straight-line rent
 * @affo: adjusted funds from operations (an estimate)
 * @affo_per_share: @affo over @shares
 * @eps: trailing-year diluted EPS
 * @dividends_ttm: dividends per share paid in the last twelve months
 * @eps_payout_ratio: @dividends_ttm over @eps
 * @ffo_payout_ratio: @dividends_ttm over @ffo_per_share
 * @affo_payout_ratio: @dividends_ttm over @affo_per_share
 * @notes: (array zero-terminated=1): what was missing or assumed
 *
 * A REIT's funds from operations. Amounts are in the reporting currency;
 * every figure is NaN when unknown; ratios are fractions (0.75 is 75%).
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar     *symbol;
	TickerDay  as_of;
	gdouble    net_income;
	gdouble    depreciation;
	gdouble    impairments;
	gdouble    gains;
	gdouble    ffo;
	gdouble    shares;
	gdouble    ffo_per_share;
	gdouble    capital_improvements;
	gdouble    straight_line_rent;
	gdouble    affo;
	gdouble    affo_per_share;
	gdouble    eps;
	gdouble    dividends_ttm;
	gdouble    eps_payout_ratio;
	gdouble    ffo_payout_ratio;
	gdouble    affo_payout_ratio;
	gchar    **notes;
} TickerFfo;

GType
ticker_ffo_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FFO (ticker_ffo_get_type())

TickerFfo *
ticker_ffo_new(
	const gchar *symbol
);

TickerFfo *
ticker_ffo_ref(
	TickerFfo *self
);

void
ticker_ffo_unref(
	TickerFfo *self
);

void
ticker_ffo_compute(
	TickerFfo *self
);

void
ticker_ffo_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            today,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_ffo_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerFfo, ticker_ffo_unref)

G_END_DECLS

#endif /* TICKER_FFO_H */
