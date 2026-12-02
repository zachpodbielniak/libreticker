/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market-service.h - every market data request goes through here.
 *
 * The service routes a request to the providers configured for its
 * capability, in order, falling through on "unsupported", "not found",
 * rate limits and network failures; saves what it gets in the store; and
 * answers from the store while the data is fresh (each capability has its
 * own time-to-live). When every provider fails, data cached earlier is
 * returned rather than nothing.
 */

#ifndef TICKER_MARKET_SERVICE_H
#define TICKER_MARKET_SERVICE_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../provider/ticker-provider.h"
#include "../store/ticker-store.h"
#include "../config/ticker-config.h"

G_BEGIN_DECLS

/**
 * TickerFetchPolicy:
 * @TICKER_FETCH_CACHED: use fresh cached data, fetch otherwise
 * @TICKER_FETCH_REFRESH: always ask the providers (falling back to the cache)
 * @TICKER_FETCH_OFFLINE: only the cache; never touch a provider
 *
 * Where a request may get its data.
 */
typedef enum
{
	TICKER_FETCH_CACHED = 0,
	TICKER_FETCH_REFRESH,
	TICKER_FETCH_OFFLINE
} TickerFetchPolicy;

GType
ticker_fetch_policy_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FETCH_POLICY (ticker_fetch_policy_get_type())

#define TICKER_TYPE_MARKET_SERVICE (ticker_market_service_get_type())

G_DECLARE_FINAL_TYPE(TickerMarketService, ticker_market_service, TICKER, MARKET_SERVICE, GObject)

TickerMarketService *
ticker_market_service_new(
	TickerStore  *store,
	TickerConfig *config
);

void
ticker_market_service_add_provider(
	TickerMarketService *self,
	TickerProvider      *provider
);

TickerProvider *
ticker_market_service_get_provider(
	TickerMarketService *self,
	const gchar         *name
);

GPtrArray *
ticker_market_service_list_providers(
	TickerMarketService *self
);

TickerStore *
ticker_market_service_get_store(
	TickerMarketService *self
);

void
ticker_market_service_quotes_async(
	TickerMarketService  *self,
	const gchar * const  *symbols,
	TickerFetchPolicy     policy,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
);

GPtrArray *
ticker_market_service_quotes_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
);

void
ticker_market_service_history_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerBarSeries *
ticker_market_service_history_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_dividends_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_market_service_dividends_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_splits_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_market_service_splits_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_fundamentals_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerFundamentals *
ticker_market_service_fundamentals_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_metric_async(
	TickerMarketService *self,
	const gchar         *symbol,
	const gchar         *metric,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerMetricSeries *
ticker_market_service_metric_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_profile_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

TickerProfile *
ticker_market_service_profile_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

void
ticker_market_service_search_async(
	TickerMarketService *self,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_market_service_search_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
);

G_END_DECLS

#endif /* TICKER_MARKET_SERVICE_H */
