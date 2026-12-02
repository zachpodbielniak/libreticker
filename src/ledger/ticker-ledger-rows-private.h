/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger-rows-private.h - accounts, transactions and holdings as
 * LQL rows: the one definition the commands (libreticker holdings list)
 * and the LQL sources (holdings, transactions, income) share. Not
 * installed.
 */

#ifndef TICKER_LEDGER_ROWS_PRIVATE_H
#define TICKER_LEDGER_ROWS_PRIVATE_H

#include <lql.h>

#include "ticker.h"

G_BEGIN_DECLS

void
ticker_rows_account_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_account(
	const TickerAccount *account
);

void
ticker_rows_transaction_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_transaction(
	const TickerTransaction *transaction,
	const gchar             *account
);

/* a holding: the position, and its value at @quote (NULL: unvalued);
 * weight is filled in by ticker_rows_holdings_weigh() */
void
ticker_rows_holding_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_holding(
	const TickerPosition *position,
	const gchar          *account,
	const TickerQuote    *quote
);

/* sets every row's weight: its value over the table's total value */
void
ticker_rows_holdings_weigh(
	LqlTable *table
);

/* account id -> name for every account, for the rows above */
GHashTable *
ticker_rows_account_names(
	TickerLedger *ledger
);

G_END_DECLS

#endif /* TICKER_LEDGER_ROWS_PRIVATE_H */
