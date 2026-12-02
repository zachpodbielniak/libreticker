/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-providers.c - the provider contract (unsupported operations,
 * cancellation, callback ordering) and the fixture provider's parsing of
 * well-formed and broken files.
 */

#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

/* ---------------------------------------------------------------------------
 * A provider that only knows quotes, to test missing operations
 * ------------------------------------------------------------------------- */

#define TEST_TYPE_QUOTE_ONLY (test_quote_only_get_type())
G_DECLARE_FINAL_TYPE(TestQuoteOnly, test_quote_only, TEST, QUOTE_ONLY, TickerLocalProvider)

struct _TestQuoteOnly
{
	TickerLocalProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(TestQuoteOnly, test_quote_only, TICKER_TYPE_LOCAL_PROVIDER)

static TickerQuote *
quote_only_lookup(
	TickerLocalProvider  *self,
	const gchar          *symbol,
	GError              **error
){
	TickerDecimal one = TICKER_DECIMAL_INIT(1000000);

	(void)self;
	if (g_strcmp0(symbol, "FAIL") == 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_NETWORK, "down");
		return NULL;
	}
	if (g_strcmp0(symbol, "ONE") != 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "unknown");
		return NULL;
	}
	return ticker_quote_new(symbol, NULL, &one);
}

static void
test_quote_only_class_init(
	TestQuoteOnlyClass *klass
){
	TICKER_LOCAL_PROVIDER_CLASS(klass)->lookup_quote = quote_only_lookup;
}

static void
test_quote_only_init(
	TestQuoteOnly *self
){
	(void)self;
}

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static TickerProvider *
fixture_provider(
	void
){
	g_autofree gchar *dir = NULL;

	dir = ticker_test_fixture_path("market", NULL);
	return TICKER_PROVIDER(ticker_fixture_provider_new(dir));
}

static GPtrArray *
fetch_quotes(
	TickerProvider       *provider,
	const gchar * const  *symbols,
	GError              **error
){
	TickerTestWait wait;
	GPtrArray *quotes;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_quotes_async(provider, symbols, NULL, ticker_test_wait_callback, &wait);
	quotes = ticker_provider_fetch_quotes_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return quotes;
}

static GPtrArray *
fetch_dividends(
	TickerProvider  *provider,
	const gchar     *symbol,
	TickerDay        from,
	TickerDay        to,
	GError         **error
){
	TickerTestWait wait;
	GPtrArray *dividends;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_dividends_async(provider, symbol, from, to, NULL,
		ticker_test_wait_callback, &wait);
	dividends = ticker_provider_fetch_dividends_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return dividends;
}

/* ---------------------------------------------------------------------------
 * The contract
 * ------------------------------------------------------------------------- */

static void
test_capabilities(
	void
){
	g_autoptr(TickerProvider) fixture = NULL;
	g_autoptr(TickerProvider) quotes = NULL;

	fixture = fixture_provider();
	g_assert_cmpstr(ticker_provider_get_name(fixture), ==, "fixture");
	g_assert_true(ticker_provider_has_capability(fixture,
		TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_DIVIDENDS |
		TICKER_PROVIDER_CAPABILITY_SEARCH | TICKER_PROVIDER_CAPABILITY_METRICS));

	quotes = g_object_new(TEST_TYPE_QUOTE_ONLY, "name", "quote-only", NULL);
	g_assert_cmpint(ticker_provider_get_capabilities(quotes), ==, TICKER_PROVIDER_CAPABILITY_QUOTE);
	g_assert_cmpstr(ticker_provider_get_label(quotes), ==, "quote-only");
}

static void
test_unsupported(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) dividends = NULL;
	TickerTestWait wait;
	TickerProfile *profile;

	provider = g_object_new(TEST_TYPE_QUOTE_ONLY, "name", "quote-only", NULL);
	dividends = fetch_dividends(provider, "ONE", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_null(dividends);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_assert_nonnull(strstr(error->message, "quote-only"));
	g_clear_error(&error);

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_profile_async(provider, "ONE", NULL, ticker_test_wait_callback, &wait);
	profile = ticker_provider_fetch_profile_finish(provider, ticker_test_wait_run(&wait), &error);
	g_assert_null(profile);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	ticker_test_wait_clear(&wait);
}

static void
test_quotes_skip_unknown(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *mixed[] = { "ONE", "NOPE", NULL };
	const gchar *failing[] = { "ONE", "FAIL", NULL };

	provider = g_object_new(TEST_TYPE_QUOTE_ONLY, "name", "quote-only", NULL);
	quotes = fetch_quotes(provider, mixed, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(quotes->len, ==, 1);
	g_clear_pointer(&quotes, g_ptr_array_unref);

	/* a real failure fails the request: never a silently partial result */
	quotes = fetch_quotes(provider, failing, &error);
	g_assert_null(quotes);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NETWORK);
}

static void
test_cancelled(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GCancellable) cancellable = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	const gchar *symbols[] = { "O", NULL };

	provider = fixture_provider();
	cancellable = g_cancellable_new();
	g_cancellable_cancel(cancellable);
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_quotes_async(provider, symbols, cancellable, ticker_test_wait_callback,
		&wait);
	g_assert_null(ticker_provider_fetch_quotes_finish(provider, ticker_test_wait_run(&wait), &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	ticker_test_wait_clear(&wait);
}

/* ---------------------------------------------------------------------------
 * The fixture provider
 * ------------------------------------------------------------------------- */

static void
test_fixture_quotes(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbols[] = { "o", "KO", "SCHD", "MISSING", NULL };
	TickerQuote *o;
	TickerQuote *ko;
	TickerQuote *schd;

	provider = fixture_provider();
	quotes = fetch_quotes(provider, symbols, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(quotes->len, ==, 3);

	o = g_ptr_array_index(quotes, 0);
	g_assert_cmpstr(o->symbol, ==, "O");
	g_assert_cmpint(o->price.units, ==, 57310000);
	g_assert_true(o->has_previous_close);
	g_assert_true(o->has_range);
	g_assert_cmpint(o->volume, ==, 3400000);
	g_assert_cmpstr(o->provider, ==, "fixture");

	/* a single bar: the quote has no previous close */
	ko = g_ptr_array_index(quotes, 1);
	g_assert_cmpint(ko->price.units, ==, 70200000);
	g_assert_false(ko->has_previous_close);

	/* no quote section: the last two bars give price and previous close */
	schd = g_ptr_array_index(quotes, 2);
	g_assert_cmpint(schd->price.units, ==, 27250000);
	g_assert_cmpint(schd->previous_close.units, ==, 27100000);
	g_assert_cmpint(schd->market_time, ==, ticker_day_to_unix_usec(ticker_day_from_ymd(2026, 11, 26)));
}

static void
test_fixture_history(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;

	provider = fixture_provider();
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_history_async(provider, "O", ticker_day_from_ymd(2026, 11, 25),
		ticker_day_from_ymd(2026, 11, 26), NULL, ticker_test_wait_callback, &wait);
	bars = ticker_provider_fetch_history_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 2);
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 0)->volume, ==, 3100000);
	g_clear_pointer(&bars, ticker_bar_series_unref);

	/* adj_close and volume default when the compact form leaves them out */
	ticker_test_wait_init(&wait);
	ticker_provider_fetch_history_async(provider, "SCHD", TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	bars = ticker_provider_fetch_history_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 0)->adj_close.units, ==, 27100000);
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 0)->volume, ==, -1);
}

static void
test_fixture_dividends(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(GError) error = NULL;
	TickerDividend *d;

	provider = fixture_provider();
	dividends = fetch_dividends(provider, "O", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(dividends->len, ==, 5);

	/* sorted by ex-day although the file is not */
	d = g_ptr_array_index(dividends, 0);
	g_assert_cmpint(d->kind, ==, TICKER_DIVIDEND_KIND_SPECIAL);
	d = g_ptr_array_index(dividends, 1);
	g_assert_cmpint(d->ex_day, ==, ticker_day_from_ymd(2026, 7, 31));
	g_assert_cmpint(d->record_day, ==, TICKER_DAY_NONE);
	d = g_ptr_array_index(dividends, 2);
	g_assert_cmpint(d->declared_day, ==, ticker_day_from_ymd(2026, 8, 12));
	g_assert_cmpint(d->record_day, ==, ticker_day_from_ymd(2026, 8, 29));
	g_assert_cmpint(d->pay_day, ==, ticker_day_from_ymd(2026, 9, 15));
	g_assert_cmpint(d->frequency, ==, TICKER_DIVIDEND_FREQUENCY_MONTHLY);
	g_assert_cmpint(d->amount.units, ==, 269000);
	g_clear_pointer(&dividends, g_ptr_array_unref);

	/* an ex-day range, inclusive at both ends */
	dividends = fetch_dividends(provider, "O", ticker_day_from_ymd(2026, 9, 30),
		ticker_day_from_ymd(2026, 10, 31), &error);
	g_assert_cmpuint(dividends->len, ==, 2);
	g_clear_pointer(&dividends, g_ptr_array_unref);

	/* a symbol with no dividends is an empty history, not an error */
	dividends = fetch_dividends(provider, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(dividends->len, ==, 0);
}

static void
test_fixture_details(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerProfile) profile = NULL;
	g_autoptr(TickerMetricSeries) eps = NULL;
	g_autoptr(TickerMetricSeries) missing = NULL;
	g_autoptr(TickerFundamentals) fundamentals = NULL;
	g_autoptr(GPtrArray) splits = NULL;
	TickerTestWait wait;
	gdouble value;

	provider = fixture_provider();

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_profile_async(provider, "SCHD", NULL, ticker_test_wait_callback, &wait);
	profile = ticker_provider_fetch_profile_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpint(profile->kind, ==, TICKER_INSTRUMENT_KIND_FUND);
	g_assert_cmpstr(profile->exchange, ==, "NYSE Arca");

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_splits_async(provider, "SCHD", TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	splits = ticker_provider_fetch_splits_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpuint(splits->len, ==, 1);
	g_assert_cmpuint(((TickerSplit *)g_ptr_array_index(splits, 0))->numerator, ==, 3);

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_fundamentals_async(provider, "O", NULL, ticker_test_wait_callback, &wait);
	fundamentals = ticker_provider_fetch_fundamentals_finish(provider, ticker_test_wait_run(&wait),
		&error);
	ticker_test_wait_clear(&wait);
	g_assert_true(ticker_fundamentals_get(fundamentals, TICKER_METRIC_DIVIDEND_YIELD, &value));
	g_assert_cmpfloat(value, ==, 0.0564);
	g_assert_cmpint(fundamentals->as_of, ==, ticker_day_from_ymd(2026, 11, 27));

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_metric_async(provider, "O", "eps_diluted", NULL,
		ticker_test_wait_callback, &wait);
	eps = ticker_provider_fetch_metric_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpuint(ticker_metric_series_get_n_points(eps), ==, 2);
	g_assert_cmpint(ticker_metric_series_get_point(eps, 1)->fiscal_year, ==, 2025);
	g_assert_cmpstr(eps->unit, ==, "USD/shares");

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_metric_async(provider, "O", "revenue", NULL,
		ticker_test_wait_callback, &wait);
	missing = ticker_provider_fetch_metric_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_null(missing);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

static void
test_fixture_broken(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbols[] = { "BROKEN", NULL };

	provider = fixture_provider();
	dividends = fetch_dividends(provider, "BROKEN", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_null(dividends);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_assert_nonnull(strstr(error->message, "BROKEN.yaml"));
	g_assert_nonnull(strstr(error->message, "amount"));
	g_clear_error(&error);

	/* a broken file fails a quote request too: a parse error is not "unknown" */
	quotes = fetch_quotes(provider, symbols, &error);
	g_assert_null(quotes);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);

	/* a bad enum names the accepted values */
	dividends = fetch_dividends(provider, "BADENUM", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_assert_nonnull(strstr(error->message, "fortnightly"));
	g_assert_nonnull(strstr(error->message, "quarterly"));
	g_clear_error(&error);

	/* the other files are unaffected */
	dividends = fetch_dividends(provider, "SCHD", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
}

static void
test_fixture_search(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) hits = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	TickerSearchHit *first;

	provider = fixture_provider();
	ticker_test_wait_init(&wait);
	ticker_provider_search_async(provider, "o", 10, NULL, ticker_test_wait_callback, &wait);
	hits = ticker_provider_search_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);

	/* the exact symbol first; "Coca-Cola" matches by name; broken files skipped */
	g_assert_cmpuint(hits->len, >=, 2);
	first = g_ptr_array_index(hits, 0);
	g_assert_cmpstr(first->symbol, ==, "O");
	g_assert_cmpfloat(first->score, ==, 1.0);
	g_clear_pointer(&hits, g_ptr_array_unref);

	ticker_test_wait_init(&wait);
	ticker_provider_search_async(provider, "dividend", 1, NULL, ticker_test_wait_callback, &wait);
	hits = ticker_provider_search_finish(provider, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpuint(hits->len, ==, 1);
	g_assert_cmpstr(((TickerSearchHit *)g_ptr_array_index(hits, 0))->symbol, ==, "SCHD");
}

static void
test_fixture_missing_directory(
	void
){
	g_autoptr(TickerProvider) provider = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbols[] = { "O", NULL };

	provider = TICKER_PROVIDER(ticker_fixture_provider_new("/nonexistent/libreticker"));
	quotes = fetch_quotes(provider, symbols, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(quotes->len, ==, 0);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/provider/capabilities", test_capabilities);
	g_test_add_func("/provider/unsupported", test_unsupported);
	g_test_add_func("/provider/quotes-skip-unknown", test_quotes_skip_unknown);
	g_test_add_func("/provider/cancelled", test_cancelled);
	g_test_add_func("/fixture/quotes", test_fixture_quotes);
	g_test_add_func("/fixture/history", test_fixture_history);
	g_test_add_func("/fixture/dividends", test_fixture_dividends);
	g_test_add_func("/fixture/details", test_fixture_details);
	g_test_add_func("/fixture/broken", test_fixture_broken);
	g_test_add_func("/fixture/search", test_fixture_search);
	g_test_add_func("/fixture/missing-directory", test_fixture_missing_directory);

	return g_test_run();
}
