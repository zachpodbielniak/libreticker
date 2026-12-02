/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-derivatives.c - options and futures: symbols in every accepted
 * form and the malformed ones, terms, intrinsic values, the futures
 * catalog and contract months, multipliers in valuations, the pricing
 * models against textbook values and their own identities, implied and
 * historical volatility, and the option and future commands.
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

static TickerDecimal
dec(
	const gchar *text
){
	TickerDecimal value;

	g_assert_true(ticker_decimal_parse(text, &value, NULL));
	return value;
}

static void
assert_decimal(
	const TickerDecimal *value,
	const gchar         *text
){
	TickerDecimal expected = dec(text);
	g_autofree gchar *shown = ticker_decimal_to_string(value);

	if (!ticker_decimal_equal(value, &expected))
		g_error("expected %s, got %s", text, shown);
}

static TickerDay
day(
	const gchar *iso
){
	TickerDay value = ticker_day_parse(iso, NULL);

	g_assert_cmpint(value, !=, TICKER_DAY_NONE);
	return value;
}

/* ---------------------------------------------------------------------------
 * Option symbols and terms
 * ------------------------------------------------------------------------- */

static void
test_option_symbols(
	void
){
	struct
	{
		const gchar *given;
		const gchar *occ;
	} good[] = {
		{ "KO261218C00070000", "KO261218C00070000" },
		{ "KO    261218C00070000", "KO261218C00070000" },
		{ " -KO261218C70", "KO261218C00070000" },
		{ "-o270115p52.5", "O270115P00052500" },
		{ "BRKB270115C500", "BRKB270115C00500000" },
		{ "KO1261218P00065000", "KO1261218P00065000" },
		{ "SPXW261218P05000000", "SPXW261218P05000000" },
	};
	const gchar *bad[] = {
		"KO", "", "KO261218X00070000", "KO261340C00070000", "KO260230C00070000", "KO261218C00000000",
		"KO261218C0", "TOOLONGROOT261218C00070000", "1KO261218C00070000", "KO261218C70.1234", NULL
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(good); i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *occ = ticker_option_normalize_symbol(good[i].given, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(occ, ==, good[i].occ);
		g_assert_true(ticker_option_symbol_is_valid(good[i].given));
		g_assert_true(ticker_symbol_is_valid(occ));
	}
	for (i = 0; bad[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *occ = ticker_option_normalize_symbol(bad[i], &error);

		if (occ != NULL)
			g_error("'%s' read as %s", bad[i], occ);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_assert_false(ticker_option_symbol_is_valid(bad[i]));
	}
	g_assert_false(ticker_option_symbol_is_valid(NULL));
}

static void
test_option_terms(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerOption) call = NULL;
	g_autoptr(TickerOption) put = NULL;
	g_autoptr(TickerInstrument) generic = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *underlying = NULL;
	TickerDecimal strike = dec("70");
	TickerDecimal value;
	TickerDecimal multiplier;

	call = ticker_option_new("ko", day("2026-12-18"), TICKER_OPTION_CALL, &strike, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_instrument_get_symbol(TICKER_INSTRUMENT(call)), ==, "KO261218C00070000");
	g_assert_cmpint(ticker_instrument_get_kind(TICKER_INSTRUMENT(call)), ==, TICKER_INSTRUMENT_KIND_OPTION);
	g_assert_cmpstr(ticker_option_get_underlying(call), ==, "KO");
	g_assert_cmpint(ticker_option_get_expiration(call), ==, day("2026-12-18"));
	g_assert_cmpint(ticker_option_get_right(call), ==, TICKER_OPTION_CALL);
	g_assert_cmpint(ticker_option_get_style(call), ==, TICKER_OPTION_AMERICAN);
	ticker_option_set_style(call, TICKER_OPTION_EUROPEAN);
	g_assert_cmpint(ticker_option_get_style(call), ==, TICKER_OPTION_EUROPEAN);
	g_assert_cmpint(ticker_option_days_to_expiration(call, day("2026-12-02")), ==, 16);
	g_assert_cmpint(ticker_option_days_to_expiration(call, day("2026-12-20")), ==, -2);
	name = ticker_instrument_get_display_name(TICKER_INSTRUMENT(call));
	g_assert_cmpstr(name, ==, "KO 2026-12-18 70 call");
	underlying = ticker_instrument_dup_underlying_symbol(TICKER_INSTRUMENT(call));
	g_assert_cmpstr(underlying, ==, "KO");
	ticker_instrument_get_multiplier(TICKER_INSTRUMENT(call), &multiplier);
	assert_decimal(&multiplier, "100");

	/* intrinsic value: never below zero */
	strike = dec("72.5");
	g_assert_true(ticker_option_intrinsic_value(call, &strike, &value));
	assert_decimal(&value, "2.5");
	strike = dec("60");
	g_assert_true(ticker_option_intrinsic_value(call, &strike, &value));
	assert_decimal(&value, "0");
	put = ticker_option_new_from_symbol("-KO261218P65", &error);
	g_assert_no_error(error);
	g_assert_true(ticker_option_intrinsic_value(put, &strike, &value));
	assert_decimal(&value, "5");

	/* a position: 2 contracts at 1.25 are 250 */
	strike = dec("2");
	value = dec("1.25");
	g_assert_true(ticker_instrument_value_position(TICKER_INSTRUMENT(put), &strike, &value, &multiplier, NULL));
	assert_decimal(&multiplier, "250");

	/* the kind registry makes one from a symbol too */
	generic = ticker_instrument_new(TICKER_INSTRUMENT_KIND_OPTION, "O270115P00052500", &error);
	g_assert_no_error(error);
	g_assert_true(TICKER_IS_OPTION(generic));
	g_assert_cmpstr(ticker_option_get_underlying(TICKER_OPTION(generic)), ==, "O");
	ticker_option_get_strike(TICKER_OPTION(generic), &value);
	assert_decimal(&value, "52.5");

	/* terms that make no symbol */
	strike = dec("70.0001");
	g_assert_null(ticker_option_new("KO", day("2026-12-18"), TICKER_OPTION_CALL, &strike, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	strike = dec("0");
	g_assert_null(ticker_option_new("KO", day("2026-12-18"), TICKER_OPTION_CALL, &strike, &error));
	g_clear_error(&error);
	strike = dec("70");
	g_assert_null(ticker_option_new("KO", day("2126-12-18"), TICKER_OPTION_CALL, &strike, &error));
	g_clear_error(&error);
	g_assert_null(ticker_option_new("TOOLONGX", day("2026-12-18"), TICKER_OPTION_CALL, &strike, &error));
	g_clear_error(&error);
	g_assert_null(ticker_option_new_from_symbol("KO", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
}

/* ---------------------------------------------------------------------------
 * Futures
 * ------------------------------------------------------------------------- */

static void
test_futures(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerFuture) es = NULL;
	g_autoptr(TickerFuture) cl = NULL;
	g_autoptr(TickerFuture) march = NULL;
	g_autofree gchar *name = NULL;
	TickerDecimal price = dec("6050.25");
	TickerDecimal notional;
	TickerDecimal multiplier;
	gint year;
	gint month;

	es = ticker_future_new_from_symbol("/esz2026", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_instrument_get_symbol(TICKER_INSTRUMENT(es)), ==, "/ESZ26");
	g_assert_cmpint(ticker_instrument_get_kind(TICKER_INSTRUMENT(es)), ==, TICKER_INSTRUMENT_KIND_FUTURE);
	g_assert_cmpstr(ticker_future_get_root(es), ==, "ES");
	g_assert_cmpstr(ticker_instrument_get_name(TICKER_INSTRUMENT(es)), ==, "E-mini S&P 500");
	g_assert_cmpstr(ticker_instrument_get_exchange(TICKER_INSTRUMENT(es)), ==, "CME");
	ticker_future_get_contract_month(es, &year, &month);
	g_assert_cmpint(year, ==, 2026);
	g_assert_cmpint(month, ==, 12);
	/* the third Friday: 2026-12-18 (December 1 is a Tuesday) */
	g_assert_cmpint(ticker_future_get_last_trade_day(es), ==, day("2026-12-18"));
	g_assert_true(ticker_future_notional(es, &price, &notional, NULL));
	assert_decimal(&notional, "302512.5");
	name = ticker_instrument_get_display_name(TICKER_INSTRUMENT(es));
	g_assert_cmpstr(name, ==, "/ESZ26 - E-mini S&P 500, December 2026");

	/* a month starting on a Friday, and a contract without an expiry rule */
	march = ticker_future_new("ES", 2030, 3, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_instrument_get_symbol(TICKER_INSTRUMENT(march)), ==, "/ESH30");
	g_assert_cmpint(ticker_future_get_last_trade_day(march), ==, day("2030-03-15"));
	cl = ticker_future_new_from_symbol("/CLF27", &error);
	g_assert_no_error(error);
	g_assert_cmpint(ticker_future_get_last_trade_day(cl), ==, TICKER_DAY_NONE);
	ticker_instrument_get_multiplier(TICKER_INSTRUMENT(cl), &multiplier);
	assert_decimal(&multiplier, "1000");

	/* roots that end in a month letter, digits in a root */
	g_assert_true(ticker_future_symbol_is_valid("/NQH27"));
	g_assert_true(ticker_future_symbol_is_valid("/ZNM26"));
	g_assert_true(ticker_future_symbol_is_valid("/6EU26"));
	g_assert_true(ticker_future_symbol_is_valid("/MESZ26"));

	/* not futures symbols */
	g_assert_false(ticker_future_symbol_is_valid("ESZ26"));       /* no '/' */
	g_assert_false(ticker_future_symbol_is_valid("/ESA26"));      /* no month A */
	g_assert_false(ticker_future_symbol_is_valid("/ESZ6"));
	g_assert_false(ticker_future_symbol_is_valid(NULL));
	g_assert_null(ticker_future_new_from_symbol("/QQZ26", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(ticker_future_new("ES", 2026, 13, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_future_new("ZZ", 2026, 12, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

static void
test_future_catalog(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) specs = NULL;
	g_autoptr(TickerFutureSpec) btc = NULL;
	g_autoptr(TickerFutureSpec) clash = NULL;
	g_autoptr(TickerFutureSpec) bad = NULL;
	g_autoptr(TickerFuture) future = NULL;
	const TickerFutureSpec *es;
	TickerDecimal five = dec("5");
	TickerDecimal tick = dec("5");
	guint i;

	es = ticker_future_spec_lookup("es");
	g_assert_nonnull(es);
	assert_decimal(&es->multiplier, "50");
	assert_decimal(&es->tick_size, "0.25");
	g_assert_cmpint(es->expiry, ==, TICKER_FUTURE_EXPIRY_THIRD_FRIDAY);
	assert_decimal(&ticker_future_spec_lookup("ZN")->tick_size, "0.015625");
	g_assert_null(ticker_future_spec_lookup("NOPE"));
	g_assert_null(ticker_future_spec_lookup(NULL));

	/* a contract added: usable at once, listed in order */
	btc = ticker_future_spec_new("MBT", "Micro Bitcoin", "CME", "USD", &five, &tick, TICKER_FUTURE_EXPIRY_UNKNOWN);
	g_assert_true(ticker_future_spec_register(btc, &error));
	g_assert_no_error(error);
	future = ticker_future_new_from_symbol("/MBTF27", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_future_get_spec(future)->name, ==, "Micro Bitcoin");
	specs = ticker_future_spec_list();
	g_assert_cmpuint(specs->len, >=, 22);
	for (i = 1; i < specs->len; i++)
		g_assert_cmpint(g_strcmp0(((TickerFutureSpec *)g_ptr_array_index(specs, i - 1))->root,
			((TickerFutureSpec *)g_ptr_array_index(specs, i))->root), <, 0);

	/* a root taken, or a spec that makes no sense */
	clash = ticker_future_spec_new("ES", "Mine", "X", "USD", &five, &tick, TICKER_FUTURE_EXPIRY_UNKNOWN);
	g_assert_false(ticker_future_spec_register(clash, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	tick = dec("0");
	bad = ticker_future_spec_new("ABCD", "Too long", "X", "USD", &five, &tick, TICKER_FUTURE_EXPIRY_UNKNOWN);
	g_assert_false(ticker_future_spec_register(bad, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
}

/* ---------------------------------------------------------------------------
 * Multipliers in valuations
 * ------------------------------------------------------------------------- */

static void
test_multipliers(
	void
){
	TickerDecimal multiplier;
	TickerDecimal value;
	TickerDecimal quantity = dec("2");
	TickerDecimal price = dec("1.25");
	g_autoptr(GPtrArray) list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_transaction_unref);
	g_autoptr(TickerLedgerState) state = NULL;
	TickerTransaction *t;

	g_assert_false(ticker_symbol_get_multiplier("KO", &multiplier));
	assert_decimal(&multiplier, "1");
	g_assert_true(ticker_symbol_get_multiplier("KO261218C00070000", &multiplier));
	assert_decimal(&multiplier, "100");
	g_assert_true(ticker_symbol_get_multiplier("/ESZ26", &multiplier));
	assert_decimal(&multiplier, "50");
	g_assert_false(ticker_symbol_get_multiplier("/NOPEZ26", &multiplier));
	g_assert_false(ticker_symbol_get_multiplier(NULL, &multiplier));

	g_assert_true(ticker_symbol_value("KO", &quantity, &price, &value, NULL));
	assert_decimal(&value, "2.5");
	g_assert_true(ticker_symbol_value("KO261218C00070000", &quantity, &price, &value, NULL));
	assert_decimal(&value, "250");

	/* a purchase recorded by price alone: its cost counts the multiplier */
	t = ticker_transaction_new(TICKER_TRANSACTION_KIND_BUY, day("2026-11-02"));
	ticker_transaction_set_symbol(t, "KO261218C00070000");
	t->quantity = quantity;
	t->price = price;
	g_ptr_array_add(list, t);
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "KO261218C00070000")->cost, "250");
}

/* ---------------------------------------------------------------------------
 * Pricing
 * ------------------------------------------------------------------------- */

static TickerOptionGreeks
value_of(
	TickerOptionRight right,
	TickerOptionStyle style,
	gdouble           s,
	gdouble           k,
	gdouble           t,
	gdouble           r,
	gdouble           q,
	gdouble           sigma
){
	g_autoptr(GError) error = NULL;
	TickerOptionGreeks g;

	g_assert_true(ticker_option_model_value(right, style, s, k, t, r, q, sigma, &g, &error));
	g_assert_no_error(error);
	return g;
}

static void
test_black_scholes(
	void
){
	TickerOptionGreeks call;
	TickerOptionGreeks put;

	/* Hull's example: S 42, K 40, r 10%, sigma 20%, half a year: 4.76 and 0.81 */
	call = value_of(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 0.10, 0, 0.20);
	put = value_of(TICKER_OPTION_PUT, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 0.10, 0, 0.20);
	g_assert_cmpfloat_with_epsilon(call.price, 4.7594, 1e-3);
	g_assert_cmpfloat_with_epsilon(put.price, 0.8086, 1e-3);
	g_assert_cmpfloat_with_epsilon(call.delta, 0.7791, 1e-3);
	g_assert_cmpfloat_with_epsilon(put.delta, call.delta - 1.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(call.gamma, put.gamma, 1e-12);
	g_assert_cmpfloat_with_epsilon(call.vega, put.vega, 1e-12);
	g_assert_cmpfloat(call.theta, <, 0);
	g_assert_cmpfloat(call.rho, >, 0);
	g_assert_cmpfloat(put.rho, <, 0);

	/* put-call parity with a dividend yield: C - P = S e^-qT - K e^-rT */
	call = value_of(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 70.2, 70, 0.25, 0.04, 0.03, 0.18);
	put = value_of(TICKER_OPTION_PUT, TICKER_OPTION_EUROPEAN, 70.2, 70, 0.25, 0.04, 0.03, 0.18);
	g_assert_cmpfloat_with_epsilon(call.price - put.price, 70.2 * exp(-0.03 * 0.25) - 70 * exp(-0.04 * 0.25), 1e-9);

	/* at expiration: what exercise gives */
	call = value_of(TICKER_OPTION_CALL, TICKER_OPTION_AMERICAN, 75, 70, 0, 0.04, 0, 0.2);
	g_assert_cmpfloat(call.price, ==, 5.0);
	g_assert_cmpfloat(call.delta, ==, 1.0);
	put = value_of(TICKER_OPTION_PUT, TICKER_OPTION_EUROPEAN, 75, 70, -0.1, 0.04, 0, 0.2);
	g_assert_cmpfloat(put.price, ==, 0.0);
	g_assert_cmpfloat(put.delta, ==, 0.0);
}

static void
test_binomial(
	void
){
	TickerOptionGreeks american;
	TickerOptionGreeks european;

	/* a call on a stock without dividends is never exercised early: the tree meets Black-Scholes */
	american = value_of(TICKER_OPTION_CALL, TICKER_OPTION_AMERICAN, 42, 40, 0.5, 0.10, 0, 0.20);
	european = value_of(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 0.10, 0, 0.20);
	g_assert_cmpfloat_with_epsilon(american.price, european.price, 0.01);
	g_assert_cmpfloat_with_epsilon(american.delta, european.delta, 0.01);
	g_assert_cmpfloat_with_epsilon(american.gamma, european.gamma, 0.01);
	g_assert_cmpfloat_with_epsilon(american.theta, european.theta, 0.002);
	g_assert_cmpfloat_with_epsilon(american.vega, european.vega, 0.005);
	g_assert_cmpfloat_with_epsilon(american.rho, european.rho, 0.005);

	/* a deep put is worth more when it can be exercised now: never below intrinsic */
	american = value_of(TICKER_OPTION_PUT, TICKER_OPTION_AMERICAN, 30, 50, 1.0, 0.08, 0, 0.20);
	european = value_of(TICKER_OPTION_PUT, TICKER_OPTION_EUROPEAN, 30, 50, 1.0, 0.08, 0, 0.20);
	g_assert_cmpfloat(american.price, >=, 20.0 - 1e-9);
	g_assert_cmpfloat(european.price, <, 20.0);
	g_assert_cmpfloat(american.price, >, european.price);
}

static void
test_pricing_errors(
	void
){
	TickerOptionGreeks g;
	g_autoptr(GError) error = NULL;
	gdouble volatility;

	g_assert_false(ticker_option_model_value(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 0, 40, 0.5, 0.1, 0, 0.2, &g,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_option_model_value(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 0.1, 0, 0, &g,
		&error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_option_model_value(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 4.0, 0, 0.2, &g,
		&error));
	g_clear_error(&error);
	g_assert_false(ticker_option_model_value(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 42, 40, 0.5, 0.1, 0, NAN, &g,
		&error));
	g_clear_error(&error);
	g_assert_false(ticker_option_implied_volatility(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 1, 42, 40, 0, 0.1, 0,
		&volatility, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
}

static void
test_implied(
	void
){
	TickerOptionStyle styles[] = { TICKER_OPTION_EUROPEAN, TICKER_OPTION_AMERICAN };
	g_autoptr(GError) error = NULL;
	gdouble volatility = 0;
	guint i;

	/* round trips, both models, both rights */
	for (i = 0; i < G_N_ELEMENTS(styles); i++) {
		TickerOptionGreeks call = value_of(TICKER_OPTION_CALL, styles[i], 70.2, 70, 0.3, 0.04, 0.029, 0.31);
		TickerOptionGreeks put = value_of(TICKER_OPTION_PUT, styles[i], 70.2, 75, 0.3, 0.04, 0.029, 0.22);

		g_assert_true(ticker_option_implied_volatility(TICKER_OPTION_CALL, styles[i], call.price, 70.2, 70, 0.3, 0.04,
			0.029, &volatility, &error));
		g_assert_no_error(error);
		g_assert_cmpfloat_with_epsilon(volatility, 0.31, 1e-4);
		g_assert_true(ticker_option_implied_volatility(TICKER_OPTION_PUT, styles[i], put.price, 70.2, 75, 0.3, 0.04,
			0.029, &volatility, &error));
		g_assert_cmpfloat_with_epsilon(volatility, 0.22, 1e-4);
	}

	/* below intrinsic, above any volatility */
	g_assert_false(ticker_option_implied_volatility(TICKER_OPTION_CALL, TICKER_OPTION_AMERICAN, 4.0, 80, 70, 0.3, 0.04,
		0, &volatility, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_nonnull(strstr(error->message, "below intrinsic"));
	g_clear_error(&error);
	g_assert_false(ticker_option_implied_volatility(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 80, 80, 70, 0.3, 0.04,
		0, &volatility, &error));
	g_clear_error(&error);
}

static void
test_historical_volatility(
	void
){
	g_autoptr(TickerBarSeries) series = ticker_bar_series_new("X", "USD", TICKER_BAR_INTERVAL_DAY);
	g_autoptr(TickerBarSeries) short_series = ticker_bar_series_new("Y", "USD", TICKER_BAR_INTERVAL_DAY);
	gdouble price = 100.0;
	gdouble volatility;
	guint i;

	/* returns of exactly +1% and -1% in log terms, alternating */
	for (i = 0; i < 301; i++) {
		TickerBar bar;

		memset(&bar, 0, sizeof(bar));
		bar.day = day("2025-01-01") + i;
		ticker_decimal_from_double(price, &bar.close, NULL);
		ticker_bar_series_add(series, &bar);
		price *= exp(i % 2 == 0 ? 0.01 : -0.01);
	}
	volatility = ticker_historical_volatility(series, 252);
	/* the sample deviation of 252 alternating +-1% returns, a year's worth */
	g_assert_cmpfloat_with_epsilon(volatility, 0.01 * sqrt(252.0 / 251.0) * sqrt(252.0), 2e-4);

	/* one bar: no return; two: one return, still no deviation */
	{
		TickerBar bar;

		memset(&bar, 0, sizeof(bar));
		bar.day = day("2025-01-01");
		bar.close = dec("10");
		ticker_bar_series_add(short_series, &bar);
		g_assert_true(isnan(ticker_historical_volatility(short_series, 252)));
		bar.day++;
		bar.close = dec("11");
		ticker_bar_series_add(short_series, &bar);
		g_assert_true(isnan(ticker_historical_volatility(short_series, 252)));
	}
}

/* ---------------------------------------------------------------------------
 * The commands
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerContext *context;
} Fixture;

static void
fixture_setup(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerConfig) config = ticker_config_new();

	(void)data;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
}

static void
fixture_teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&fixture->context);
}

static TickerCommandResult *
run_line(
	Fixture      *fixture,
	const gchar  *line,
	GError      **error
){
	g_auto(GStrv) words = ticker_command_line_split(line, NULL);
	TickerCommandLine parse = { NULL, NULL, NULL };
	TickerCommandResult *result;

	if (!ticker_command_line_parse(ticker_context_get_commands(fixture->context), (const gchar * const *)words,
			"test", &parse, error))
		return NULL;
	result = ticker_context_invoke_sync(fixture->context, parse.request, NULL, error);
	ticker_command_line_clear(&parse);
	return result;
}

static LqlValue *
field(
	TickerCommandResult *result,
	const gchar         *name
){
	LqlValue *value = lql_record_get(ticker_command_result_get_record(result), name);

	g_assert_nonnull(value);
	return value;
}

static gdouble
number(
	TickerCommandResult *result,
	const gchar         *name
){
	LqlValue *value = field(result, name);

	return lql_value_get_value_type(value) == LQL_VALUE_TYPE_INT ? (gdouble)lql_value_get_int(value) :
		lql_value_get_double(value);
}

static void
test_commands(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	LqlTable *table;

	(void)data;
	/* describe */
	result = run_line(fixture, "option describe -KO261218C70 --today 2026-12-02", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "option")), ==, "KO261218C00070000");
	g_assert_cmpfloat(number(result, "days"), ==, 16);
	g_assert_cmpfloat(number(result, "multiplier"), ==, 100);
	g_clear_pointer(&result, ticker_command_result_unref);

	/* a value with every input given: Black-Scholes, no lookups, no warnings */
	result = run_line(fixture, "option price --underlying KO --expiration 2026-12-18 --strike 70 --right call "
		"--style european --spot 70.2 --volatility 0.2 --dividend-yield 0 --rate 0.04 --today 2026-12-02", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "model")), ==, "black-scholes-merton");
	g_assert_cmpfloat_with_epsilon(number(result, "value"),
		value_of(TICKER_OPTION_CALL, TICKER_OPTION_EUROPEAN, 70.2, 70, 16 / 365.0, 0.04, 0, 0.2).price, 1e-9);
	g_assert_cmpfloat_with_epsilon(number(result, "contract_value"), number(result, "value") * 100, 1e-3);
	g_assert_cmpfloat_with_epsilon(number(result, "intrinsic"), 0.2, 1e-9);
	g_assert_cmpuint(g_strv_length((gchar **)ticker_command_result_get_warnings(result)), ==, 0);
	g_clear_pointer(&result, ticker_command_result_unref);

	/* the inputs looked up: the demo quote, a year of history, the forward yield */
	result = run_line(fixture, "option price KO261218C00070000 --today 2026-12-02", &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(number(result, "spot"), 70.2, 1e-9);
	g_assert_cmpstr(lql_value_get_string(field(result, "volatility_source")), ==, "historical (1 year)");
	g_assert_cmpstr(lql_value_get_string(field(result, "dividend_yield_source")), ==, "forward");
	g_assert_cmpfloat(number(result, "volatility"), >, 0.05);
	g_assert_cmpfloat(number(result, "volatility"), <, 1.0);
	g_assert_nonnull(strstr(ticker_command_result_get_warnings(result)[0], "KO's last year of daily prices"));
	g_clear_pointer(&result, ticker_command_result_unref);

	/* implied: the volatility back from the value it gives */
	result = run_line(fixture, "option implied KO261218C00070000 --style european --spot 70.2 --dividend-yield 0 "
		"--premium 1.30 --today 2026-12-02", &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(number(result, "value"), 1.30, 1e-5);
	g_assert_cmpfloat(number(result, "implied_volatility"), >, 0.15);
	g_clear_pointer(&result, ticker_command_result_unref);

	/* expired: worth what exercise gives; nothing to imply */
	result = run_line(fixture, "option price KO261218C00070000 --spot 75 --today 2026-12-30", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "model")), ==, "expired");
	g_assert_cmpfloat(number(result, "value"), ==, 5.0);
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "option implied KO261218C00070000 --premium 1 --today 2026-12-30", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* no way to price an unknown underlying's option without its price */
	g_assert_null(run_line(fixture, "option price ZZZQ261218C00070000 --today 2026-12-02", &error));
	g_assert_nonnull(error);
	g_assert_nonnull(strstr(error->message, "give --spot"));
	g_clear_error(&error);

	/* payoff of a written call: the premium kept below the strike, losses above the breakeven */
	result = run_line(fixture, "option payoff KO261218C00075000 --premium 0.50 --quantity -1 --from 70 --to 80 "
		"--steps 2", &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 3);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(lql_table_get_row(table, 0), "profit")), ==, 50);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(lql_table_get_row(table, 2), "profit")), ==, -450);
	g_assert_cmpstr(ticker_command_result_get_warnings(result)[0], ==, "breakeven at 75.50 at expiration");
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "option payoff KO261218C00075000 --premium 0.5 --from 80 --to 70", &error));
	g_clear_error(&error);

	/* naming the option: a bad symbol, or not enough terms */
	g_assert_null(run_line(fixture, "option describe KO", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(run_line(fixture, "option describe --underlying KO --strike 70", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* futures */
	result = run_line(fixture, "future describe /ESZ26 --price 6050.25 --today 2026-12-02", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(field(result, "contract_month")), ==, "2026-12");
	g_assert_cmpfloat(number(result, "days"), ==, 16);
	g_assert_cmpfloat(number(result, "tick_value"), ==, 12.5);
	g_assert_cmpfloat(number(result, "notional"), ==, 302512.5);
	g_clear_pointer(&result, ticker_command_result_unref);
	g_assert_null(run_line(fixture, "future describe ESZ26", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	result = run_line(fixture, "future specs", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(lql_table_get_n_rows(ticker_command_result_get_table(result)), >=, 22);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/derivatives/option-symbols", test_option_symbols);
	g_test_add_func("/derivatives/option-terms", test_option_terms);
	g_test_add_func("/derivatives/futures", test_futures);
	g_test_add_func("/derivatives/future-catalog", test_future_catalog);
	g_test_add_func("/derivatives/multipliers", test_multipliers);
	g_test_add_func("/derivatives/black-scholes", test_black_scholes);
	g_test_add_func("/derivatives/binomial", test_binomial);
	g_test_add_func("/derivatives/pricing-errors", test_pricing_errors);
	g_test_add_func("/derivatives/implied", test_implied);
	g_test_add_func("/derivatives/historical-volatility", test_historical_volatility);
	g_test_add("/derivatives/commands", Fixture, NULL, fixture_setup, test_commands, fixture_teardown);
	return g_test_run();
}
