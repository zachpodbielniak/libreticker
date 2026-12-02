/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-instruments.h - the instrument kinds libticker implements:
 * equities, funds, cash equivalents and indices.
 */

#ifndef TICKER_INSTRUMENTS_H
#define TICKER_INSTRUMENTS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "ticker-instrument.h"

G_BEGIN_DECLS

/**
 * TickerFundKind:
 * @TICKER_FUND_KIND_ETF: an exchange-traded fund
 * @TICKER_FUND_KIND_MUTUAL_FUND: an open-end mutual fund
 * @TICKER_FUND_KIND_CLOSED_END: a closed-end fund
 * @TICKER_FUND_KIND_OTHER: any other pooled vehicle
 *
 * The structure of a fund.
 */
typedef enum
{
	TICKER_FUND_KIND_ETF = 0,
	TICKER_FUND_KIND_MUTUAL_FUND,
	TICKER_FUND_KIND_CLOSED_END,
	TICKER_FUND_KIND_OTHER
} TickerFundKind;

GType
ticker_fund_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FUND_KIND (ticker_fund_kind_get_type())

#define TICKER_TYPE_EQUITY (ticker_equity_get_type())
G_DECLARE_FINAL_TYPE(TickerEquity, ticker_equity, TICKER, EQUITY, TickerInstrument)

#define TICKER_TYPE_FUND (ticker_fund_get_type())
G_DECLARE_FINAL_TYPE(TickerFund, ticker_fund, TICKER, FUND, TickerInstrument)

#define TICKER_TYPE_CASH_EQUIVALENT (ticker_cash_equivalent_get_type())
G_DECLARE_FINAL_TYPE(TickerCashEquivalent, ticker_cash_equivalent, TICKER, CASH_EQUIVALENT,
	TickerInstrument)

#define TICKER_TYPE_INDEX (ticker_index_get_type())
G_DECLARE_FINAL_TYPE(TickerIndex, ticker_index, TICKER, INDEX, TickerInstrument)

TickerFundKind
ticker_fund_get_fund_kind(
	TickerFund *self
);

void
ticker_fund_set_fund_kind(
	TickerFund     *self,
	TickerFundKind  fund_kind
);

gdouble
ticker_fund_get_expense_ratio(
	TickerFund *self
);

void
ticker_fund_set_expense_ratio(
	TickerFund *self,
	gdouble     expense_ratio
);

G_END_DECLS

#endif /* TICKER_INSTRUMENTS_H */
