/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-store.c - the database: schema creation and reopening, exact round
 * trips of every market record (absent values included), transactional
 * batch writes and the fetch log.
 */

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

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

typedef struct
{
	gchar       *dir;
	gchar       *path;
	TickerStore *store;
} StoreFixture;

static void
store_setup(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;

	(void)data;
	fixture->dir = g_dir_make_tmp("ticker-store-XXXXXX", &error);
	g_assert_no_error(error);
	fixture->path = g_build_filename(fixture->dir, "nested", "ticker.db", NULL);
	fixture->store = ticker_store_new(fixture->path, &error);
	g_assert_no_error(error);
}

static void
store_teardown(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autofree gchar *nested = NULL;
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	(void)data;
	g_clear_object(&fixture->store);
	nested = g_path_get_dirname(fixture->path);
	dir = g_dir_open(nested, 0, NULL);
	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *file = g_build_filename(nested, name, NULL);
		g_unlink(file);
	}
	g_rmdir(nested);
	g_rmdir(fixture->dir);
	g_free(fixture->path);
	g_free(fixture->dir);
}

static void
test_open_and_reopen(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerStore) again = NULL;
	g_autoptr(TickerProfile) profile = NULL;
	g_autoptr(TickerProfile) back = NULL;

	(void)data;
	g_assert_cmpint(ticker_store_get_schema_version(fixture->store), ==, 6);

	profile = ticker_profile_new("O", TICKER_INSTRUMENT_KIND_EQUITY);
	ticker_profile_set_string(profile, "name", "Realty Income");
	g_assert_true(ticker_store_put_profile(fixture->store, profile, &error));

	/* a second connection sees the data and does not re-run migrations */
	again = ticker_store_new(fixture->path, &error);
	g_assert_no_error(error);
	g_assert_cmpint(ticker_store_get_schema_version(again), ==, 6);
	back = ticker_store_get_profile(again, "O", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(back->name, ==, "Realty Income");
}

static void
test_profiles(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerProfile) fund = NULL;
	g_autoptr(TickerProfile) back = NULL;
	g_auto(GStrv) symbols = NULL;

	(void)data;
	fund = ticker_profile_new("SCHD", TICKER_INSTRUMENT_KIND_FUND);
	fund->fund_kind = TICKER_FUND_KIND_ETF;
	ticker_profile_set_string(fund, "name", "Schwab US Dividend Equity ETF");
	ticker_profile_set_string(fund, "cusip", "808524797");
	g_assert_true(ticker_store_put_profile(fixture->store, fund, &error));
	/* replacing keeps one row and the new values */
	ticker_profile_set_string(fund, "name", "Schwab US Dividend Equity");
	g_assert_true(ticker_store_put_profile(fixture->store, fund, &error));

	back = ticker_store_get_profile(fixture->store, "SCHD", &error);
	g_assert_no_error(error);
	g_assert_cmpint(back->kind, ==, TICKER_INSTRUMENT_KIND_FUND);
	g_assert_cmpstr(back->name, ==, "Schwab US Dividend Equity");
	g_assert_cmpstr(back->cusip, ==, "808524797");
	g_assert_null(back->sector);

	symbols = ticker_store_list_symbols(fixture->store, &error);
	g_assert_cmpuint(g_strv_length(symbols), ==, 1);

	g_assert_null(ticker_store_get_profile(fixture->store, "NOPE", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

static void
test_quotes(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerQuote) quote = NULL;
	g_autoptr(TickerQuote) back = NULL;
	TickerDecimal extreme = TICKER_DECIMAL_INIT(G_MAXINT64);

	(void)data;
	quote = ticker_quote_new("BIG", "EUR", &extreme);
	ticker_quote_set_provider(quote, "test");
	g_assert_true(ticker_store_put_quote(fixture->store, quote, &error));
	back = ticker_store_get_quote(fixture->store, "BIG", &error);
	g_assert_no_error(error);

	/* the exact value at the edge of the range, and absences, survive */
	g_assert_cmpint(back->price.units, ==, G_MAXINT64);
	g_assert_cmpstr(back->currency, ==, "EUR");
	g_assert_false(back->has_previous_close);
	g_assert_false(back->has_range);
	g_assert_cmpint(back->volume, ==, -1);
	g_assert_cmpint(back->market_time, ==, 0);
	g_assert_cmpint(back->fetched_at, ==, quote->fetched_at);
	g_assert_cmpstr(back->provider, ==, "test");
}

static void
test_bars_and_transactions(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerProvider) demo = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(TickerBarSeries) back = NULL;
	g_autoptr(TickerBarSeries) empty = NULL;
	g_autoptr(GPtrArray) splits = NULL;
	g_autoptr(GPtrArray) saved = NULL;
	TickerTestWait wait;
	TickerSplit *bad;
	guint n;

	(void)data;
	demo = TICKER_PROVIDER(ticker_demo_provider_new(ticker_day_from_ymd(2026, 12, 2)));
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_history_async(demo, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	bars = ticker_provider_fetch_history_finish(demo, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	n = ticker_bar_series_get_n_bars(bars);

	/* thousands of bars in one transaction; a second write replaces */
	g_assert_true(ticker_store_put_bars(fixture->store, bars, &error));
	g_assert_true(ticker_store_put_bars(fixture->store, bars, &error));
	back = ticker_store_get_bars(fixture->store, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(back), ==, n);
	assert_bars_equal(ticker_bar_series_get_bar(back, 0), ticker_bar_series_get_bar(bars, 0));
	assert_bars_equal(ticker_bar_series_get_bar(back, n - 1), ticker_bar_series_get_bar(bars, n - 1));
	g_assert_cmpstr(back->provider, ==, "demo");
	g_clear_pointer(&back, ticker_bar_series_unref);

	back = ticker_store_get_bars(fixture->store, "KO", ticker_day_from_ymd(2026, 11, 30),
		ticker_day_from_ymd(2026, 12, 1), &error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(back), ==, 2);

	empty = ticker_store_get_bars(fixture->store, "NONE", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(empty), ==, 0);

	/* a batch with one bad row saves nothing (CHECK numerator > 0) */
	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	g_ptr_array_add(splits, ticker_split_new("AAPL", ticker_day_from_ymd(2014, 6, 9), 7, 1));
	bad = ticker_split_new("AAPL", ticker_day_from_ymd(2020, 8, 31), 4, 1);
	bad->numerator = 0;
	g_ptr_array_add(splits, bad);
	g_assert_false(ticker_store_put_splits(fixture->store, splits, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_STORE);
	g_clear_error(&error);
	saved = ticker_store_get_splits(fixture->store, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(saved->len, ==, 0);

	/* and the store still works after the rollback */
	g_ptr_array_remove_index(splits, 1);
	g_assert_true(ticker_store_put_splits(fixture->store, splits, &error));
	g_clear_pointer(&saved, g_ptr_array_unref);
	saved = ticker_store_get_splits(fixture->store, "AAPL", &error);
	g_assert_cmpuint(saved->len, ==, 1);
	g_assert_cmpuint(((TickerSplit *)g_ptr_array_index(saved, 0))->numerator, ==, 7);
}

static void
test_dividends(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(GPtrArray) back = NULL;
	TickerDividend *regular;
	TickerDividend *special;
	TickerDividend *d;
	TickerDecimal amount;
	TickerDay ex;

	(void)data;
	ex = ticker_day_from_ymd(2026, 6, 15);
	g_assert_true(ticker_decimal_parse("0.255", &amount, NULL));
	regular = ticker_dividend_new("MAIN", NULL, ex, &amount);
	regular->pay_day = ex + 14;
	regular->declared_day = ex - 28;
	regular->frequency = TICKER_DIVIDEND_FREQUENCY_MONTHLY;
	g_assert_true(ticker_decimal_parse("0.30", &amount, NULL));
	/* a special on the same ex-day is a second record, not a replacement */
	special = ticker_dividend_new("MAIN", NULL, ex, &amount);
	special->kind = TICKER_DIVIDEND_KIND_SPECIAL;

	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	g_ptr_array_add(dividends, special);
	g_ptr_array_add(dividends, regular);
	g_assert_true(ticker_store_put_dividends(fixture->store, dividends, &error));

	back = ticker_store_get_dividends(fixture->store, "MAIN", TICKER_DAY_NONE, TICKER_DAY_NONE,
		&error);
	g_assert_no_error(error);
	g_assert_cmpuint(back->len, ==, 2);
	d = g_ptr_array_index(back, 0);
	g_assert_cmpint(d->kind, ==, TICKER_DIVIDEND_KIND_REGULAR);
	g_assert_cmpint(d->amount.units, ==, 255000);
	g_assert_cmpint(d->pay_day, ==, ex + 14);
	g_assert_cmpint(d->record_day, ==, TICKER_DAY_NONE);
	g_assert_cmpint(d->frequency, ==, TICKER_DIVIDEND_FREQUENCY_MONTHLY);
	d = g_ptr_array_index(back, 1);
	g_assert_cmpint(d->kind, ==, TICKER_DIVIDEND_KIND_SPECIAL);
	g_assert_cmpint(d->pay_day, ==, TICKER_DAY_NONE);
	g_clear_pointer(&back, g_ptr_array_unref);

	back = ticker_store_get_dividends(fixture->store, "MAIN", ex + 1, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(back->len, ==, 0);
}

static void
test_fundamentals_and_metrics(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerFundamentals) first = NULL;
	g_autoptr(TickerFundamentals) second = NULL;
	g_autoptr(TickerFundamentals) back = NULL;
	g_autoptr(TickerMetricSeries) eps = NULL;
	g_autoptr(TickerMetricSeries) eps_back = NULL;
	TickerMetricPoint point = { 0 };
	gdouble value;

	(void)data;
	first = ticker_fundamentals_new("KO");
	ticker_fundamentals_set(first, TICKER_METRIC_PE_TTM, 24.0);
	ticker_fundamentals_set(first, TICKER_METRIC_BETA, 0.6);
	g_assert_true(ticker_store_put_fundamentals(fixture->store, first, &error));

	/* a newer snapshot without beta must not keep the old beta */
	second = ticker_fundamentals_new("KO");
	second->as_of = ticker_day_from_ymd(2026, 12, 1);
	ticker_fundamentals_set(second, TICKER_METRIC_PE_TTM, 25.0);
	g_assert_true(ticker_store_put_fundamentals(fixture->store, second, &error));
	back = ticker_store_get_fundamentals(fixture->store, "KO", &error);
	g_assert_no_error(error);
	g_assert_true(ticker_fundamentals_get(back, TICKER_METRIC_PE_TTM, &value));
	g_assert_cmpfloat(value, ==, 25.0);
	g_assert_false(ticker_fundamentals_get(back, TICKER_METRIC_BETA, NULL));
	g_assert_cmpint(back->as_of, ==, second->as_of);

	g_assert_null(ticker_store_get_fundamentals(fixture->store, "PEP", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	eps = ticker_metric_series_new("KO", "eps_diluted", "USD/shares");
	point.period_end = ticker_day_from_ymd(2025, 12, 31);
	point.fiscal_year = 2025;
	g_strlcpy(point.fiscal_period, "FY", sizeof point.fiscal_period);
	point.value = 2.47;
	point.filed = TICKER_DAY_NONE;
	ticker_metric_series_add(eps, &point);
	g_assert_true(ticker_store_put_metric_series(fixture->store, eps, &error));
	eps_back = ticker_store_get_metric_series(fixture->store, "KO", "eps_diluted", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_metric_series_get_n_points(eps_back), ==, 1);
	g_assert_cmpfloat(ticker_metric_series_get_point(eps_back, 0)->value, ==, 2.47);
	g_assert_cmpint(ticker_metric_series_get_point(eps_back, 0)->filed, ==, TICKER_DAY_NONE);
	g_assert_cmpstr(eps_back->unit, ==, "USD/shares");
}

static void
test_fetch_log(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *provider = NULL;
	gint64 before;
	gint64 when;

	(void)data;
	g_assert_cmpint(ticker_store_get_fetch_time(fixture->store, "O",
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS, NULL), ==, 0);
	before = g_get_real_time();
	g_assert_true(ticker_store_note_fetch(fixture->store, "O",
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS, "demo", &error));
	when = ticker_store_get_fetch_time(fixture->store, "O", TICKER_PROVIDER_CAPABILITY_DIVIDENDS,
		&provider);
	g_assert_cmpint(when, >=, before);
	g_assert_cmpstr(provider, ==, "demo");
	/* per capability */
	g_assert_cmpint(ticker_store_get_fetch_time(fixture->store, "O",
		TICKER_PROVIDER_CAPABILITY_QUOTE, NULL), ==, 0);
}

/* a bar series of @symbol from @provider: three days */
static TickerBarSeries *
bars_from(
	const gchar *symbol,
	const gchar *provider,
	gint64       units
){
	TickerBarSeries *series = ticker_bar_series_new(symbol, NULL, TICKER_BAR_INTERVAL_DAY);
	TickerDay day;

	ticker_bar_series_set_provider(series, provider);
	for (day = ticker_day_from_ymd(2026, 11, 30); day <= ticker_day_from_ymd(2026, 12, 2); day++) {
		TickerBar bar = { 0 };

		bar.day = day;
		bar.close.units = units;
		bar.open = bar.high = bar.low = bar.adj_close = bar.close;
		ticker_bar_series_add(series, &bar);
	}
	return series;
}

/* forgetting a provider drops its data and fetch record, nobody else's */
static void
test_forget_provider(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerBarSeries) demo = bars_from("VICI", "demo", 32400000);
	g_autoptr(TickerBarSeries) real = bars_from("MO", "yahoo", 77340000);
	g_autoptr(TickerBarSeries) left = NULL;

	(void)data;
	/* nothing to forget: 0, and a no-op */
	g_assert_cmpint(ticker_store_forget_provider(fixture->store, "demo", &error), ==, 0);
	g_assert_no_error(error);

	g_assert_true(ticker_store_put_bars(fixture->store, demo, &error));
	g_assert_true(ticker_store_put_bars(fixture->store, real, &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "VICI", TICKER_PROVIDER_CAPABILITY_HISTORY, "demo", &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "VICI", TICKER_PROVIDER_CAPABILITY_SPLITS, "demo", &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "MO", TICKER_PROVIDER_CAPABILITY_HISTORY, "yahoo", &error));
	g_assert_no_error(error);

	g_assert_cmpint(ticker_store_forget_provider(fixture->store, "demo", &error), ==, 2);
	g_assert_no_error(error);
	left = ticker_store_get_bars(fixture->store, "VICI", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(left != NULL ? ticker_bar_series_get_n_bars(left) : 0, ==, 0);
	g_clear_pointer(&left, ticker_bar_series_unref);
	g_assert_cmpint(ticker_store_get_fetch_time(fixture->store, "VICI", TICKER_PROVIDER_CAPABILITY_HISTORY, NULL),
		==, 0);
	/* another provider's data stays */
	left = ticker_store_get_bars(fixture->store, "MO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(left), ==, 3);
	g_assert_cmpint(ticker_store_get_fetch_time(fixture->store, "MO", TICKER_PROVIDER_CAPABILITY_HISTORY, NULL),
		>, 0);
	/* again: nothing left */
	g_assert_cmpint(ticker_store_forget_provider(fixture->store, "demo", &error), ==, 0);
}

/* a context opened with demo mode off forgets the demo market's cached
 * data (and derived fundamentals); with it on, keeps it */
static void
test_context_forgets_demo(
	StoreFixture  *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerBarSeries) demo = bars_from("VICI", "demo", 32400000);
	guint pass;

	(void)data;
	g_assert_true(ticker_store_put_bars(fixture->store, demo, &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "VICI", TICKER_PROVIDER_CAPABILITY_HISTORY, "demo", &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "VICI", TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS, "derived",
		&error));
	g_assert_no_error(error);
	g_clear_object(&fixture->store);

	for (pass = 0; pass < 2; pass++) {
		g_autoptr(TickerConfig) config = ticker_config_new();
		g_autoptr(TickerContext) context = NULL;
		g_autoptr(TickerStore) store = NULL;

		/* first with demo on: kept; then off: forgotten */
		ticker_config_set_database(config, fixture->path);
		ticker_config_set_demo(config, pass == 0);
		if (pass == 1)
			g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "forgot 1 cached fetches from the demo market*");
		context = ticker_context_new(config, &error);
		g_assert_no_error(error);
		g_test_assert_expected_messages();
		g_clear_object(&context);
		store = ticker_store_new(fixture->path, &error);
		g_assert_no_error(error);
		g_assert_cmpint(ticker_store_get_fetch_time(store, "VICI", TICKER_PROVIDER_CAPABILITY_HISTORY, NULL) > 0,
			==, pass == 0);
		g_assert_cmpint(ticker_store_get_fetch_time(store, "VICI", TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS, NULL) > 0,
			==, pass == 0);
	}
	fixture->store = ticker_store_new(fixture->path, &error);
}

static void
test_unwritable_path(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerStore) store = NULL;

	store = ticker_store_new("/proc/libreticker/ticker.db", &error);
	g_assert_null(store);
	g_assert_true(g_error_matches(error, TICKER_ERROR, TICKER_ERROR_IO) ||
		g_error_matches(error, TICKER_ERROR, TICKER_ERROR_STORE));
}

static void
test_memory(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerStore) store = NULL;

	store = ticker_store_new(":memory:", &error);
	g_assert_no_error(error);
	g_assert_cmpint(ticker_store_get_schema_version(store), ==, 6);
}

#define ADD(path, func) \
	g_test_add(path, StoreFixture, NULL, store_setup, func, store_teardown)

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	ADD("/store/open-and-reopen", test_open_and_reopen);
	ADD("/store/profiles", test_profiles);
	ADD("/store/quotes", test_quotes);
	ADD("/store/bars-and-transactions", test_bars_and_transactions);
	ADD("/store/dividends", test_dividends);
	ADD("/store/fundamentals-and-metrics", test_fundamentals_and_metrics);
	ADD("/store/fetch-log", test_fetch_log);
	ADD("/store/forget-provider", test_forget_provider);
	ADD("/store/context-forgets-demo", test_context_forgets_demo);
	g_test_add_func("/store/unwritable-path", test_unwritable_path);
	g_test_add_func("/store/memory", test_memory);

	return g_test_run();
}
