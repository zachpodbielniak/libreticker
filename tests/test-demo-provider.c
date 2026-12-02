/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-demo-provider.c - the synthetic market: deterministic, and with the
 * features dashboards and analytics need to be exercised against (a
 * dividend cut, specials, a split, rate-driven cash yields, an announced
 * future payment).
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

/* a fixed anchor: Wednesday 2026-12-02 */
#define ANCHOR (ticker_day_from_ymd(2026, 12, 2))

/* field-by-field: TickerBar has padding, so memcmp would compare garbage */
static void
assert_bars_equal(
	const TickerBar *a,
	const TickerBar *b
){
	g_assert_cmpint(a->day, ==, b->day);
	g_assert_cmpint(a->open.units, ==, b->open.units);
	g_assert_cmpint(a->high.units, ==, b->high.units);
	g_assert_cmpint(a->low.units, ==, b->low.units);
	g_assert_cmpint(a->close.units, ==, b->close.units);
	g_assert_cmpint(a->adj_close.units, ==, b->adj_close.units);
	g_assert_cmpint(a->volume, ==, b->volume);
}

static TickerBarSeries *
history(
	TickerProvider *provider,
	const gchar    *symbol
){
	TickerTestWait wait;
	TickerBarSeries *bars;
	GError *error;

	error = NULL;
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_history_async(provider, symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	bars = ticker_provider_fetch_history_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	return bars;
}

static GPtrArray *
dividends(
	TickerProvider *provider,
	const gchar    *symbol
){
	TickerTestWait wait;
	GPtrArray *result;
	GError *error;

	error = NULL;
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_dividends_async(provider, symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_dividends_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	return result;
}

/* the sum of regular adjusted dividends with ex-days in @year */
static gdouble
regular_in_year(
	GPtrArray *all,
	gint       year
){
	gdouble total;
	guint i;

	total = 0.0;
	for (i = 0; i < all->len; i++) {
		TickerDividend *d;
		gint y;

		d = g_ptr_array_index(all, i);
		ticker_day_get_ymd(d->ex_day, &y, NULL, NULL);
		if (y == year && d->kind == TICKER_DIVIDEND_KIND_REGULAR)
			total += ticker_decimal_to_double(&d->adjusted_amount);
	}
	return total;
}

static void
test_deterministic(
	void
){
	g_autoptr(TickerProvider) a = NULL;
	g_autoptr(TickerProvider) b = NULL;
	g_autoptr(TickerBarSeries) x = NULL;
	g_autoptr(TickerBarSeries) y = NULL;
	guint n;
	guint i;

	a = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	b = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	x = history(a, "KO");
	y = history(b, "ko");
	n = ticker_bar_series_get_n_bars(x);
	g_assert_cmpuint(n, ==, ticker_bar_series_get_n_bars(y));
	g_assert_cmpuint(n, >, 5000);
	for (i = 0; i < n; i++)
		assert_bars_equal(ticker_bar_series_get_bar(x, i), ticker_bar_series_get_bar(y, i));

	/* the history ends on the anchor and at the advertised price */
	g_assert_cmpint(ticker_bar_series_get_bar(x, n - 1)->day, ==, ANCHOR);
	g_assert_cmpint(ticker_bar_series_get_bar(x, n - 1)->close.units, ==, 70200000);
	g_assert_cmpstr(x->provider, ==, "demo");
}

static void
test_bars_sane(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_auto(GStrv) symbols = NULL;
	guint s;

	provider = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	symbols = ticker_demo_provider_list_symbols(TICKER_DEMO_PROVIDER(provider));
	g_assert_cmpuint(g_strv_length(symbols), >=, 20);
	for (s = 0; symbols[s] != NULL; s++) {
		g_autoptr(TickerBarSeries) bars = NULL;
		guint i;

		bars = history(provider, symbols[s]);
		g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), >, 100);
		for (i = 0; i < ticker_bar_series_get_n_bars(bars); i++) {
			const TickerBar *bar;

			bar = ticker_bar_series_get_bar(bars, i);
			g_assert_cmpint(ticker_day_get_weekday(bar->day), <=, 5);
			g_assert_cmpint(bar->low.units, <=, bar->close.units);
			g_assert_cmpint(bar->high.units, >=, bar->close.units);
			g_assert_cmpint(bar->close.units, >, 0);
			g_assert_cmpint(bar->adj_close.units, >, 0);
			if (i > 0)
				g_assert_cmpint(bar->day, >, ticker_bar_series_get_bar(bars, i - 1)->day);
		}
	}
}

static void
test_split_restated(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(GPtrArray) all = NULL;
	const TickerBar *before;
	const TickerBar *after;
	TickerDay split;
	guint i;

	provider = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	bars = history(provider, "SCHD");
	split = ticker_day_from_ymd(2024, 10, 11);
	before = ticker_bar_series_find(bars, split - 1, TRUE);
	after = ticker_bar_series_find(bars, split, FALSE);
	g_assert_nonnull(before);
	g_assert_nonnull(after);
	/* traded prices jump by ~3x across the split; adjusted ones do not */
	g_assert_cmpfloat(ticker_decimal_to_double(&before->close) / ticker_decimal_to_double(&after->close), >, 2.7);
	g_assert_cmpfloat(ticker_decimal_to_double(&before->adj_close) / ticker_decimal_to_double(&after->adj_close), <, 1.2);

	/* pre-split dividends are paid per old share: raw = 3 x adjusted */
	all = dividends(provider, "SCHD");
	for (i = 0; i < all->len; i++) {
		TickerDividend *d;

		d = g_ptr_array_index(all, i);
		if (d->ex_day < split)
			g_assert_cmpfloat(fabs(ticker_decimal_to_double(&d->amount) -
				3.0 * ticker_decimal_to_double(&d->adjusted_amount)), <, 0.0002);
		else
			g_assert_cmpint(d->amount.units, ==, ((d->adjusted_amount.units + 50) / 100) * 100);
	}
}

static void
test_dividend_shapes(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) ko = NULL;
	g_autoptr(GPtrArray) et = NULL;
	g_autoptr(GPtrArray) main_ = NULL;
	g_autoptr(GPtrArray) spaxx = NULL;
	g_autoptr(GPtrArray) index = NULL;
	TickerDividend *last;
	guint specials;
	gint year;
	guint i;

	provider = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));

	/* an aristocrat: every full year pays more than the one before */
	ko = dividends(provider, "KO");
	for (year = 2007; year <= 2025; year++)
		g_assert_cmpfloat(regular_in_year(ko, year), >, regular_in_year(ko, year - 1));

	/* ET cut its payout in late 2020 */
	et = dividends(provider, "ET");
	g_assert_cmpfloat(regular_in_year(et, 2021), <, regular_in_year(et, 2019) * 0.7);

	/* MAIN pays specials twice a year, except 2020 and 2021 */
	main_ = dividends(provider, "MAIN");
	specials = 0;
	for (i = 0; i < main_->len; i++) {
		TickerDividend *d;
		gint y;

		d = g_ptr_array_index(main_, i);
		ticker_day_get_ymd(d->ex_day, &y, NULL, NULL);
		if (d->kind == TICKER_DIVIDEND_KIND_SPECIAL) {
			specials++;
			g_assert_true(y != 2020 && y != 2021);
			g_assert_cmpint(d->frequency, ==, TICKER_DIVIDEND_FREQUENCY_IRREGULAR);
		}
	}
	g_assert_cmpuint(specials, >, 20);

	/* the next payment is announced: ex after the anchor, declared before */
	last = g_ptr_array_index(ko, ko->len - 1);
	if (last->ex_day > ANCHOR)
		g_assert_cmpint(last->declared_day, <=, ANCHOR);
	for (i = 0; i < ko->len; i++) {
		TickerDividend *d;

		d = g_ptr_array_index(ko, i);
		g_assert_cmpint(d->pay_day, >, d->ex_day);
		g_assert_cmpint(d->declared_day, <, d->ex_day);
		g_assert_cmpint(d->record_day, >=, d->ex_day);
		g_assert_cmpint(ticker_day_get_weekday(d->pay_day), <=, 5);
	}

	/* the money market follows rates: near nothing in 2012, ~5% in 2024 */
	spaxx = dividends(provider, "SPAXX");
	g_assert_cmpfloat(regular_in_year(spaxx, 2012), <, 0.001);
	g_assert_cmpfloat(regular_in_year(spaxx, 2024), >, 0.045);

	/* an index pays nothing */
	index = dividends(provider, "^GSPC");
	g_assert_cmpuint(index->len, ==, 0);
}

static void
test_fundamentals_and_metrics(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(TickerFundamentals) f = NULL;
	g_autoptr(TickerMetricSeries) dps = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	gdouble yield;
	gdouble payout;

	provider = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_fundamentals_async(provider, "O", NULL, ticker_test_wait_callback, &wait);
	f = ticker_provider_fetch_fundamentals_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_true(ticker_fundamentals_get(f, TICKER_METRIC_DIVIDEND_YIELD, &yield));
	g_assert_cmpfloat(yield, >, 0.04);
	g_assert_cmpfloat(yield, <, 0.08);
	g_assert_true(ticker_fundamentals_get(f, TICKER_METRIC_PAYOUT_RATIO, &payout));
	g_assert_cmpfloat(payout, >, 0.5);

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_metric_async(provider, "KO", "dividends_per_share", NULL,
		ticker_test_wait_callback, &wait);
	dps = ticker_provider_fetch_metric_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_metric_series_get_n_points(dps), ==, 2025 - 2006 + 1);
}

static void
test_unknown_and_search(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) hits = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	TickerProfile *profile;

	provider = TICKER_PROVIDER(ticker_demo_provider_new(ANCHOR));
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_profile_async(provider, "NOTREAL", NULL, ticker_test_wait_callback, &wait);
	profile = ticker_provider_fetch_profile_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_null(profile);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);

	ticker_test_wait_init(&wait);
	ticker_provider_search_async(provider, "vanguard", 0, NULL, ticker_test_wait_callback, &wait);
	hits = ticker_provider_search_finish(provider, ticker_test_wait_run(&wait), NULL);
	ticker_test_wait_clear(&wait);
	g_assert_cmpuint(hits->len, ==, 3);
}

/* an anchor on a weekend ends the market on the Friday before */
static void
test_weekend_anchor(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	TickerDay saturday;

	saturday = ticker_day_from_ymd(2026, 11, 28);
	provider = TICKER_PROVIDER(ticker_demo_provider_new(saturday));
	bars = history(provider, "VOO");
	g_assert_cmpint(ticker_bar_series_get_bar(bars, ticker_bar_series_get_n_bars(bars) - 1)->day,
		==, saturday - 1);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/demo/deterministic", test_deterministic);
	g_test_add_func("/demo/bars-sane", test_bars_sane);
	g_test_add_func("/demo/split", test_split_restated);
	g_test_add_func("/demo/dividends", test_dividend_shapes);
	g_test_add_func("/demo/fundamentals", test_fundamentals_and_metrics);
	g_test_add_func("/demo/unknown-and-search", test_unknown_and_search);
	g_test_add_func("/demo/weekend-anchor", test_weekend_anchor);

	return g_test_run();
}
