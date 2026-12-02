/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql.h - libreticker's data as LQL sources, and running queries.
 *
 * libreticker registers source commands in an LQL environment:
 *
 *   quotes "SCHD", "O"                    latest quotes
 *   history "KO", from: "-5y"             daily prices
 *   dividends "O", "MAIN", from: "-2y"    dividend payments, all four dates
 *   splits "SCHD"                         splits
 *   fundamentals "KO", "PEP"              one wide row per symbol
 *   profiles "VICI"                       who issues each symbol
 *   metrics "KO", metric: "eps_diluted"   reported metric histories
 *   universe                              every symbol libreticker knows
 *
 * Symbols are given as arguments (strings or lists, so a $symbols
 * parameter works), or by a following filter symbol == "X". The columns
 * are those the matching CLI commands print. Every screener, widget and
 * dashboard is an LQL query over these sources, and any host with an LQL
 * environment (cmacs, a script) can register them with ticker_lql_register().
 */

#ifndef TICKER_LQL_H
#define TICKER_LQL_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

gboolean
ticker_lql_register(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
);

LqlEnvironment *
ticker_context_get_lql(
	TickerContext *context
);

void
ticker_lql_run_async(
	TickerContext       *context,
	const gchar         *query,
	LqlRecord           *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

LqlTable *
ticker_lql_run_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
);

LqlValue *
ticker_lql_value_from_text(
	const gchar *text
);

G_END_DECLS

#endif /* TICKER_LQL_H */
