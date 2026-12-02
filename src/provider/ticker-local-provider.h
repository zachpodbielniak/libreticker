/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-local-provider.h - the base of providers whose data is already
 * at hand: fixture files, the synthetic demo universe, manual CSV data.
 *
 * A subclass implements plain synchronous lookups; this class turns them
 * into the asynchronous #TickerProvider contract and derives the provider's
 * capabilities from which lookups the subclass implements, so the two can
 * never disagree.
 */

#ifndef TICKER_LOCAL_PROVIDER_H
#define TICKER_LOCAL_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "ticker-provider.h"

G_BEGIN_DECLS

#define TICKER_TYPE_LOCAL_PROVIDER (ticker_local_provider_get_type())

G_DECLARE_DERIVABLE_TYPE(TickerLocalProvider, ticker_local_provider, TICKER, LOCAL_PROVIDER,
	GObject)

/**
 * TickerLocalProviderClass:
 * @parent_class: the parent class
 * @lookup_quote: the latest quote of a symbol, or %NULL with
 *   %TICKER_ERROR_NOT_FOUND when the symbol is unknown
 * @lookup_history: daily bars between two days (either may be
 *   %TICKER_DAY_NONE: unbounded)
 * @lookup_dividends: dividends with ex-days between two days, ascending
 * @lookup_splits: splits between two days, ascending
 * @lookup_fundamentals: a fundamentals snapshot
 * @lookup_metric: the reported history of a metric
 * @lookup_profile: a profile
 * @search: symbols and names matching a query, best first
 * @is_synthetic: whether the data is made up; %NULL means real data
 *
 * Leave a lookup %NULL when the subclass has no such data.
 */
struct _TickerLocalProviderClass
{
	GObjectClass parent_class;

	TickerQuote *
	(*lookup_quote)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		GError              **error
	);

	TickerBarSeries *
	(*lookup_history)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		TickerDay             from,
		TickerDay             to,
		GError              **error
	);

	GPtrArray *
	(*lookup_dividends)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		TickerDay             from,
		TickerDay             to,
		GError              **error
	);

	GPtrArray *
	(*lookup_splits)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		TickerDay             from,
		TickerDay             to,
		GError              **error
	);

	TickerFundamentals *
	(*lookup_fundamentals)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		GError              **error
	);

	TickerMetricSeries *
	(*lookup_metric)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		const gchar          *metric,
		GError              **error
	);

	TickerProfile *
	(*lookup_profile)(
		TickerLocalProvider  *self,
		const gchar          *symbol,
		GError              **error
	);

	GPtrArray *
	(*search)(
		TickerLocalProvider  *self,
		const gchar          *query,
		guint                 limit,
		GError              **error
	);

	gboolean
	(*is_synthetic)(
		TickerLocalProvider *self
	);

	/*< private >*/
	gpointer padding[7];
};

const gchar *
ticker_local_provider_get_name(
	TickerLocalProvider *self
);

G_END_DECLS

#endif /* TICKER_LOCAL_PROVIDER_H */
