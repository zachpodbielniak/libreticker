/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-market.c - instruments, the kind registry, and the market data
 * records: ordering, replacement, split arithmetic and ownership.
 */

#include <math.h>

#include <ticker.h>

static TickerDecimal
dec(
	const gchar *text
){
	TickerDecimal d;

	g_assert_true(ticker_decimal_parse(text, &d, NULL));
	return d;
}

static void
test_symbols(
	void
){
	gchar *normal;

	g_assert_true(ticker_symbol_is_valid("SCHD"));
	g_assert_true(ticker_symbol_is_valid("BRK.B"));
	g_assert_true(ticker_symbol_is_valid("BRK-B"));
	g_assert_true(ticker_symbol_is_valid("^GSPC"));
	g_assert_true(ticker_symbol_is_valid("ES=F"));
	g_assert_false(ticker_symbol_is_valid(""));
	g_assert_false(ticker_symbol_is_valid(NULL));
	g_assert_false(ticker_symbol_is_valid("schd"));
	g_assert_false(ticker_symbol_is_valid(" SCHD"));
	g_assert_false(ticker_symbol_is_valid("SC;HD"));
	g_assert_false(ticker_symbol_is_valid("ABCDEFGHIJKLMNOPQRSTUVWXY"));

	normal = ticker_symbol_normalize("  schd\t");
	g_assert_cmpstr(normal, ==, "SCHD");
	g_free(normal);
	g_assert_null(ticker_symbol_normalize(NULL));
}

static void
test_instruments(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerInstrument) equity = NULL;
	g_autoptr(TickerInstrument) fund = NULL;
	g_autoptr(TickerInstrument) none = NULL;
	g_autofree gchar *display = NULL;
	TickerDecimal value;
	TickerDecimal quantity;
	TickerDecimal price;

	equity = ticker_instrument_new(TICKER_INSTRUMENT_KIND_EQUITY, " o ", &error);
	g_assert_no_error(error);
	g_assert_true(TICKER_IS_EQUITY(equity));
	g_assert_cmpstr(ticker_instrument_get_symbol(equity), ==, "O");
	g_assert_cmpstr(ticker_instrument_get_currency(equity), ==, "USD");
	g_assert_cmpint(ticker_instrument_get_kind(equity), ==, TICKER_INSTRUMENT_KIND_EQUITY);

	display = ticker_instrument_get_display_name(equity);
	g_assert_cmpstr(display, ==, "O");
	g_clear_pointer(&display, g_free);

	ticker_instrument_set_name(equity, "Realty Income");
	display = ticker_instrument_get_display_name(equity);
	g_assert_cmpstr(display, ==, "O - Realty Income");

	quantity = dec("12.5");
	price = dec("57.31");
	g_assert_true(ticker_instrument_value_position(equity, &quantity, &price, &value, NULL));
	g_assert_cmpint(value.units, ==, 716375000);

	fund = ticker_instrument_new(TICKER_INSTRUMENT_KIND_FUND, "SCHD", NULL);
	g_assert_true(TICKER_IS_FUND(fund));
	g_assert_cmpfloat(ticker_fund_get_expense_ratio(TICKER_FUND(fund)), ==, -1.0);
	ticker_fund_set_expense_ratio(TICKER_FUND(fund), 0.0006);
	g_assert_cmpfloat(ticker_fund_get_expense_ratio(TICKER_FUND(fund)), ==, 0.0006);
	ticker_fund_set_expense_ratio(TICKER_FUND(fund), NAN);
	g_assert_cmpfloat(ticker_fund_get_expense_ratio(TICKER_FUND(fund)), ==, -1.0);

	/* reserved kinds are unsupported until something registers them */
	none = ticker_instrument_new(TICKER_INSTRUMENT_KIND_OPTION, "AAPL", &error);
	g_assert_null(none);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_clear_error(&error);
	g_assert_null(ticker_instrument_new(TICKER_INSTRUMENT_KIND_EQUITY, "B@D", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* a kind cannot be registered twice, nor for the wrong class */
	g_assert_false(ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_EQUITY,
		TICKER_TYPE_EQUITY, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	g_assert_false(ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_OPTION,
		TICKER_TYPE_EQUITY, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_true(ticker_instrument_kind_lookup(TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT) ==
		TICKER_TYPE_CASH_EQUIVALENT);
}

/* count notifications of one property */
static void
count_notify(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    data
){
	(void)object;
	(void)pspec;
	(*(guint *)data)++;
}

static void
test_instrument_notify(
	void
){
	g_autoptr(TickerInstrument) equity = NULL;
	guint count;

	equity = ticker_instrument_new(TICKER_INSTRUMENT_KIND_EQUITY, "KO", NULL);
	count = 0;
	g_signal_connect(equity, "notify::name", G_CALLBACK(count_notify), &count);
	ticker_instrument_set_name(equity, "Coca-Cola");
	ticker_instrument_set_name(equity, "Coca-Cola");
	ticker_instrument_set_name(equity, NULL);
	g_assert_cmpuint(count, ==, 2);
}

static void
test_bar_series(
	void
){
	g_autoptr(TickerBarSeries) series = NULL;
	TickerBar bar = { 0 };
	const TickerBar *found;
	TickerDay monday;

	series = ticker_bar_series_new("SCHD", NULL, TICKER_BAR_INTERVAL_DAY);
	monday = ticker_day_from_ymd(2026, 3, 2);

	/* out of order, with a duplicate day */
	bar.day = monday + 2;
	bar.close = dec("27.10");
	ticker_bar_series_add(series, &bar);
	bar.day = monday;
	bar.close = dec("27.00");
	ticker_bar_series_add(series, &bar);
	bar.day = monday + 4;
	bar.close = dec("27.40");
	ticker_bar_series_add(series, &bar);
	bar.day = monday + 2;
	bar.close = dec("27.15");   /* a restated close replaces the old one */
	ticker_bar_series_add(series, &bar);

	g_assert_cmpuint(ticker_bar_series_get_n_bars(series), ==, 3);
	g_assert_cmpint(ticker_bar_series_get_bar(series, 0)->day, ==, monday);
	g_assert_cmpint(ticker_bar_series_get_bar(series, 1)->close.units, ==, 27150000);
	g_assert_cmpint(ticker_bar_series_get_bar(series, 2)->day, ==, monday + 4);

	found = ticker_bar_series_find(series, monday + 3, FALSE);
	g_assert_null(found);
	found = ticker_bar_series_find(series, monday + 3, TRUE);
	g_assert_nonnull(found);
	g_assert_cmpint(found->day, ==, monday + 2);
	g_assert_null(ticker_bar_series_find(series, monday - 1, TRUE));
	g_assert_cmpint(ticker_bar_series_find(series, monday + 30, TRUE)->day, ==, monday + 4);
}

static void
test_dividends(
	void
){
	g_autoptr(TickerDividend) a = NULL;
	g_autoptr(TickerDividend) b = NULL;
	g_autoptr(TickerDividend) copy = NULL;
	TickerDecimal amount;

	amount = dec("0.2645");
	a = ticker_dividend_new("O", "USD", ticker_day_from_ymd(2026, 2, 27), &amount);
	g_assert_cmpint(a->pay_day, ==, TICKER_DAY_NONE);
	g_assert_cmpint(a->kind, ==, TICKER_DIVIDEND_KIND_REGULAR);
	g_assert_cmpint(a->adjusted_amount.units, ==, a->amount.units);
	ticker_dividend_set_provider(a, "fixture");

	b = ticker_dividend_new("O", "USD", a->ex_day, &amount);
	b->kind = TICKER_DIVIDEND_KIND_SPECIAL;
	g_assert_cmpint(ticker_dividend_compare(a, b), <, 0);
	b->ex_day--;
	g_assert_cmpint(ticker_dividend_compare(a, b), >, 0);

	/* a dup is independent of its source */
	copy = ticker_dividend_dup(a);
	copy->pay_day = ticker_day_from_ymd(2026, 3, 13);
	ticker_dividend_set_provider(copy, "yahoo+alphavantage");
	g_assert_cmpint(a->pay_day, ==, TICKER_DAY_NONE);
	g_assert_cmpstr(a->provider, ==, "fixture");

	g_assert_cmpuint(ticker_dividend_frequency_per_year(TICKER_DIVIDEND_FREQUENCY_MONTHLY), ==, 12);
	g_assert_cmpuint(ticker_dividend_frequency_per_year(TICKER_DIVIDEND_FREQUENCY_IRREGULAR), ==, 0);
}

static void
test_splits(
	void
){
	g_autoptr(TickerSplit) forward = NULL;
	g_autoptr(TickerSplit) reverse = NULL;
	g_autoptr(TickerSplit) odd = NULL;
	TickerDecimal one;
	TickerDecimal adjusted;

	one = dec("1.00");
	forward = ticker_split_new("AAPL", ticker_day_from_ymd(2020, 8, 31), 4, 1);
	g_assert_true(ticker_split_adjust_per_share(forward, &one, &adjusted, NULL));
	g_assert_cmpint(adjusted.units, ==, 250000);

	reverse = ticker_split_new("GE", ticker_day_from_ymd(2021, 8, 2), 1, 8);
	g_assert_true(ticker_split_adjust_per_share(reverse, &one, &adjusted, NULL));
	g_assert_cmpint(adjusted.units, ==, 8000000);

	/* 3-for-2: $0.10 becomes $0.066667 (rounded once) */
	odd = ticker_split_new("X", ticker_day_from_ymd(2021, 1, 4), 3, 2);
	one = dec("0.10");
	g_assert_true(ticker_split_adjust_per_share(odd, &one, &adjusted, NULL));
	g_assert_cmpint(adjusted.units, ==, 66667);
}

static void
test_fundamentals(
	void
){
	g_autoptr(TickerFundamentals) f = NULL;
	g_auto(GStrv) names = NULL;
	gdouble value;

	f = ticker_fundamentals_new("KO");
	ticker_fundamentals_set(f, TICKER_METRIC_PE_TTM, 24.1);
	ticker_fundamentals_set(f, TICKER_METRIC_DIVIDEND_YIELD, 0.031);
	ticker_fundamentals_set(f, TICKER_METRIC_BETA, NAN);   /* unknown is not stored */
	g_assert_true(ticker_fundamentals_get(f, TICKER_METRIC_PE_TTM, &value));
	g_assert_cmpfloat(value, ==, 24.1);
	g_assert_false(ticker_fundamentals_get(f, TICKER_METRIC_BETA, &value));

	ticker_fundamentals_set(f, TICKER_METRIC_PE_TTM, INFINITY);   /* removes */
	g_assert_false(ticker_fundamentals_get(f, TICKER_METRIC_PE_TTM, NULL));

	names = ticker_fundamentals_list_metrics(f);
	g_assert_cmpuint(g_strv_length(names), ==, 1);
	g_assert_cmpstr(names[0], ==, "dividend_yield");
}

static void
test_metric_series(
	void
){
	g_autoptr(TickerMetricSeries) eps = NULL;
	TickerMetricPoint p = { 0 };

	eps = ticker_metric_series_new("KO", "eps_diluted", "USD/shares");
	p.period_end = ticker_day_from_ymd(2025, 12, 31);
	g_strlcpy(p.fiscal_period, "FY", sizeof p.fiscal_period);
	p.value = 2.47;
	ticker_metric_series_add(eps, &p);
	p.period_end = ticker_day_from_ymd(2024, 12, 31);
	p.value = 2.46;
	ticker_metric_series_add(eps, &p);
	p.period_end = ticker_day_from_ymd(2025, 12, 31);
	g_strlcpy(p.fiscal_period, "Q4", sizeof p.fiscal_period);
	p.value = 0.55;
	ticker_metric_series_add(eps, &p);
	/* a restatement of FY2025 replaces it */
	g_strlcpy(p.fiscal_period, "FY", sizeof p.fiscal_period);
	p.value = 2.48;
	ticker_metric_series_add(eps, &p);

	g_assert_cmpuint(ticker_metric_series_get_n_points(eps), ==, 3);
	g_assert_cmpfloat(ticker_metric_series_get_point(eps, 0)->value, ==, 2.46);
	g_assert_cmpstr(ticker_metric_series_get_point(eps, 1)->fiscal_period, ==, "FY");
	g_assert_cmpfloat(ticker_metric_series_get_point(eps, 1)->value, ==, 2.48);
	g_assert_cmpstr(ticker_metric_series_get_point(eps, 2)->fiscal_period, ==, "Q4");
}

static void
test_profile(
	void
){
	g_autoptr(TickerProfile) profile = NULL;
	g_autoptr(TickerInstrument) instrument = NULL;
	g_autoptr(GError) error = NULL;

	profile = ticker_profile_new("SCHD", TICKER_INSTRUMENT_KIND_FUND);
	ticker_profile_set_string(profile, "name", "Schwab US Dividend Equity ETF");
	ticker_profile_set_string(profile, "exchange", "");
	ticker_profile_set_string(profile, "currency", "bogus");
	ticker_profile_set_string(profile, "cusip", "808524797");
	g_assert_null(profile->exchange);
	g_assert_cmpstr(profile->currency, ==, "USD");

	instrument = ticker_profile_to_instrument(profile, &error);
	g_assert_no_error(error);
	g_assert_true(TICKER_IS_FUND(instrument));
	g_assert_cmpstr(ticker_instrument_get_name(instrument), ==, "Schwab US Dividend Equity ETF");
	g_assert_cmpstr(ticker_instrument_get_cusip(instrument), ==, "808524797");
}

static void
test_quote(
	void
){
	g_autoptr(TickerQuote) quote = NULL;
	TickerQuote *second;
	TickerDecimal price;
	TickerDecimal change;
	gdouble percent;

	price = dec("27.50");
	quote = ticker_quote_new("SCHD", NULL, &price);
	g_assert_false(ticker_quote_get_change(quote, &change, &percent));
	quote->previous_close = dec("27.00");
	quote->has_previous_close = TRUE;
	g_assert_true(ticker_quote_get_change(quote, &change, &percent));
	g_assert_cmpint(change.units, ==, 500000);
	g_assert_cmpfloat_with_epsilon(percent, 0.5 / 27.0, 1e-12);
	quote->previous_close.units = 0;
	g_assert_false(ticker_quote_get_change(quote, NULL, NULL));

	/* boxed copy is a reference */
	second = g_boxed_copy(TICKER_TYPE_QUOTE, quote);
	g_assert_true(second == quote);
	g_boxed_free(TICKER_TYPE_QUOTE, second);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/instrument/symbols", test_symbols);
	g_test_add_func("/instrument/kinds", test_instruments);
	g_test_add_func("/instrument/notify", test_instrument_notify);
	g_test_add_func("/market/bars", test_bar_series);
	g_test_add_func("/market/dividends", test_dividends);
	g_test_add_func("/market/splits", test_splits);
	g_test_add_func("/market/fundamentals", test_fundamentals);
	g_test_add_func("/market/metric-series", test_metric_series);
	g_test_add_func("/market/profile", test_profile);
	g_test_add_func("/market/quote", test_quote);

	return g_test_run();
}
