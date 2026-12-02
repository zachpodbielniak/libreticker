/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-provider.h - the contract every market data source implements.
 *
 * A provider advertises what it can fetch (its capabilities) and
 * implements an asynchronous fetch for each. A provider that cannot do
 * something leaves the virtual function unset; the public wrapper then
 * fails with %TICKER_ERROR_UNSUPPORTED, which the router treats as "ask the
 * next provider". Results are the records of ticker-market.h, tagged with
 * the provider's name.
 *
 * Every fetch completes on the thread-default main context of the caller.
 */

#ifndef TICKER_PROVIDER_H
#define TICKER_PROVIDER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../market/ticker-market.h"

G_BEGIN_DECLS

/**
 * TickerProviderCapability:
 * @TICKER_PROVIDER_CAPABILITY_NONE: nothing
 * @TICKER_PROVIDER_CAPABILITY_QUOTE: latest quotes
 * @TICKER_PROVIDER_CAPABILITY_HISTORY: daily price history
 * @TICKER_PROVIDER_CAPABILITY_DIVIDENDS: dividend payment history
 * @TICKER_PROVIDER_CAPABILITY_SPLITS: split history
 * @TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS: a fundamentals snapshot
 * @TICKER_PROVIDER_CAPABILITY_METRICS: reported metric histories (EPS, revenue)
 * @TICKER_PROVIDER_CAPABILITY_PROFILE: who issues a symbol
 * @TICKER_PROVIDER_CAPABILITY_SEARCH: symbol search
 *
 * What a provider can fetch.
 */
typedef enum /*< flags >*/
{
	TICKER_PROVIDER_CAPABILITY_NONE         = 0,
	TICKER_PROVIDER_CAPABILITY_QUOTE        = 1 << 0,
	TICKER_PROVIDER_CAPABILITY_HISTORY      = 1 << 1,
	TICKER_PROVIDER_CAPABILITY_DIVIDENDS    = 1 << 2,
	TICKER_PROVIDER_CAPABILITY_SPLITS       = 1 << 3,
	TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS = 1 << 4,
	TICKER_PROVIDER_CAPABILITY_METRICS      = 1 << 5,
	TICKER_PROVIDER_CAPABILITY_PROFILE      = 1 << 6,
	TICKER_PROVIDER_CAPABILITY_SEARCH       = 1 << 7
} TickerProviderCapability;

GType
ticker_provider_capability_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PROVIDER_CAPABILITY (ticker_provider_capability_get_type())

#define TICKER_TYPE_PROVIDER (ticker_provider_get_type())

G_DECLARE_INTERFACE(TickerProvider, ticker_provider, TICKER, PROVIDER, GObject)

/**
 * TickerProviderInterface:
 * @g_iface: the parent interface
 * @get_name: the stable identifier ("yahoo", "fixture"); required
 * @get_label: a human-readable name; optional, defaults to the name
 * @get_capabilities: what the provider can fetch; required
 * @fetch_quotes_async: fetch latest quotes for several symbols
 * @fetch_quotes_finish: finish it: a #GPtrArray of #TickerQuote
 * @fetch_history_async: fetch daily bars between two days
 * @fetch_history_finish: finish it: a #TickerBarSeries
 * @fetch_dividends_async: fetch dividends with ex-days between two days
 * @fetch_dividends_finish: finish it: a #GPtrArray of #TickerDividend
 * @fetch_splits_async: fetch splits between two days
 * @fetch_splits_finish: finish it: a #GPtrArray of #TickerSplit
 * @fetch_fundamentals_async: fetch a fundamentals snapshot
 * @fetch_fundamentals_finish: finish it: a #TickerFundamentals
 * @fetch_metric_async: fetch the reported history of one metric
 * @fetch_metric_finish: finish it: a #TickerMetricSeries
 * @fetch_profile_async: fetch a profile
 * @fetch_profile_finish: finish it: a #TickerProfile
 * @search_async: search symbols and names
 * @search_finish: finish it: a #GPtrArray of #TickerSearchHit
 * @is_synthetic: whether the data is made up (the demo market); optional,
 *   %FALSE by default. Synthetic data is never merged with real data.
 *
 * The provider interface. Leave a pair unset for anything the provider
 * cannot fetch, and leave its capability out of get_capabilities().
 */
struct _TickerProviderInterface
{
	GTypeInterface g_iface;

	const gchar *
	(*get_name)(
		TickerProvider *self
	);

	const gchar *
	(*get_label)(
		TickerProvider *self
	);

	TickerProviderCapability
	(*get_capabilities)(
		TickerProvider *self
	);

	void
	(*fetch_quotes_async)(
		TickerProvider      *self,
		const gchar * const *symbols,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	GPtrArray *
	(*fetch_quotes_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_history_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		TickerDay            from,
		TickerDay            to,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	TickerBarSeries *
	(*fetch_history_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_dividends_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		TickerDay            from,
		TickerDay            to,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	GPtrArray *
	(*fetch_dividends_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_splits_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		TickerDay            from,
		TickerDay            to,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	GPtrArray *
	(*fetch_splits_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_fundamentals_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	TickerFundamentals *
	(*fetch_fundamentals_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_metric_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		const gchar         *metric,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	TickerMetricSeries *
	(*fetch_metric_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*fetch_profile_async)(
		TickerProvider      *self,
		const gchar         *symbol,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	TickerProfile *
	(*fetch_profile_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	void
	(*search_async)(
		TickerProvider      *self,
		const gchar         *query,
		guint                limit,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	GPtrArray *
	(*search_finish)(
		TickerProvider  *self,
		GAsyncResult    *result,
		GError         **error
	);

	gboolean
	(*is_synthetic)(
		TickerProvider *self
	);

	/*< private >*/
	gpointer padding[7];
};

const gchar *
ticker_provider_get_name(
	TickerProvider *self
);

const gchar *
ticker_provider_get_label(
	TickerProvider *self
);

TickerProviderCapability
ticker_provider_get_capabilities(
	TickerProvider *self
);

gboolean
ticker_provider_is_synthetic(
	TickerProvider *self
);

gboolean
ticker_provider_has_capability(
	TickerProvider           *self,
	TickerProviderCapability  capability
);

void
ticker_provider_fetch_quotes_async(
	TickerProvider      *self,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_provider_fetch_quotes_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_history_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerBarSeries *
ticker_provider_fetch_history_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_dividends_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_provider_fetch_dividends_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_splits_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_provider_fetch_splits_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_fundamentals_async(
	TickerProvider      *self,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerFundamentals *
ticker_provider_fetch_fundamentals_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_metric_async(
	TickerProvider      *self,
	const gchar         *symbol,
	const gchar         *metric,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerMetricSeries *
ticker_provider_fetch_metric_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_fetch_profile_async(
	TickerProvider      *self,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerProfile *
ticker_provider_fetch_profile_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

void
ticker_provider_search_async(
	TickerProvider      *self,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_provider_search_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
);

G_END_DECLS

#endif /* TICKER_PROVIDER_H */
