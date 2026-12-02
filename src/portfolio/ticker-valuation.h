/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-valuation.h - what a portfolio holds, what it is worth and how
 * far it has drifted from its targets.
 *
 * A portfolio's positions are its accounts' positions merged by symbol
 * (with the accounts' cash), or a model portfolio's holdings. Valued at
 * the latest quotes, each security is given to a sleeve: the first sleeve,
 * in order, whose selector takes it -- "rest" last -- or to none. Cash goes
 * to the "cash" sleeve, else to "rest". Each sleeve then has its value,
 * its share of the whole, its drift from the target (actual - target) and
 * the amount that would bring it back (positive: buy).
 */

#ifndef TICKER_VALUATION_H
#define TICKER_VALUATION_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../market/ticker-market-service.h"
#include "../ledger/ticker-ledger.h"
#include "ticker-collections.h"

G_BEGIN_DECLS

/**
 * TICKER_SLEEVE_UNASSIGNED:
 *
 * The sleeve of what no target sleeve takes.
 */
#define TICKER_SLEEVE_UNASSIGNED "(unassigned)"

/**
 * TickerSleeveState:
 * @sleeve: the sleeve's name
 * @selector: its selector, or %NULL for %TICKER_SLEEVE_UNASSIGNED
 * @target: its target share, a fraction
 * @value: what it holds is worth
 * @actual: its share of the portfolio's value, a fraction (0 when the
 *   portfolio is worth nothing)
 * @drift: @actual - @target
 * @difference: what to buy (positive) or sell (negative) to reach the target
 * @symbols: (element-type utf8): the securities it holds
 *
 * One sleeve of a valued portfolio.
 */
typedef struct
{
	gchar         *sleeve;
	gchar         *selector;
	gdouble        target;
	TickerDecimal  value;
	gdouble        actual;
	gdouble        drift;
	TickerDecimal  difference;
	GPtrArray     *symbols;
} TickerSleeveState;

/**
 * TickerValuation:
 * @portfolio: the portfolio
 * @as_of: the day its positions are for
 * @positions: (element-type TickerPosition): what it holds, by symbol
 * @quotes: (element-type utf8 TickerQuote): the quotes found, by symbol
 * @sleeve_of: (element-type utf8 utf8): each symbol's sleeve
 * @cash: its cash
 * @value: the holdings at their prices plus the cash
 * @cost: the cost of the holdings valued
 * @unvalued: how many positions had no price (left out of @value)
 * @sleeves: (element-type TickerSleeveState): its target sleeves (and
 *   %TICKER_SLEEVE_UNASSIGNED, when something is), in order
 * @issues: (element-type utf8): what did not add up
 *
 * A portfolio valued.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	TickerPortfolio *portfolio;
	TickerDay        as_of;
	GPtrArray       *positions;
	GHashTable      *quotes;
	GHashTable      *sleeve_of;
	TickerDecimal    cash;
	TickerDecimal    value;
	TickerDecimal    cost;
	guint            unvalued;
	GPtrArray       *sleeves;
	GPtrArray       *issues;
} TickerValuation;

GType
ticker_valuation_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_VALUATION (ticker_valuation_get_type())

TickerValuation *
ticker_valuation_ref(
	TickerValuation *self
);

void
ticker_valuation_unref(
	TickerValuation *self
);

const TickerSleeveState *
ticker_valuation_find_sleeve(
	const TickerValuation *self,
	const gchar           *sleeve
);

GPtrArray *
ticker_portfolio_positions(
	TickerPortfolio  *portfolio,
	TickerLedger     *ledger,
	TickerDay         as_of,
	TickerDecimal    *cash,
	GPtrArray        *issues,
	GError          **error
);

TickerValuation *
ticker_valuation_compute(
	TickerCollections *collections,
	TickerPortfolio   *portfolio,
	TickerDay          as_of,
	GPtrArray         *positions,
	const TickerDecimal *cash,
	GPtrArray         *quotes
);

void
ticker_portfolio_value_async(
	TickerMarketService *market,
	TickerLedger        *ledger,
	TickerCollections   *collections,
	TickerPortfolio     *portfolio,
	TickerDay            as_of,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerValuation *
ticker_portfolio_value_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerValuation, ticker_valuation_unref)

G_END_DECLS

#endif /* TICKER_VALUATION_H */
