/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-strategy.c - strategies, backtests, projections and forecasts.
 *
 * Backtests run over synthetic histories built here (a price that stays,
 * doubles or starts late; dividends; a split), so every expected figure
 * can be worked out by hand.
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

static TickerDay
day(
	const gchar *text
){
	return ticker_day_parse(text, NULL);
}

static TickerDecimal
dec_from(
	gdouble value
){
	TickerDecimal out;

	g_assert_true(ticker_decimal_from_double(value, &out, NULL));
	return out;
}

/* a daily series from @from to @to; @price(day) gives each close */
static TickerBarSeries *
series(
	const gchar *symbol,
	const gchar *from,
	const gchar *to,
	gdouble    (*price)(TickerDay)
){
	TickerBarSeries *bars = ticker_bar_series_new(symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	TickerDay d;

	for (d = day(from); d <= day(to); d++) {
		TickerBar bar;

		memset(&bar, 0, sizeof(bar));
		bar.day = d;
		bar.close = dec_from(price(d));
		bar.open = bar.close;
		bar.high = bar.close;
		bar.low = bar.close;
		bar.adj_close = bar.close;
		bar.volume = -1;
		ticker_bar_series_add(bars, &bar);
	}
	return bars;
}

static gdouble
flat(
	TickerDay d
){
	(void)d;
	return 100;
}

/* 100, halving on 2021-01-15 (a 2:1 split) */
static gdouble
split_price(
	TickerDay d
){
	return d < day("2021-01-15") ? 100 : 50;
}

/* 50, then 100 from 2021-01-01 */
static gdouble
doubling(
	TickerDay d
){
	return d < day("2021-01-01") ? 50 : 100;
}

/* one sleeve per (name, weight, selector) of 100% */
static TickerStrategy *
strategy_of(
	const gchar *name
){
	TickerStrategy *strategy = ticker_strategy_new(name);

	strategy->initial = 10000;
	strategy->monthly = 0;
	strategy->cash_yield = 0;
	strategy->drip = FALSE;
	strategy->rebalance = TICKER_REBALANCE_NEVER;
	return strategy;
}

static GPtrArray *
sleeves_of(
	const gchar *first,
	...
){
	GPtrArray *sleeves = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
	va_list args;
	const gchar *list;

	va_start(args, first);
	for (list = first; list != NULL; list = va_arg(args, const gchar *))
		g_ptr_array_add(sleeves, *list != '\0' ? g_strsplit(list, ",", -1) : g_new0(gchar *, 1));
	va_end(args);
	return sleeves;
}

static GHashTable *
table_of(
	GDestroyNotify free_value
){
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_value);
}

static TickerBacktestPoint *
last_point(
	TickerBacktest *backtest
){
	return &g_array_index(backtest->points, TickerBacktestPoint, backtest->points->len - 1);
}

/* ---------------------------------------------------------------------------
 * Strategies
 * ------------------------------------------------------------------------- */

static void
test_yaml(
	void
){
	g_autoptr(TickerStrategy) strategy = NULL;
	g_autoptr(TickerStrategy) again = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *yaml = NULL;
	TickerTarget *target;
	GStrv holds;
	const gchar *bad[] = {
		"label: x\nsleeves: [{ name: A, weight: 100, selector: cash }]\n",                    /* no name */
		"name: x\n",                                                                           /* no sleeves */
		"name: x\nsleeves: [{ name: A, weight: 60, selector: cash }]\n",                       /* 60% */
		"name: x\nsleeves: [{ name: A, weight: 100, selector: \"everything\" }]\n",            /* selector */
		"name: x\nsleeves: [{ name: A, weight: 50, selector: rest }, { name: B, weight: 50, selector: rest }]\n",
		"name: x\nsleeves: [{ name: A, weight: 50, selector: cash }, { name: a, weight: 50, selector: rest }]\n",
		"name: x\nrebalance: band\nband: 0\nsleeves: [{ name: A, weight: 100, selector: cash }]\n",
		"name: x\nrebalance: sometimes\nsleeves: [{ name: A, weight: 100, selector: cash }]\n",
		"name: x\ninitial: -5\nsleeves: [{ name: A, weight: 100, selector: cash }]\n",
		"name: x\nsleeves: [{ name: A, selector: cash }]\n",                                    /* no weight */
		NULL
	};
	guint i;

	strategy = ticker_strategy_new_from_yaml(
		"name: mine\nlabel: \"Mine: \\\"quoted\\\"\"\nrebalance: band\nband: 3\ndrip: false\ninitial: 5000\n"
		"monthly: -100\ncash_yield: 5\nsleeves:\n"
		"  - { name: Funds, weight: 0.6, selector: \"tag:etf,mutual_fund\", holds: [schd, ' vig '] }\n"
		"  - { name: Cash, weight: 40, selector: cash }\n", "test", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(strategy->label, ==, "Mine: \"quoted\"");
	g_assert_cmpint(strategy->rebalance, ==, TICKER_REBALANCE_BAND);
	g_assert_cmpfloat(strategy->band, ==, 3);
	g_assert_false(strategy->drip);
	g_assert_cmpfloat(strategy->monthly, ==, -100);
	g_assert_cmpfloat_with_epsilon(strategy->cash_yield, 0.05, 1e-12);
	target = g_ptr_array_index(strategy->targets, 1);
	g_assert_cmpfloat_with_epsilon(target->weight, 0.4, 1e-12);
	holds = g_ptr_array_index(strategy->holds, 0);
	g_assert_cmpstrv(holds, ((const gchar *[]) { "SCHD", "VIG", NULL }));

	/* written and read back the same; a 1% sleeve stays 1% */
	ticker_strategy_add_sleeve(strategy, "Tiny", 0.0, "symbols:X", NULL);
	yaml = ticker_strategy_to_yaml(strategy);
	again = ticker_strategy_new_from_yaml(yaml, "again", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(again->targets->len, ==, 3);
	g_assert_cmpstr(again->label, ==, strategy->label);
	g_assert_cmpfloat_with_epsilon(((TickerTarget *)g_ptr_array_index(again->targets, 0))->weight, 0.6, 1e-9);
	g_assert_cmpstrv(g_ptr_array_index(again->holds, 0), ((const gchar *[]) { "SCHD", "VIG", NULL }));
	g_assert_cmpfloat(again->band, ==, 3);
	g_clear_pointer(&yaml, g_free);
	g_clear_pointer(&again, ticker_strategy_unref);
	{
		g_autoptr(TickerStrategy) small = ticker_strategy_new("small");

		ticker_strategy_add_sleeve(small, "One", 0.01, "cash", NULL);
		ticker_strategy_add_sleeve(small, "Rest", 0.99, "rest", NULL);
		yaml = ticker_strategy_to_yaml(small);
		again = ticker_strategy_new_from_yaml(yaml, "again", &error);
		g_assert_no_error(error);
		g_assert_cmpfloat_with_epsilon(((TickerTarget *)g_ptr_array_index(again->targets, 0))->weight, 0.01, 1e-12);
	}

	for (i = 0; bad[i] != NULL; i++) {
		g_autoptr(TickerStrategy) broken = ticker_strategy_new_from_yaml(bad[i], "bad.yaml", &error);

		if (broken != NULL)
			g_error("case %u should fail: %s", i, bad[i]);
		g_assert_nonnull(error);
		g_assert_nonnull(strstr(error->message, "bad.yaml"));
		g_clear_error(&error);
	}
}

static void
test_resolve(
	void
){
	g_autoptr(TickerStore) store = ticker_store_new(":memory:", NULL);
	g_autoptr(TickerCollections) collections = ticker_collections_new(store);
	g_autoptr(TickerStrategy) strategy = ticker_strategy_new("r");
	g_autoptr(GPtrArray) sleeves = NULL;
	g_autoptr(GPtrArray) issues = g_ptr_array_new_with_free_func(g_free);
	const gchar *holds[] = { "o", NULL };

	g_assert_true(ticker_collections_tag(collections, "MAIN", "bdc", NULL));
	g_assert_true(ticker_collections_tag(collections, "ARCC", "bdc", NULL));
	g_assert_true(ticker_collections_tag(collections, "EPD", "mlp", NULL));
	ticker_strategy_add_sleeve(strategy, "Held", 0.2, "tag:reit", holds);
	ticker_strategy_add_sleeve(strategy, "Tagged", 0.2, "tag:bdc, mlp", NULL);
	ticker_strategy_add_sleeve(strategy, "Listed", 0.2, "symbols: vti, VTI ,bnd", NULL);
	ticker_strategy_add_sleeve(strategy, "Cash", 0.2, "cash", NULL);
	ticker_strategy_add_sleeve(strategy, "Nothing", 0.2, "tag:nobody", NULL);
	sleeves = ticker_strategy_resolve(strategy, collections, issues);
	g_assert_cmpstrv(g_ptr_array_index(sleeves, 0), ((const gchar *[]) { "O", NULL }));
	g_assert_cmpstrv(g_ptr_array_index(sleeves, 1), ((const gchar *[]) { "ARCC", "MAIN", "EPD", NULL }));
	g_assert_cmpstrv(g_ptr_array_index(sleeves, 2), ((const gchar *[]) { "VTI", "BND", NULL }));
	g_assert_cmpuint(g_strv_length(g_ptr_array_index(sleeves, 3)), ==, 0);
	g_assert_cmpuint(g_strv_length(g_ptr_array_index(sleeves, 4)), ==, 0);
	/* the cash sleeve is no issue; the sleeve naming nobody is */
	g_assert_cmpuint(issues->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(issues, 0), "Nothing"));
}

/* ---------------------------------------------------------------------------
 * Backtests
 * ------------------------------------------------------------------------- */

/* a flat price, quarterly dividends kept as cash, and a 2:1 split: the
 * income and the shares can be counted by hand */
static void
test_dividends_and_splits(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("cash-dividends");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(GHashTable) dividends = table_of((GDestroyNotify)g_ptr_array_unref);
	g_autoptr(GHashTable) splits = table_of((GDestroyNotify)g_ptr_array_unref);
	g_autoptr(TickerBacktest) backtest = NULL;
	g_autoptr(GError) error = NULL;
	GPtrArray *paid = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	GPtrArray *split = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	TickerDecimal one = dec_from(1);
	TickerDecimal half = dec_from(0.5);

	ticker_strategy_add_sleeve(strategy, "All", 1, "symbols:AAA", NULL);
	g_hash_table_insert(bars, g_strdup("AAA"), series("AAA", "2020-01-01", "2021-12-31", split_price));
	/* 1.00 a share in 2020 (four times on 100 shares), 0.50 after the split
	 * (four times on 200 shares); one before the window is ignored */
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2019-06-10"), &one));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2020-03-10"), &one));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2020-06-10"), &one));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2020-09-10"), &one));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2020-12-10"), &one));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2021-03-10"), &half));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2021-06-10"), &half));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2021-09-10"), &half));
	g_ptr_array_add(paid, ticker_dividend_new("AAA", "USD", day("2021-12-10"), &half));
	g_hash_table_insert(dividends, g_strdup("AAA"), paid);
	g_ptr_array_add(split, ticker_split_new("AAA", day("2021-01-15"), 2, 1));
	g_hash_table_insert(splits, g_strdup("AAA"), split);

	backtest = ticker_backtest_run(strategy, sleeves, bars, dividends, splits, TICKER_DAY_NONE, TICKER_DAY_NONE,
		&error);
	g_assert_no_error(error);
	g_assert_cmpint(backtest->from, ==, day("2020-01-01"));
	g_assert_cmpint(backtest->to, ==, day("2021-12-31"));
	/* a point at the start and one per month-end: 24 */
	g_assert_cmpuint(backtest->points->len, ==, 25);
	g_assert_cmpfloat_with_epsilon(backtest->income_total, 800, 1e-6);
	g_assert_cmpfloat_with_epsilon(backtest->income_last_year, 400, 1e-6);
	/* 200 shares at 50 plus the dividends in cash */
	g_assert_cmpfloat_with_epsilon(backtest->final_value, 10800, 1e-6);
	g_assert_cmpfloat_with_epsilon(last_point(backtest)->cash, 800, 1e-6);
	g_assert_cmpfloat(backtest->invested, ==, 10000);
	/* the split month lost nothing: no drawdown at all */
	g_assert_cmpfloat_with_epsilon(backtest->max_drawdown, 0, 1e-12);
	g_assert_cmpfloat_with_epsilon(backtest->income_yield, 400.0 / 10800, 1e-9);
	g_assert_cmpfloat_with_epsilon(pow(1 + backtest->cagr, 2), 1.08, 0.002);
	g_clear_pointer(&backtest, ticker_backtest_unref);

	/* reinvested, the dividends buy shares: the same income grows */
	strategy->drip = TRUE;
	backtest = ticker_backtest_run(strategy, sleeves, bars, dividends, splits, TICKER_DAY_NONE, TICKER_DAY_NONE,
		&error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(last_point(backtest)->cash, 0, 1e-9);
	g_assert_cmpfloat(backtest->income_total, >, 800);
	g_assert_cmpfloat(backtest->final_value, >, 10800);
}

/* cash earns its yield; contributions do not count as growth */
static void
test_cash_and_contributions(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("cash");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", "", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(TickerBacktest) backtest = NULL;
	g_autoptr(GError) error = NULL;

	ticker_strategy_add_sleeve(strategy, "Stock", 0.5, "symbols:AAA", NULL);
	ticker_strategy_add_sleeve(strategy, "Cash", 0.5, "cash", NULL);
	strategy->cash_yield = 0.12;
	g_hash_table_insert(bars, g_strdup("AAA"), series("AAA", "2020-01-01", "2020-12-31", flat));
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	/* 5000 in cash for twelve months at 12% a year */
	g_assert_cmpfloat_with_epsilon(backtest->final_value, 5000 + 5000 * 1.12, 1e-6);
	g_assert_cmpfloat_with_epsilon(backtest->income_total, 600, 1e-6);
	g_clear_pointer(&backtest, ticker_backtest_unref);

	/* 1000 a month at a flat price and no yield: the money grows, the
	 * returns are nil */
	strategy->cash_yield = 0;
	strategy->monthly = 1000;
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(backtest->invested, 10000 + 12 * 1000, 1e-9);
	g_assert_cmpfloat_with_epsilon(backtest->final_value, 22000, 1e-6);
	g_assert_cmpfloat_with_epsilon(backtest->cagr, 0, 1e-9);
	g_assert_cmpfloat_with_epsilon(backtest->volatility, 0, 1e-9);
	/* new money is spread by the targets: half of it went into shares */
	g_assert_cmpfloat_with_epsilon(last_point(backtest)->cash, 11000, 1e-6);
	g_clear_pointer(&backtest, ticker_backtest_unref);

	/* withdrawals that use everything up: the value goes to nothing */
	strategy->monthly = -2000;
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(backtest->final_value, 0, 1e-6);
	g_assert_cmpuint(backtest->issues->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(backtest->issues, 0), "used up"));
}

/* rebalancing brings a doubled sleeve back to its target */
static void
test_rebalancing(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("rebalance");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", "BBB", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(TickerBacktest) never = NULL;
	g_autoptr(TickerBacktest) monthly = NULL;
	g_autoptr(TickerBacktest) band = NULL;
	g_autoptr(GError) error = NULL;

	ticker_strategy_add_sleeve(strategy, "A", 0.5, "symbols:AAA", NULL);
	ticker_strategy_add_sleeve(strategy, "B", 0.5, "symbols:BBB", NULL);
	g_hash_table_insert(bars, g_strdup("AAA"), series("AAA", "2020-01-01", "2021-03-31", doubling));
	g_hash_table_insert(bars, g_strdup("BBB"), series("BBB", "2020-01-01", "2021-03-31", flat));

	never = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	/* 100 shares of AAA (50 -> 100) and 50 of BBB (100) */
	g_assert_cmpfloat_with_epsilon(never->final_value, 15000, 1e-6);
	g_assert_cmpfloat_with_epsilon(never->max_drawdown, 0, 1e-12);

	/* monthly or band rebalancing: the same value right after the jump,
	 * since prices stay flat after it */
	strategy->rebalance = TICKER_REBALANCE_MONTHLY;
	monthly = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(monthly->final_value, 15000, 1e-6);
	strategy->rebalance = TICKER_REBALANCE_BAND;
	strategy->band = 5;
	band = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(band->final_value, 15000, 1e-6);
	/* the month of the jump returned 50% */
	g_assert_cmpfloat_with_epsilon(g_array_index(band->points, TickerBacktestPoint, 13).return_pct, 50, 1e-6);
	g_assert_cmpfloat(band->volatility, >, 0);
}

/* a security listed late: its sleeve waits in cash, then buys */
static void
test_late_listing(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("late");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", "NEW", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(TickerBacktest) backtest = NULL;
	g_autoptr(GError) error = NULL;

	ticker_strategy_add_sleeve(strategy, "Old", 0.5, "symbols:AAA", NULL);
	ticker_strategy_add_sleeve(strategy, "New", 0.5, "symbols:NEW", NULL);
	strategy->rebalance = TICKER_REBALANCE_MONTHLY;
	g_hash_table_insert(bars, g_strdup("AAA"), series("AAA", "2019-01-01", "2020-12-31", flat));
	g_hash_table_insert(bars, g_strdup("NEW"), series("NEW", "2020-06-01", "2020-12-31", flat));

	/* by default the window starts when every sleeve can buy */
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpint(backtest->from, ==, day("2020-06-01"));
	g_clear_pointer(&backtest, ticker_backtest_unref);

	/* from earlier: the new sleeve is cash until it lists, then bought */
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, day("2020-01-01"), TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat_with_epsilon(g_array_index(backtest->points, TickerBacktestPoint, 0).cash, 5000, 1e-6);
	g_assert_cmpfloat_with_epsilon(last_point(backtest)->cash, 0, 1e-6);
	g_assert_cmpfloat_with_epsilon(backtest->final_value, 10000, 1e-6);
}

static void
test_backtest_errors(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("errors");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(GHashTable) none = table_of((GDestroyNotify)ticker_bar_series_unref);
	g_autoptr(GError) error = NULL;

	ticker_strategy_add_sleeve(strategy, "All", 1, "symbols:AAA", NULL);
	g_hash_table_insert(bars, g_strdup("AAA"), series("AAA", "2020-01-01", "2020-12-31", flat));
	g_assert_null(ticker_backtest_run(strategy, sleeves, none, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, day("2020-06-01"), day("2020-06-01"),
		&error));
	g_assert_nonnull(strstr(error->message, "nothing to replay"));
	g_clear_error(&error);
	strategy->initial = 0;
	g_assert_null(ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_nonnull(strstr(error->message, "puts nothing in"));
	g_clear_error(&error);
	/* a window inside the history; a partial last month */
	{
		g_autoptr(TickerBacktest) backtest = NULL;

		strategy->initial = 1000;
		backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, day("2020-03-15"), day("2020-05-20"),
			&error);
		g_assert_no_error(error);
		g_assert_cmpuint(backtest->points->len, ==, 4);   /* start, Mar 31, Apr 30, May 20 */
		g_assert_cmpint(last_point(backtest)->day, ==, day("2020-05-20"));
	}
}

/* ---------------------------------------------------------------------------
 * Projections
 * ------------------------------------------------------------------------- */

static TickerBacktest *
volatile_history(
	void
){
	g_autoptr(TickerStrategy) strategy = strategy_of("wiggle");
	g_autoptr(GPtrArray) sleeves = sleeves_of("AAA", NULL);
	g_autoptr(GHashTable) bars = table_of((GDestroyNotify)ticker_bar_series_unref);
	TickerBarSeries *wiggle = ticker_bar_series_new("AAA", "USD", TICKER_BAR_INTERVAL_DAY);
	TickerDay d;
	gdouble price = 100;
	g_autoptr(GError) error = NULL;
	TickerBacktest *backtest;

	ticker_strategy_add_sleeve(strategy, "All", 1, "symbols:AAA", NULL);
	/* a price that rises 1.5% a month with a swing of 4% one way or the other */
	for (d = day("2015-01-01"); d <= day("2024-12-31"); d++) {
		TickerBar bar;
		gint mday;

		ticker_day_get_ymd(d, NULL, NULL, &mday);
		if (mday == 1)
			price *= 1.015 * ((d / 30) % 2 == 0 ? 1.04 : 0.96);
		memset(&bar, 0, sizeof(bar));
		bar.day = d;
		bar.close = dec_from(price);
		bar.adj_close = bar.close;
		ticker_bar_series_add(wiggle, &bar);
	}
	g_hash_table_insert(bars, g_strdup("AAA"), wiggle);
	backtest = ticker_backtest_run(strategy, sleeves, bars, NULL, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	return backtest;
}

static void
test_projection(
	void
){
	g_autoptr(TickerBacktest) history = volatile_history();
	g_autoptr(TickerProjection) a = NULL;
	g_autoptr(TickerProjection) b = NULL;
	g_autoptr(TickerProjection) c = NULL;
	g_autoptr(TickerProjection) drained = NULL;
	g_autoptr(GError) error = NULL;
	guint i;
	guint k;

	history->income_yield = 0.04;
	a = ticker_projection_run(history, 100000, 1000, 10, 500, 7, &error);
	g_assert_no_error(error);
	b = ticker_projection_run(history, 100000, 1000, 10, 500, 7, &error);
	c = ticker_projection_run(history, 100000, 1000, 10, 500, 8, &error);
	g_assert_cmpuint(a->years->len, ==, 10);
	/* the same seed, the same paths; another seed, others */
	for (i = 0; i < 10; i++)
		for (k = 0; k < 5; k++)
			g_assert_cmpfloat(g_array_index(a->years, TickerProjectionYear, i).value[k], ==,
				g_array_index(b->years, TickerProjectionYear, i).value[k]);
	g_assert_cmpfloat(g_array_index(a->years, TickerProjectionYear, 9).value[2], !=,
		g_array_index(c->years, TickerProjectionYear, 9).value[2]);
	/* percentiles in order; what was put in counted; values grow */
	for (i = 0; i < 10; i++) {
		TickerProjectionYear *year = &g_array_index(a->years, TickerProjectionYear, i);

		for (k = 1; k < 5; k++) {
			g_assert_cmpfloat(year->value[k - 1], <=, year->value[k]);
			g_assert_cmpfloat(year->income[k - 1], <=, year->income[k]);
		}
		g_assert_cmpfloat(year->invested, ==, 100000 + 12000.0 * (i + 1));
		g_assert_cmpfloat(year->depleted, ==, 0);
	}
	g_assert_cmpfloat(g_array_index(a->years, TickerProjectionYear, 9).value[2], >,
		g_array_index(a->years, TickerProjectionYear, 0).value[2]);
	/* year one's income is the start times the yield */
	g_assert_cmpfloat_with_epsilon(g_array_index(a->years, TickerProjectionYear, 0).income[2], 4000, 1e-6);
	g_assert_cmpuint(ticker_projection_year_reaching(a, 4000, 50), ==, 1);
	g_assert_cmpuint(ticker_projection_year_reaching(a, 1e12, 50), ==, 0);
	g_assert_cmpuint(ticker_projection_year_reaching(a, 6000, 10), >=, ticker_projection_year_reaching(a, 6000, 90));

	/* withdrawals larger than the money: every path runs out */
	drained = ticker_projection_run(history, 10000, -5000, 3, 100, 1, &error);
	g_assert_no_error(error);
	g_assert_cmpfloat(g_array_index(drained->years, TickerProjectionYear, 2).depleted, ==, 1);
	g_assert_cmpfloat(g_array_index(drained->years, TickerProjectionYear, 2).value[4], ==, 0);

	/* out of range */
	g_assert_null(ticker_projection_run(history, 1000, 0, 0, 100, 1, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_projection_run(history, 1000, 0, 5, 5, 1, &error));
	g_clear_error(&error);
	g_assert_null(ticker_projection_run(history, -1, 0, 5, 100, 1, &error));
	g_clear_error(&error);
	/* too little history */
	g_array_set_size(history->points, 6);
	g_assert_null(ticker_projection_run(history, 1000, 0, 5, 100, 1, &error));
	g_assert_nonnull(strstr(error->message, "year or more"));
}

/* ---------------------------------------------------------------------------
 * Forecasts
 * ------------------------------------------------------------------------- */

static void
test_forecast_queries(
	void
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *price = NULL;
	g_autofree gchar *pe = NULL;
	g_autofree gchar *revenue = NULL;

	price = ticker_forecast_query(TICKER_FORECAST_PRICE, "ko", 0, NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(strstr(price, "history \"KO\""));
	g_assert_nonnull(strstr(price, "horizon: 52, method: \"auto\""));
	/* weekly: LQL's forecast needs a regular step, and months are not one */
	g_assert_nonnull(strstr(price, "by: {week = start_of_week(date)}"));
	g_assert_nonnull(strstr(price, "time: week,"));
	pe = ticker_forecast_query(TICKER_FORECAST_PE, "KO", 3, "ets", &error);
	g_assert_nonnull(strstr(pe, "lookup (metrics \"KO\""));
	g_assert_nonnull(strstr(pe, "horizon: 3, method: \"ets\""));
	revenue = ticker_forecast_query(TICKER_FORECAST_REVENUE, "KO", 0, "drift", &error);
	g_assert_nonnull(strstr(revenue, "metric: \"revenue\""));
	g_assert_nonnull(strstr(revenue, "horizon: 5"));

	g_assert_null(ticker_forecast_query(TICKER_FORECAST_PRICE, "KO", 0, "magic", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_forecast_query(TICKER_FORECAST_PRICE, "not a symbol!", 0, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_forecast_query(TICKER_FORECAST_PRICE, "KO", 500, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(ticker_forecast_query(TICKER_FORECAST_PRICE, NULL, 0, NULL, &error));
	g_clear_error(&error);
}

/* the interval a forecast carries: how it is written, how it reaches the query */
static void
test_forecast_intervals(
	void
){
	static const struct {
		const gchar *text;
		gdouble      percent;
	} good[] = {
		{ "1sd", 68.27 }, { "2SD", 95.45 }, { " 3sd ", 99.73 }, { "80", 80 }, { "95.45", 95.45 },
		{ "90%", 90 }, { "0.8", 80 }, { "50", 50 },
	};
	static const gchar *bad[] = { "", "abc", "0", "1", "100", "150", "-5", "4sd", "nan", "80 %%", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *plain = NULL;
	g_autofree gchar *same = NULL;
	g_autofree gchar *wider = NULL;
	gdouble percent;
	guint i;

	for (i = 0; i < G_N_ELEMENTS(good); i++) {
		g_assert_true(ticker_forecast_parse_interval(good[i].text, &percent, &error));
		g_assert_no_error(error);
		g_assert_cmpfloat_with_epsilon(percent, good[i].percent, 1e-9);
	}
	for (i = 0; bad[i] != NULL; i++) {
		g_assert_false(ticker_forecast_parse_interval(bad[i], &percent, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_clear_error(&error);
	}
	g_assert_false(ticker_forecast_parse_interval(NULL, &percent, &error));
	g_clear_error(&error);

	/* 0 and 95 leave LQL's default alone; another coverage ends the query */
	plain = ticker_forecast_query(TICKER_FORECAST_DIVIDENDS, "KO", 0, NULL, &error);
	same = ticker_forecast_query_with_interval(TICKER_FORECAST_DIVIDENDS, "KO", 0, NULL, 95, &error);
	g_assert_cmpstr(plain, ==, same);
	g_clear_pointer(&same, g_free);
	same = ticker_forecast_query_with_interval(TICKER_FORECAST_DIVIDENDS, "KO", 0, NULL, 0, &error);
	g_assert_cmpstr(plain, ==, same);
	wider = ticker_forecast_query_with_interval(TICKER_FORECAST_DIVIDENDS, "KO", 0, NULL, 68.27, &error);
	g_assert_no_error(error);
	g_assert_true(g_str_has_suffix(wider, "transform: \"log\", season: \"none\", level: 68.27\n"
		"| fields_rename paid_lower_68_27 = paid_lower, paid_upper_68_27 = paid_upper"));
	g_assert_null(ticker_forecast_query_with_interval(TICKER_FORECAST_PRICE, "KO", 0, NULL, 100, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	/* the query's own errors come first */
	g_assert_null(ticker_forecast_query_with_interval(TICKER_FORECAST_PRICE, "KO", 0, "magic", 80, &error));
	g_assert_nonnull(strstr(error->message, "magic"));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/strategy/yaml", test_yaml);
	g_test_add_func("/strategy/resolve", test_resolve);
	g_test_add_func("/backtest/dividends-and-splits", test_dividends_and_splits);
	g_test_add_func("/backtest/cash-and-contributions", test_cash_and_contributions);
	g_test_add_func("/backtest/rebalancing", test_rebalancing);
	g_test_add_func("/backtest/late-listing", test_late_listing);
	g_test_add_func("/backtest/errors", test_backtest_errors);
	g_test_add_func("/projection/run", test_projection);
	g_test_add_func("/forecast/queries", test_forecast_queries);
	g_test_add_func("/forecast/intervals", test_forecast_intervals);
	return g_test_run();
}
