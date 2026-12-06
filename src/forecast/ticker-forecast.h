/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-forecast.h - forecasting a security's metrics.
 *
 * A forecast is an LQL query: the metric's history as a series (monthly
 * closes, yearly dividends per share, fiscal-year EPS, revenue or P/E)
 * piped through LQL's forecast command, which fits a model (chosen on
 * held-out data unless named) and continues the series with a 95%
 * interval. ticker_forecast_query() gives the query -- to read, copy into
 * a widget or change -- and ticker_forecast_async() runs it.
 */

#ifndef TICKER_FORECAST_H
#define TICKER_FORECAST_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>
#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerForecastMetric:
 * @TICKER_FORECAST_PRICE: week-end closes (horizon in weeks; weeks, not
 *   months, because LQL's forecast needs a regular step and calendar
 *   months are 28 to 31 days)
 * @TICKER_FORECAST_DIVIDENDS: regular dividends per share each complete
 *   year, split-adjusted (horizon in years)
 * @TICKER_FORECAST_EPS: diluted earnings per share each fiscal year
 * @TICKER_FORECAST_REVENUE: revenue each fiscal year
 * @TICKER_FORECAST_PE: the year-end price over that fiscal year's EPS
 *
 * What a forecast continues.
 */
typedef enum
{
	TICKER_FORECAST_PRICE = 0,
	TICKER_FORECAST_DIVIDENDS,
	TICKER_FORECAST_EPS,
	TICKER_FORECAST_REVENUE,
	TICKER_FORECAST_PE
} TickerForecastMetric;

GType
ticker_forecast_metric_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FORECAST_METRIC (ticker_forecast_metric_get_type())

gchar *
ticker_forecast_query(
	TickerForecastMetric   metric,
	const gchar           *symbol,
	guint                  horizon,
	const gchar           *method,
	GError               **error
);

gboolean
ticker_forecast_parse_interval(
	const gchar  *text,
	gdouble      *interval,
	GError      **error
);

gchar *
ticker_forecast_query_with_interval(
	TickerForecastMetric   metric,
	const gchar           *symbol,
	guint                  horizon,
	const gchar           *method,
	gdouble                interval,
	GError               **error
);

void
ticker_forecast_async(
	TickerContext        *context,
	TickerForecastMetric  metric,
	const gchar          *symbol,
	guint                 horizon,
	const gchar          *method,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
);

LqlTable *
ticker_forecast_finish(
	TickerContext  *context,
	GAsyncResult   *result,
	GError        **error
);

G_END_DECLS

#endif /* TICKER_FORECAST_H */
