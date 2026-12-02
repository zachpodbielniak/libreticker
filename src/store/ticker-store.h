/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-store.h - the SQLite database behind libticker (through orm-glib).
 *
 * The store owns one connection and the schema's migrations. It keeps the
 * market data cache (profiles, quotes, bars, dividends, splits,
 * fundamentals, metric histories, and when each was last fetched); later
 * schema versions add accounts, the ledger, portfolios and the rest.
 *
 * Amounts are stored exactly: a TickerDecimal as its integer millionths,
 * a TickerDay as its day number. Several processes may share one database
 * (SQLite in WAL mode with a busy timeout).
 */

#ifndef TICKER_STORE_H
#define TICKER_STORE_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../market/ticker-market.h"
#include "../provider/ticker-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_STORE (ticker_store_get_type())

G_DECLARE_FINAL_TYPE(TickerStore, ticker_store, TICKER, STORE, GObject)

TickerStore *
ticker_store_new(
	const gchar  *path,
	GError      **error
);

const gchar *
ticker_store_get_path(
	TickerStore *self
);

gint64
ticker_store_get_schema_version(
	TickerStore *self
);

/* profiles and instruments */

gboolean
ticker_store_put_profile(
	TickerStore          *self,
	const TickerProfile  *profile,
	GError              **error
);

TickerProfile *
ticker_store_get_profile(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
);

GStrv
ticker_store_list_symbols(
	TickerStore  *self,
	GError      **error
);

/* quotes */

gboolean
ticker_store_put_quote(
	TickerStore        *self,
	const TickerQuote  *quote,
	GError            **error
);

TickerQuote *
ticker_store_get_quote(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
);

/* bars */

gboolean
ticker_store_put_bars(
	TickerStore            *self,
	const TickerBarSeries  *series,
	GError                **error
);

TickerBarSeries *
ticker_store_get_bars(
	TickerStore  *self,
	const gchar  *symbol,
	TickerDay     from,
	TickerDay     to,
	GError      **error
);

/* dividends and splits */

gboolean
ticker_store_put_dividends(
	TickerStore  *self,
	GPtrArray    *dividends,
	GError      **error
);

gboolean
ticker_store_replace_dividends(
	TickerStore  *self,
	const gchar  *symbol,
	GPtrArray    *dividends,
	GError      **error
);

gboolean
ticker_store_put_dividend_notes(
	TickerStore  *self,
	const gchar  *symbol,
	GPtrArray    *notes,
	GError      **error
);

GStrv
ticker_store_get_dividend_notes(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
);

GPtrArray *
ticker_store_get_dividends(
	TickerStore  *self,
	const gchar  *symbol,
	TickerDay     from,
	TickerDay     to,
	GError      **error
);

gboolean
ticker_store_put_splits(
	TickerStore  *self,
	GPtrArray    *splits,
	GError      **error
);

GPtrArray *
ticker_store_get_splits(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
);

/* fundamentals and metric histories */

gboolean
ticker_store_put_fundamentals(
	TickerStore               *self,
	const TickerFundamentals  *fundamentals,
	GError                   **error
);

TickerFundamentals *
ticker_store_get_fundamentals(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
);

gboolean
ticker_store_put_metric_series(
	TickerStore               *self,
	const TickerMetricSeries  *series,
	GError                   **error
);

TickerMetricSeries *
ticker_store_get_metric_series(
	TickerStore  *self,
	const gchar  *symbol,
	const gchar  *metric,
	GError      **error
);

/* cache freshness */

gint
ticker_store_forget_provider(
	TickerStore  *self,
	const gchar  *provider,
	GError      **error
);

gboolean
ticker_store_note_fetch(
	TickerStore               *self,
	const gchar               *symbol,
	TickerProviderCapability   capability,
	const gchar               *provider,
	GError                   **error
);

gint64
ticker_store_get_fetch_time(
	TickerStore               *self,
	const gchar               *symbol,
	TickerProviderCapability   capability,
	gchar                    **provider
);

G_END_DECLS

#endif /* TICKER_STORE_H */
