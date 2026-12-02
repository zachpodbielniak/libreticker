/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql-private.h - the LQL sources registered beyond the market's.
 * Not installed.
 */

#ifndef TICKER_LQL_PRIVATE_H
#define TICKER_LQL_PRIVATE_H

#include <lql.h>

#include "ticker.h"

G_BEGIN_DECLS

/* accounts, transactions, holdings, income (ticker-lql-ledger.c) */
gboolean
ticker_lql_register_ledger(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
);

/* watchlists, portfolios, portfolio_holdings, portfolio_drift, tags,
 * screens and has_tag() (ticker-lql-collections.c) */
gboolean
ticker_lql_register_collections(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
);

/* strategies, backtest, strategy_compare and projection
 * (ticker-lql-strategy.c) */
gboolean
ticker_lql_register_strategies(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
);

/* the symbols a market source's tag:, watchlist:, portfolio: and held:
 * parameters choose; *symbols is NULL when none of them is given */
gboolean
ticker_lql_selected_symbols(
	TickerContext    *context,
	LqlFetchRequest  *request,
	GPtrArray       **symbols,
	GError          **error
);

/* describes those parameters */
void
ticker_lql_add_selection_parameters(
	GPtrArray *params
);

G_END_DECLS

#endif /* TICKER_LQL_PRIVATE_H */
