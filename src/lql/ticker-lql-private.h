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

G_END_DECLS

#endif /* TICKER_LQL_PRIVATE_H */
