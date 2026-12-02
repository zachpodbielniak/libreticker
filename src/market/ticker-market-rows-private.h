/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market-rows-private.h - market records as LQL rows.
 *
 * The one definition of how a quote, a bar, a dividend, a split, a
 * metric point, fundamentals and a profile look as rows. The commands
 * (libreticker dividends list) and the LQL sources (dividends "O") both
 * use it, so the columns a query sees are the columns the CLI prints,
 * and a widget's query can be pasted anywhere. Not installed.
 */

#ifndef TICKER_MARKET_ROWS_PRIVATE_H
#define TICKER_MARKET_ROWS_PRIVATE_H

#include <lql.h>

#include "ticker.h"

G_BEGIN_DECLS

void
ticker_rows_quote_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_quote(
	const TickerQuote *quote
);

void
ticker_rows_bar_columns(
	LqlTable *table,
	gboolean  with_symbol
);

LqlRecord *
ticker_rows_bar(
	const gchar     *symbol,
	const TickerBar *bar
);

void
ticker_rows_dividend_columns(
	LqlTable *table,
	gboolean  with_symbol
);

LqlRecord *
ticker_rows_dividend(
	const TickerDividend *dividend,
	gboolean              with_symbol
);

void
ticker_rows_split_columns(
	LqlTable *table,
	gboolean  with_symbol
);

LqlRecord *
ticker_rows_split(
	const TickerSplit *split,
	gboolean           with_symbol
);

void
ticker_rows_metric_columns(
	LqlTable *table,
	gboolean  with_symbol
);

LqlRecord *
ticker_rows_metric(
	const TickerMetricSeries *series,
	const TickerMetricPoint  *point,
	gboolean                  with_symbol
);

LqlRecord *
ticker_rows_fundamentals(
	const TickerFundamentals *fundamentals
);

LqlRecord *
ticker_rows_profile(
	const TickerProfile *profile
);

void
ticker_rows_profile_columns(
	LqlTable *table
);

LqlValue *
ticker_rows_decimal(
	const TickerDecimal *value
);

LqlValue *
ticker_rows_day(
	TickerDay day
);

LqlValue *
ticker_rows_string(
	const gchar *text
);

/* dividend statistics: one row per symbol (see ticker-dividends.h) */
void
ticker_rows_dividend_stats_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_dividend_stats(
	const TickerDividendStats *stats
);

/* funds from operations: one row per symbol (see ticker-ffo.h) */
void
ticker_rows_ffo_columns(
	LqlTable *table
);

LqlRecord *
ticker_rows_ffo(
	const TickerFfo *ffo
);

G_END_DECLS

#endif /* TICKER_MARKET_ROWS_PRIVATE_H */
