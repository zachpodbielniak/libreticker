/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-option-pricing.c - option values, greeks, implied and historical
 * volatility (see ticker-option-pricing.h).
 *
 * European: closed-form Black-Scholes-Merton. American: a CRR binomial
 * tree whose delta, gamma and theta come from the tree's first nodes, and
 * whose vega and rho come from repricing with the volatility or the rate
 * moved half a point either way.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

/* steps of the binomial tree: within a cent of the limit for listed options */
#define TREE_STEPS (500)

/* the volatility search's bounds and precision */
#define IV_LOW     (1e-4)
#define IV_HIGH    (5.0)
#define IV_EPSILON (1e-7)

G_DEFINE_BOXED_TYPE(TickerOptionGreeks, ticker_option_greeks, ticker_option_greeks_copy, ticker_option_greeks_free)

/**
 * ticker_option_greeks_copy:
 * @self: greeks
 *
 * Returns: (transfer full): a copy
 */
TickerOptionGreeks *
ticker_option_greeks_copy(
	const TickerOptionGreeks *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return g_memdup2(self, sizeof(*self));
}

/**
 * ticker_option_greeks_free:
 * @self: greeks
 *
 * Frees them.
 */
void
ticker_option_greeks_free(
	TickerOptionGreeks *self
){
	g_free(self);
}

/* the standard normal density and distribution */
static gdouble
normal_pdf(
	gdouble x
){
	return exp(-0.5 * x * x) / sqrt(2.0 * G_PI);
}

static gdouble
normal_cdf(
	gdouble x
){
	return 0.5 * erfc(-x / G_SQRT2);
}

/* at or after expiration: what exercise gives, delta of the money */
static void
at_expiration(
	TickerOptionRight   right,
	gdouble             spot,
	gdouble             strike,
	TickerOptionGreeks *greeks
){
	gdouble payoff = right == TICKER_OPTION_CALL ? spot - strike : strike - spot;

	greeks->price = MAX(payoff, 0.0);
	greeks->delta = payoff > 0 ? (right == TICKER_OPTION_CALL ? 1.0 : -1.0) : 0.0;
	greeks->gamma = 0.0;
	greeks->theta = 0.0;
	greeks->vega = 0.0;
	greeks->rho = 0.0;
}

/* Black-Scholes-Merton, per year for theta and per unit for vega and rho */
static void
black_scholes(
	TickerOptionRight   right,
	gdouble             s,
	gdouble             k,
	gdouble             t,
	gdouble             r,
	gdouble             q,
	gdouble             sigma,
	TickerOptionGreeks *g
){
	gdouble root_t = sqrt(t);
	gdouble d1 = (log(s / k) + (r - q + 0.5 * sigma * sigma) * t) / (sigma * root_t);
	gdouble d2 = d1 - sigma * root_t;
	gdouble carry = exp(-q * t);
	gdouble discount = exp(-r * t);
	gdouble density = normal_pdf(d1);

	g->gamma = carry * density / (s * sigma * root_t);
	g->vega = s * carry * density * root_t;
	if (right == TICKER_OPTION_CALL) {
		g->price = s * carry * normal_cdf(d1) - k * discount * normal_cdf(d2);
		g->delta = carry * normal_cdf(d1);
		g->theta = -s * carry * density * sigma / (2.0 * root_t) - r * k * discount * normal_cdf(d2) +
			q * s * carry * normal_cdf(d1);
		g->rho = k * t * discount * normal_cdf(d2);
	} else {
		g->price = k * discount * normal_cdf(-d2) - s * carry * normal_cdf(-d1);
		g->delta = carry * (normal_cdf(d1) - 1.0);
		g->theta = -s * carry * density * sigma / (2.0 * root_t) + r * k * discount * normal_cdf(-d2) -
			q * s * carry * normal_cdf(-d1);
		g->rho = -k * t * discount * normal_cdf(-d2);
	}
}

/*
 * binomial:
 * An American option on a CRR tree. Fills price, delta, gamma and theta
 * (per year); FALSE when the tree is not arbitrage-free for these inputs
 * (a carry so large that p leaves (0, 1)).
 */
static gboolean
binomial(
	TickerOptionRight   right,
	gdouble             s,
	gdouble             k,
	gdouble             t,
	gdouble             r,
	gdouble             q,
	gdouble             sigma,
	TickerOptionGreeks *g
){
	gint n = TREE_STEPS;
	gdouble dt = t / n;
	gdouble u = exp(sigma * sqrt(dt));
	gdouble d = 1.0 / u;
	gdouble p = (exp((r - q) * dt) - d) / (u - d);
	gdouble discount = exp(-r * dt);
	gdouble sign = right == TICKER_OPTION_CALL ? 1.0 : -1.0;
	g_autofree gdouble *values = NULL;
	gdouble step1[2] = { 0, 0 };
	gdouble step2[3] = { 0, 0, 0 };
	gint i;
	gint j;

	if (!(p > 0.0 && p < 1.0))
		return FALSE;

	/* the payoffs at expiration: node j has j up-moves */
	values = g_new(gdouble, n + 1);
	for (j = 0; j <= n; j++)
		values[j] = MAX(sign * (s * pow(u, 2 * j - n) - k), 0.0);

	/* back through the tree, exercising early where that is worth more */
	for (i = n - 1; i >= 0; i--) {
		for (j = 0; j <= i; j++) {
			gdouble held = discount * (p * values[j + 1] + (1.0 - p) * values[j]);
			gdouble exercised = sign * (s * pow(u, 2 * j - i) - k);

			values[j] = MAX(held, exercised);
		}
		if (i == 2)
			memcpy(step2, values, sizeof(step2));
		if (i == 1)
			memcpy(step1, values, sizeof(step1));
	}
	g->price = values[0];

	/* the greeks the first nodes give */
	g->delta = (step1[1] - step1[0]) / (s * u - s * d);
	{
		gdouble up = (step2[2] - step2[1]) / (s * u * u - s);
		gdouble down = (step2[1] - step2[0]) / (s - s * d * d);

		g->gamma = (up - down) / (0.5 * (s * u * u - s * d * d));
	}
	g->theta = (step2[1] - g->price) / (2.0 * dt);
	return TRUE;
}

/* checks the inputs every model needs */
static gboolean
check_inputs(
	gdouble   spot,
	gdouble   strike,
	gdouble   years,
	gdouble   rate,
	gdouble   dividend_yield,
	GError  **error
){
	if (!(spot > 0.0) || !(strike > 0.0) || !isfinite(spot) || !isfinite(strike)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"the underlying's price and the strike must be above 0");
		return FALSE;
	}
	if (!isfinite(years) || !isfinite(rate) || !isfinite(dividend_yield) || fabs(rate) > 1.0 ||
	    dividend_yield < 0.0 || dividend_yield > 1.0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"the rate and the dividend yield are fractions a year (0.04 for 4%)");
		return FALSE;
	}
	return TRUE;
}

/* the value alone, for the searches and the bumps */
static gboolean
value_of(
	TickerOptionRight  right,
	TickerOptionStyle  style,
	gdouble            s,
	gdouble            k,
	gdouble            t,
	gdouble            r,
	gdouble            q,
	gdouble            sigma,
	gdouble           *value
){
	TickerOptionGreeks g;

	if (style == TICKER_OPTION_EUROPEAN)
		black_scholes(right, s, k, t, r, q, sigma, &g);
	else if (!binomial(right, s, k, t, r, q, sigma, &g))
		return FALSE;
	*value = g.price;
	return TRUE;
}

/**
 * ticker_option_model_value:
 * @right: call or put
 * @style: American (a binomial tree) or European (Black-Scholes-Merton)
 * @spot: the underlying's price
 * @strike: the strike
 * @years: time to expiration in years (0 or less: at expiration)
 * @rate: the risk-free rate, a fraction a year
 * @dividend_yield: the underlying's continuous dividend yield, a fraction
 * @volatility: the underlying's volatility, a fraction a year (above 0)
 * @greeks: (out caller-allocates): the value and greeks
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Returns: whether the inputs could be valued
 */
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
){
	TickerOptionGreeks g = { 0, 0, 0, 0, 0, 0 };

	g_return_val_if_fail(greeks != NULL, FALSE);

	if (!check_inputs(spot, strike, years, rate, dividend_yield, error))
		return FALSE;
	if (years <= 0.0) {
		at_expiration(right, spot, strike, greeks);
		return TRUE;
	}
	if (!(volatility > 0.0) || volatility > IV_HIGH || !isfinite(volatility)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"the volatility is a fraction a year above 0 and at most %.0f (0.25 for 25%%)", IV_HIGH);
		return FALSE;
	}

	if (style == TICKER_OPTION_EUROPEAN) {
		black_scholes(right, spot, strike, years, rate, dividend_yield, volatility, &g);
	} else {
		gdouble up;
		gdouble down;
		gdouble h = 0.005;

		if (!binomial(right, spot, strike, years, rate, dividend_yield, volatility, &g)) {
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"the rate and dividend yield are too far apart for the binomial tree at this volatility");
			return FALSE;
		}
		/* vega and rho: half a point either way */
		if (value_of(right, style, spot, strike, years, rate, dividend_yield, volatility + h, &up) &&
		    value_of(right, style, spot, strike, years, rate, dividend_yield, MAX(volatility - h, IV_LOW), &down))
			g.vega = (up - down) / (volatility + h - MAX(volatility - h, IV_LOW));
		if (value_of(right, style, spot, strike, years, rate + h, dividend_yield, volatility, &up) &&
		    value_of(right, style, spot, strike, years, rate - h, dividend_yield, volatility, &down))
			g.rho = (up - down) / (2.0 * h);
	}

	/* a broker's units: theta a day, vega and rho a point */
	g.theta /= 365.0;
	g.vega /= 100.0;
	g.rho /= 100.0;
	*greeks = g;
	return TRUE;
}

/**
 * ticker_option_implied_volatility:
 * @right: call or put
 * @style: American or European
 * @premium: the option's market price per share of the underlying
 * @spot: the underlying's price
 * @strike: the strike
 * @years: time to expiration in years (above 0)
 * @rate: the risk-free rate, a fraction a year
 * @dividend_yield: the underlying's dividend yield, a fraction
 * @volatility: (out): the volatility at which the model gives @premium
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Fails when no volatility between 0.01% and 500% gives @premium: a
 * premium under what the option is worth at the lowest volatility (below
 * intrinsic value, say) or above what any volatility gives.
 *
 * Returns: whether one was found
 */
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
){
	gdouble low;
	gdouble high = IV_HIGH;
	gdouble at_low;
	gdouble at_high;
	guint i;

	g_return_val_if_fail(volatility != NULL, FALSE);

	if (!check_inputs(spot, strike, years, rate, dividend_yield, error))
		return FALSE;
	if (!(years > 0.0) || !(premium > 0.0) || !isfinite(premium)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"an implied volatility needs a premium above 0 and time left to expiration");
		return FALSE;
	}
	/* the tree needs sigma * sqrt(dt) above |r - q| * dt to stay arbitrage-free */
	low = style == TICKER_OPTION_AMERICAN ?
		MAX(IV_LOW, 1.5 * fabs(rate - dividend_yield) * sqrt(years / TREE_STEPS)) : IV_LOW;
	if (!value_of(right, style, spot, strike, years, rate, dividend_yield, low, &at_low) ||
	    !value_of(right, style, spot, strike, years, rate, dividend_yield, high, &at_high)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"the rate and dividend yield are too far apart for the binomial tree");
		return FALSE;
	}
	if (premium < at_low - 1e-9 || premium > at_high + 1e-9) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"no volatility gives a premium of %.4f: the model gives %.4f to %.4f (is it below intrinsic value?)",
			premium, at_low, at_high);
		return FALSE;
	}

	/* the value rises with volatility: bisect */
	for (i = 0; i < 200 && high - low > IV_EPSILON; i++) {
		gdouble middle = 0.5 * (low + high);
		gdouble value;

		if (!value_of(right, style, spot, strike, years, rate, dividend_yield, middle, &value))
			break;
		if (value < premium)
			low = middle;
		else
			high = middle;
	}
	*volatility = 0.5 * (low + high);
	return TRUE;
}

/**
 * ticker_historical_volatility:
 * @series: daily bars, oldest first
 * @days: how many of the latest daily returns to use (252 for a year)
 *
 * The annualized standard deviation of daily log returns of the adjusted
 * close (the close where there is none), over the last @days returns,
 * scaled by the square root of 252 trading days.
 *
 * Returns: the volatility as a fraction, or NaN with fewer than two returns
 */
gdouble
ticker_historical_volatility(
	TickerBarSeries *series,
	guint            days
){
	g_autoptr(GArray) returns = g_array_new(FALSE, FALSE, sizeof(gdouble));
	gdouble previous = NAN;
	gdouble mean = 0.0;
	gdouble sum = 0.0;
	guint first;
	guint n;
	guint i;

	g_return_val_if_fail(series != NULL, NAN);

	n = ticker_bar_series_get_n_bars(series);
	first = n > days + 1 ? n - days - 1 : 0;
	for (i = first; i < n; i++) {
		const TickerBar *bar = ticker_bar_series_get_bar(series, i);
		gdouble close = ticker_decimal_to_double(ticker_decimal_is_zero(&bar->adj_close) ? &bar->close :
			&bar->adj_close);

		if (close > 0.0 && previous > 0.0) {
			gdouble r = log(close / previous);

			g_array_append_val(returns, r);
		}
		previous = close;
	}
	if (returns->len < 2)
		return NAN;
	for (i = 0; i < returns->len; i++)
		mean += g_array_index(returns, gdouble, i);
	mean /= returns->len;
	for (i = 0; i < returns->len; i++) {
		gdouble d = g_array_index(returns, gdouble, i) - mean;

		sum += d * d;
	}
	return sqrt(sum / (returns->len - 1)) * sqrt(252.0);
}
