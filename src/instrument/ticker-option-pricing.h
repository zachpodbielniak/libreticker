/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-option-pricing.h - what an option is worth under a model, its
 * greeks, the volatility a market price implies, and the historical
 * volatility of a price series.
 *
 * Model values are estimates, so they are doubles, not exact decimals:
 * European options use Black-Scholes-Merton with a continuous dividend
 * yield; American options a 500-step Cox-Ross-Rubinstein binomial tree
 * (which values early exercise: a deep put, a call before a dividend).
 *
 * Units: volatility, rates and yields are fractions per year (0.2 is
 * 20%); time is in years; theta is per calendar day, vega per one point
 * of volatility, rho per one point of the rate -- what a broker shows.
 */

#ifndef TICKER_OPTION_PRICING_H
#define TICKER_OPTION_PRICING_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "ticker-derivatives.h"
#include "../market/ticker-market.h"

G_BEGIN_DECLS

/**
 * TickerOptionGreeks:
 * @price: the model value per share of the underlying
 * @delta: the change in value per 1.00 move of the underlying
 * @gamma: the change in delta per 1.00 move of the underlying
 * @theta: the change in value per calendar day that passes
 * @vega: the change in value per 1 point of volatility
 * @rho: the change in value per 1 point of the interest rate
 *
 * A model's value of an option and its sensitivities.
 */
typedef struct
{
	gdouble price;
	gdouble delta;
	gdouble gamma;
	gdouble theta;
	gdouble vega;
	gdouble rho;
} TickerOptionGreeks;

GType
ticker_option_greeks_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_OPTION_GREEKS (ticker_option_greeks_get_type())

TickerOptionGreeks *
ticker_option_greeks_copy(
	const TickerOptionGreeks *self
);

void
ticker_option_greeks_free(
	TickerOptionGreeks *self
);

gboolean
ticker_option_model_value(
	TickerOptionRight    right,
	TickerOptionStyle    style,
	gdouble              spot,
	gdouble              strike,
	gdouble              years,
	gdouble              rate,
	gdouble              dividend_yield,
	gdouble              volatility,
	TickerOptionGreeks  *greeks,
	GError             **error
);

gboolean
ticker_option_implied_volatility(
	TickerOptionRight   right,
	TickerOptionStyle   style,
	gdouble             premium,
	gdouble             spot,
	gdouble             strike,
	gdouble             years,
	gdouble             rate,
	gdouble             dividend_yield,
	gdouble            *volatility,
	GError            **error
);

gdouble
ticker_historical_volatility(
	TickerBarSeries *series,
	guint            days
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerOptionGreeks, ticker_option_greeks_free)

G_END_DECLS

#endif /* TICKER_OPTION_PRICING_H */
