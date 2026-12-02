/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-http-providers.c - the HTTP base and every web API adapter, against
 * recorded payloads served by a loopback server (tests/fixtures/http/).
 *
 * The base: retries on 5xx and 429 with backoff and Retry-After, status
 * mapping, the key as a parameter or a header and its redaction from
 * messages, the rate limit, cancellation, LIBRETICKER_NO_NETWORK.
 *
 * Each adapter: the expected path through its answers, plus unknown
 * symbols, nulls and odd values in the payloads, error bodies served with
 * "200 OK", and an HTML page where JSON was expected.
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"
#include "support/ticker-test-server.h"
#include "provider/ticker-http-provider-private.h"

typedef struct
{
	TickerTestServer *server;
} Fixture;

static void
fixture_set_up(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	fixture->server = ticker_test_server_new();
}

static void
fixture_tear_down(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	ticker_test_server_free(fixture->server);
}

/* points @provider at the test server, without delays between retries */
static gpointer
local(
	gpointer  provider,
	Fixture  *fixture
){
	ticker_http_provider_set_base_url(provider, ticker_test_server_get_url(fixture->server));
	ticker_http_provider_set_rate_limit(provider, 0);
	ticker_http_provider_set_retry(provider, 2, 5);
	return provider;
}

/* ---------------------------------------------------------------------------
 * Running fetches to completion
 * ------------------------------------------------------------------------- */

static GPtrArray *
quotes(
	TickerProvider  *provider,
	const gchar     *symbol,
	GError         **error
){
	TickerTestWait wait;
	const gchar *symbols[] = { symbol, NULL };
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_quotes_async(provider, symbols, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_quotes_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static TickerBarSeries *
history(
	TickerProvider  *provider,
	const gchar     *symbol,
	TickerDay        from,
	TickerDay        to,
	GError         **error
){
	TickerTestWait wait;
	TickerBarSeries *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_history_async(provider, symbol, from, to, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_history_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static GPtrArray *
dividends(
	TickerProvider  *provider,
	const gchar     *symbol,
	GError         **error
){
	TickerTestWait wait;
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_dividends_async(provider, symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_dividends_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static GPtrArray *
splits(
	TickerProvider  *provider,
	const gchar     *symbol,
	GError         **error
){
	TickerTestWait wait;
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_splits_async(provider, symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, NULL,
		ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_splits_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static TickerFundamentals *
fundamentals(
	TickerProvider  *provider,
	const gchar     *symbol,
	GError         **error
){
	TickerTestWait wait;
	TickerFundamentals *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_fundamentals_async(provider, symbol, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_fundamentals_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static TickerMetricSeries *
metric(
	TickerProvider  *provider,
	const gchar     *symbol,
	const gchar     *name,
	GError         **error
){
	TickerTestWait wait;
	TickerMetricSeries *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_metric_async(provider, symbol, name, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_metric_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static TickerProfile *
profile(
	TickerProvider  *provider,
	const gchar     *symbol,
	GError         **error
){
	TickerTestWait wait;
	TickerProfile *result;

	ticker_test_wait_init(&wait);
	ticker_provider_fetch_profile_async(provider, symbol, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_fetch_profile_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static GPtrArray *
search(
	TickerProvider  *provider,
	const gchar     *query,
	GError         **error
){
	TickerTestWait wait;
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_provider_search_async(provider, query, 10, NULL, ticker_test_wait_callback, &wait);
	result = ticker_provider_search_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static GBytes *
get(
	TickerHttpProvider  *provider,
	const gchar         *url,
	GCancellable        *cancellable,
	GError             **error
){
	TickerTestWait wait;
	GBytes *result;

	ticker_test_wait_init(&wait);
	ticker_http_provider_get_async(provider, url, cancellable, ticker_test_wait_callback, &wait);
	result = ticker_http_provider_get_finish(provider, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

/* asserts a decimal equals @text */
static void
assert_decimal(
	const TickerDecimal *value,
	const gchar         *text
){
	g_autofree gchar *shown = ticker_decimal_to_string(value);
	TickerDecimal expected;

	g_assert_true(ticker_decimal_parse(text, &expected, NULL));
	if (!ticker_decimal_equal(value, &expected))
		g_error("expected %s, got %s", text, shown);
}

static TickerDay
day(
	const gchar *text
){
	return ticker_day_parse(text, NULL);
}

/* ---------------------------------------------------------------------------
 * The HTTP base
 * ------------------------------------------------------------------------- */

static gchar *
url_of(
	Fixture     *fixture,
	const gchar *path
){
	return g_strconcat(ticker_test_server_get_url(fixture->server), path, NULL);
}

static void
test_base_retries(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerYahooProvider) provider = local(ticker_yahoo_provider_new(), fixture);
	g_autoptr(GBytes) body = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *url = url_of(fixture, "/flaky");

	(void)data;
	/* two 503s, then the answer: three requests, success */
	ticker_test_server_add_body(fixture->server, "/flaky", NULL, 200, "{\"ok\": true}");
	ticker_test_server_fail_first(fixture->server, "/flaky", 2, 503, -1);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_bytes_get_size(body), ==, 12);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/flaky"), ==, 3);
	g_clear_pointer(&body, g_bytes_unref);

	/* more failures than retries: NETWORK, after 1 + 2 requests */
	ticker_test_server_fail_first(fixture->server, "/flaky", 5, 502, -1);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
	g_assert_null(body);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NETWORK);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/flaky"), ==, 6);
	g_clear_error(&error);

	/* 429 asking for a minute: not worth waiting, RATE_LIMITED at once */
	ticker_test_server_fail_first(fixture->server, "/flaky", 1, 429, 60);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/flaky"), ==, 7);
	g_clear_error(&error);

	/* 429 asking for 0 seconds: retried */
	ticker_test_server_fail_first(fixture->server, "/flaky", 1, 429, 0);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(body);
}

static void
test_base_statuses(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerFinnhubProvider) provider = local(ticker_finnhub_provider_new(), fixture);
	static const struct {
		guint status;
		gint  code;
	} cases[] = {
		{ 401, TICKER_ERROR_AUTH }, { 403, TICKER_ERROR_AUTH }, { 404, TICKER_ERROR_NOT_FOUND },
		{ 400, TICKER_ERROR_FAILED }, { 500, TICKER_ERROR_NETWORK }
	};
	guint i;

	(void)data;
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(provider), "s3cr3t-key");
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *path = g_strdup_printf("/status/%u", cases[i].status);
		g_autofree gchar *url = NULL;
		g_autoptr(GError) error = NULL;
		g_autoptr(GBytes) body = NULL;

		ticker_test_server_add_body(fixture->server, path, NULL, cases[i].status, "{}");
		url = g_strdup_printf("%s%s?token=s3cr3t-key", ticker_test_server_get_url(fixture->server), path);
		body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
		g_assert_null(body);
		g_assert_error(error, TICKER_ERROR, cases[i].code);
		/* the key never appears in a message */
		g_assert_null(strstr(error->message, "s3cr3t-key"));
		g_assert_nonnull(strstr(error->message, "REDACTED"));
	}
}

static void
test_base_keys_and_limits(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerTiingoProvider) tiingo = local(ticker_tiingo_provider_new(), fixture);
	g_autoptr(TickerFmpProvider) fmp = local(ticker_fmp_provider_new(), fixture);
	g_autoptr(GBytes) body = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *url = url_of(fixture, "/k");
	gint64 start;
	guint i;

	(void)data;
	ticker_test_server_add_body(fixture->server, "/k", NULL, 200, "[]");

	/* a header key */
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(tiingo), " abc ");
	g_assert_cmpstr(ticker_http_provider_get_api_key(TICKER_HTTP_PROVIDER(tiingo)), ==, "abc");
	body = get(TICKER_HTTP_PROVIDER(tiingo), url, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_test_server_get_last_header(fixture->server, "Authorization"), ==, "Token abc");
	g_clear_pointer(&body, g_bytes_unref);

	/* the User-Agent */
	g_assert_true(g_str_has_prefix(ticker_test_server_get_last_header(fixture->server, "User-Agent"),
		"libreticker/"));

	/* a query key, escaped */
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(fmp), "a&b");
	{
		g_autoptr(TickerProfile) p = profile(TICKER_PROVIDER(fmp), "KO", &error);

		g_assert_null(p);
		g_clear_error(&error);
		g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "apikey=a%26b"));
	}

	/* a keyed provider without a key fails with AUTH, sending nothing */
	{
		g_autoptr(TickerFinnhubProvider) keyless = local(ticker_finnhub_provider_new(), fixture);
		guint before = ticker_test_server_get_hits(fixture->server, NULL);
		g_autoptr(GPtrArray) none = quotes(TICKER_PROVIDER(keyless), "KO", &error);

		g_assert_null(none);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_AUTH);
		g_assert_nonnull(strstr(error->message, "secrets.yaml"));
		g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, NULL), ==, before);
		g_clear_error(&error);
	}

	/* 600 a minute: three requests are spaced 100 ms apart */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(tiingo), 600);
	start = g_get_monotonic_time();
	for (i = 0; i < 3; i++) {
		body = get(TICKER_HTTP_PROVIDER(tiingo), url, NULL, &error);
		g_assert_no_error(error);
		g_clear_pointer(&body, g_bytes_unref);
	}
	g_assert_cmpint(g_get_monotonic_time() - start, >=, 190 * 1000);
	g_assert_cmpuint(ticker_http_provider_get_request_count(TICKER_HTTP_PROVIDER(tiingo)), ==, 4);

	/* 60 a minute with a burst of 3: three go at once, the fourth waits
	 * for a token (a second); the bucket never holds more than 3 */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(tiingo), 60);
	ticker_http_provider_set_rate_burst(TICKER_HTTP_PROVIDER(tiingo), 3);
	start = g_get_monotonic_time();
	for (i = 0; i < 3; i++) {
		body = get(TICKER_HTTP_PROVIDER(tiingo), url, NULL, &error);
		g_assert_no_error(error);
		g_clear_pointer(&body, g_bytes_unref);
	}
	g_assert_cmpint(g_get_monotonic_time() - start, <, 500 * 1000);
	body = get(TICKER_HTTP_PROVIDER(tiingo), url, NULL, &error);
	g_assert_no_error(error);
	g_clear_pointer(&body, g_bytes_unref);
	g_assert_cmpint(g_get_monotonic_time() - start, >=, 900 * 1000);
	/* a burst of 0 is 1: evenly spaced again */
	ticker_http_provider_set_rate_burst(TICKER_HTTP_PROVIDER(tiingo), 0);
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(tiingo), 600);
	start = g_get_monotonic_time();
	for (i = 0; i < 3; i++) {
		body = get(TICKER_HTTP_PROVIDER(tiingo), url, NULL, &error);
		g_assert_no_error(error);
		g_clear_pointer(&body, g_bytes_unref);
	}
	g_assert_cmpint(g_get_monotonic_time() - start, >=, 190 * 1000);
}

static void
test_base_cancel_and_offline(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerYahooProvider) provider = local(ticker_yahoo_provider_new(), fixture);
	g_autoptr(GCancellable) cancellable = g_cancellable_new();
	g_autoptr(GBytes) body = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *url = url_of(fixture, "/slow");

	(void)data;
	ticker_test_server_add_body(fixture->server, "/slow", NULL, 200, "{}");

	/* cancelled before the slot comes: CANCELLED, nothing sent */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(provider), 1);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);   /* takes the first slot */
	g_assert_no_error(error);
	g_clear_pointer(&body, g_bytes_unref);
	g_cancellable_cancel(cancellable);
	body = get(TICKER_HTTP_PROVIDER(provider), url, cancellable, &error);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/slow"), ==, 1);
	g_clear_error(&error);

	/* the network switch: a remote host is refused, loopback is not */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(provider), 0);
	g_setenv("LIBRETICKER_NO_NETWORK", "1", TRUE);
	body = get(TICKER_HTTP_PROVIDER(provider), "https://query1.finance.yahoo.com/v8/finance/chart/KO", NULL,
		&error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NETWORK);
	g_assert_nonnull(strstr(error->message, "LIBRETICKER_NO_NETWORK"));
	g_clear_error(&error);
	body = get(TICKER_HTTP_PROVIDER(provider), url, NULL, &error);
	g_assert_no_error(error);
	g_clear_pointer(&body, g_bytes_unref);

	/* not a URL */
	body = get(TICKER_HTTP_PROVIDER(provider), "not a url", NULL, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
}

/* ---------------------------------------------------------------------------
 * Yahoo
 * ------------------------------------------------------------------------- */

static void
test_yahoo(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerYahooProvider) yahoo = local(ticker_yahoo_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(yahoo);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(TickerProfile) info = NULL;
	TickerQuote *quote;
	TickerDividend *dividend;
	TickerSplit *split;
	TickerSearchHit *hit;

	(void)data;
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/KO", "range=1d", 200, "yahoo/chart-ko-quote.json");
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/KO", "period1=", 200, "yahoo/chart-ko-history.json");
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/AAPL", "interval=1wk", 200, "yahoo/chart-aapl-max.json");
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/NOPE", NULL, 404, "yahoo/chart-missing.json");
	ticker_test_server_add_file(fixture->server, "/v1/finance/search", NULL, 200, "yahoo/search-vanguard.json");
	ticker_test_server_add_body(fixture->server, "/v8/finance/chart/HTML", NULL, 200, "<html>maintenance</html>");

	/* a quote: float artifacts rounded, yesterday's close kept */
	list = quotes(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 1);
	quote = g_ptr_array_index(list, 0);
	assert_decimal(&quote->price, "63.91");
	assert_decimal(&quote->previous_close, "63.5");
	assert_decimal(&quote->high, "64.12");
	g_assert_cmpint(quote->volume, ==, 10871234);
	g_assert_cmpstr(quote->currency, ==, "USD");
	g_assert_cmpstr(quote->provider, ==, "yahoo");
	g_clear_pointer(&list, g_ptr_array_unref);

	/* an unknown symbol among known ones is left out; alone it is empty */
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* history: the null row is skipped, the range applied */
	bars = history(provider, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 4);
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 0)->day, ==, day("2024-11-20"));
	assert_decimal(&ticker_bar_series_get_bar(bars, 3)->close, "63.91");
	assert_decimal(&ticker_bar_series_get_bar(bars, 3)->adj_close, "63.41");
	g_clear_pointer(&bars, ticker_bar_series_unref);
	bars = history(provider, "KO", day("2024-11-21"), day("2024-11-25"), &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 2);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "events=div"));

	/* dividends: Yahoo's split-adjusted amounts become as-paid ones */
	list = dividends(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 5);
	dividend = g_ptr_array_index(list, 2);
	g_assert_cmpint(dividend->ex_day, ==, day("2020-08-07"));
	assert_decimal(&dividend->amount, "0.82");
	assert_decimal(&dividend->adjusted_amount, "0.205");
	g_assert_cmpint(dividend->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	dividend = g_ptr_array_index(list, 3);
	assert_decimal(&dividend->amount, "0.205");
	assert_decimal(&dividend->adjusted_amount, "0.205");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(list, 0))->amount, "0.77");
	g_clear_pointer(&list, g_ptr_array_unref);

	/* splits, oldest first */
	list = splits(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 2);
	split = g_ptr_array_index(list, 0);
	g_assert_cmpint(split->day, ==, day("2014-06-09"));
	g_assert_cmpuint(split->numerator, ==, 7);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* a profile from the chart's meta */
	info = profile(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->name, ==, "The Coca-Cola Company");
	g_assert_cmpstr(info->exchange, ==, "NYSE");
	g_assert_cmpint(info->kind, ==, TICKER_INSTRUMENT_KIND_EQUITY);

	/* search: kinds, share classes back to a dot, others kept */
	list = search(provider, "vanguard", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 4);
	hit = g_ptr_array_index(list, 0);
	g_assert_cmpstr(hit->symbol, ==, "VYM");
	g_assert_cmpint(hit->kind, ==, TICKER_INSTRUMENT_KIND_FUND);
	g_assert_cmpstr(hit->exchange, ==, "NYSEArca");
	g_assert_cmpstr(((TickerSearchHit *)g_ptr_array_index(list, 1))->symbol, ==, "BRK.B");
	g_assert_cmpstr(((TickerSearchHit *)g_ptr_array_index(list, 3))->symbol, ==, "BTC-USD");
	g_assert_cmpint(((TickerSearchHit *)g_ptr_array_index(list, 3))->kind, ==, TICKER_INSTRUMENT_KIND_CRYPTO);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* an unknown symbol: Yahoo's own words, NOT_FOUND */
	g_clear_pointer(&info, ticker_profile_unref);
	info = profile(provider, "NOPE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_assert_nonnull(strstr(error->message, "delisted"));
	g_clear_error(&error);

	/* a maintenance page instead of JSON: PARSE */
	info = profile(provider, "HTML", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);

	/* BRK.B is asked for as BRK-B */
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/BRK-B", NULL, 200, "yahoo/chart-ko-quote.json");
	info = profile(provider, "BRK.B", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->symbol, ==, "BRK.B");

	/* what it cannot do */
	g_assert_false(ticker_provider_has_capability(provider, TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS));
	g_assert_null(fundamentals(provider, "KO", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
}


/* ---------------------------------------------------------------------------
 * Stooq
 * ------------------------------------------------------------------------- */

static void
test_stooq(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerStooqProvider) stooq = local(ticker_stooq_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(stooq);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	TickerQuote *quote;

	(void)data;
	ticker_test_server_add_file(fixture->server, "/q/d/l/", "s=ko.us", 200, "stooq/ko-history.csv");
	ticker_test_server_add_body(fixture->server, "/q/d/l/", "s=nope.us", 200, "No data");
	ticker_test_server_add_file(fixture->server, "/q/d/l/", "s=brk-b.us", 200, "stooq/limit.txt");
	ticker_test_server_add_file(fixture->server, "/q/l/", "s=ko.us", 200, "stooq/ko-quote.csv");
	ticker_test_server_add_file(fixture->server, "/q/l/", "s=nope.us", 200, "stooq/unknown-quote.csv");
	ticker_test_server_add_file(fixture->server, "/q/d/l/", "s=check.us", 200, "stooq/browser-check.html");
	ticker_test_server_add_file(fixture->server, "/q/l/", "s=gone.us", 200, "stooq/gone.html");

	/* history: the N/D row skipped, closes taken as adjusted */
	bars = history(provider, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 4);
	assert_decimal(&ticker_bar_series_get_bar(bars, 3)->adj_close, "63.91");
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 3)->volume, ==, 10871234);
	g_clear_pointer(&bars, ticker_bar_series_unref);
	bars = history(provider, "KO", day("2024-11-21"), day("2024-11-25"), &error);
	g_assert_no_error(error);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "d1=20241121"));
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 2);

	/* "No data", a limit page, a symbol it cannot name */
	g_assert_null(history(provider, "NOPE", TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(history(provider, "BRK.B", TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED);
	g_clear_error(&error);
	g_assert_null(history(provider, "EURUSD=X", TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* the browser check and a vanished endpoint: unsupported, said plainly */
	g_assert_null(history(provider, "CHECK", TICKER_DAY_NONE, TICKER_DAY_NONE, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_assert_nonnull(strstr(error->message, "browser check"));
	g_clear_error(&error);
	list = quotes(provider, "GONE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_clear_error(&error);

	/* a quote with yesterday's close; an all-N/D row is unknown */
	list = quotes(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 1);
	quote = g_ptr_array_index(list, 0);
	assert_decimal(&quote->price, "63.91");
	assert_decimal(&quote->previous_close, "63.5");
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
}

/* ---------------------------------------------------------------------------
 * SEC EDGAR
 * ------------------------------------------------------------------------- */

static void
test_sec(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerSecProvider) sec = local(ticker_sec_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(sec);
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerMetricSeries) series = NULL;
	g_autoptr(TickerProfile) info = NULL;
	g_autoptr(GPtrArray) hits = NULL;
	const TickerMetricPoint *point;
	guint fy;
	guint i;

	(void)data;
	ticker_test_server_add_file(fixture->server, "/files/company_tickers.json", NULL, 200, "sec/company_tickers.json");
	ticker_test_server_add_file(fixture->server, "/api/xbrl/companyconcept/CIK0000021344/us-gaap/EarningsPerShareDiluted.json",
		NULL, 200, "sec/ko-eps-diluted.json");
	ticker_test_server_add_file(fixture->server,
		"/api/xbrl/companyconcept/CIK0000021344/us-gaap/RevenueFromContractWithCustomerExcludingAssessedTax.json",
		NULL, 200, "sec/ko-revenue-new.json");
	ticker_test_server_add_file(fixture->server, "/api/xbrl/companyconcept/CIK0000021344/us-gaap/Revenues.json",
		NULL, 200, "sec/ko-revenue-old.json");
	ticker_test_server_add_file(fixture->server, "/submissions/CIK0000021344.json", NULL, 200, "sec/ko-submissions.json");

	/* no contact in the User-Agent: refused, nothing sent */
	series = metric(provider, "KO", "eps_diluted", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_AUTH);
	g_assert_nonnull(strstr(error->message, "user_agent"));
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, NULL), ==, 0);
	g_clear_error(&error);
	ticker_http_provider_set_user_agent(TICKER_HTTP_PROVIDER(sec), "libreticker test@example.com");

	/* EPS: years and quarters, later filings win, year-to-date skipped */
	series = metric(provider, "KO", "eps_diluted", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(series->unit, ==, "USD/shares");
	g_assert_cmpstr(series->provider, ==, "sec");
	fy = 0;
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		point = ticker_metric_series_get_point(series, i);
		if (strcmp(point->fiscal_period, "FY") == 0) {
			fy++;
			if (point->fiscal_year == 2023)
				g_assert_cmpfloat_with_epsilon(point->value, 2.46, 1e-9);
		}
		g_assert_cmpfloat(point->value, !=, 1.34);
	}
	g_assert_cmpuint(fy, ==, 3);
	g_assert_cmpuint(ticker_metric_series_get_n_points(series), ==, 6);
	g_clear_pointer(&series, ticker_metric_series_unref);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/files/company_tickers.json"), ==, 1);

	/* revenue: two concepts merged, the newer concept's values first */
	series = metric(provider, "KO", "revenue", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_metric_series_get_n_points(series), ==, 3);
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		point = ticker_metric_series_get_point(series, i);
		if (point->fiscal_year == 2023)
			g_assert_cmpfloat(point->value, ==, 45754000000.0);
	}
	g_clear_pointer(&series, ticker_metric_series_unref);

	/* a metric nobody reported, one SEC has no concept for, a non-filer */
	series = metric(provider, "KO", "net_income", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	series = metric(provider, "KO", "pe_ttm", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_clear_error(&error);
	series = metric(provider, "VOO", "eps_diluted", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* the profile; the first listing of a duplicated ticker wins */
	info = profile(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->name, ==, "COCA COLA CO");
	g_assert_cmpstr(info->industry, ==, "Beverages");
	g_assert_cmpstr(info->cik, ==, "0000021344");

	/* search the ticker list: exact ticker first, share classes dotted */
	hits = search(provider, "berkshire", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(hits->len, ==, 2);
	g_assert_cmpstr(((TickerSearchHit *)g_ptr_array_index(hits, 0))->symbol, ==, "BRK.A");
	g_clear_pointer(&hits, g_ptr_array_unref);
	hits = search(provider, "o", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(((TickerSearchHit *)g_ptr_array_index(hits, 0))->symbol, ==, "O");
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/files/company_tickers.json"), ==, 1);
}

/* ---------------------------------------------------------------------------
 * Alpha Vantage
 * ------------------------------------------------------------------------- */

static void
test_alpha_vantage(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerAlphaVantageProvider) av = local(ticker_alpha_vantage_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(av);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(TickerFundamentals) facts = NULL;
	g_autoptr(TickerProfile) info = NULL;
	TickerDividend *dividend;
	gdouble value;

	(void)data;
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(av), "demo");
	ticker_test_server_add_file(fixture->server, "/query", "function=GLOBAL_QUOTE&symbol=KO", 200, "alphavantage/quote-ko.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=GLOBAL_QUOTE&symbol=NOPE", 200, "alphavantage/quote-empty.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=GLOBAL_QUOTE&symbol=BUSY", 200, "alphavantage/limit.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=TIME_SERIES_DAILY&symbol=KO", 200, "alphavantage/daily-ko.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=TIME_SERIES_DAILY&symbol=PAID", 200, "alphavantage/premium.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=DIVIDENDS&symbol=AAPL", 200, "alphavantage/dividends-aapl.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=SPLITS&symbol=AAPL", 200, "alphavantage/splits-aapl.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=OVERVIEW&symbol=O", 200, "alphavantage/overview-o.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=OVERVIEW&symbol=NOPE", 200, "alphavantage/empty.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=SYMBOL_SEARCH", 200, "alphavantage/search.json");
	ticker_test_server_add_file(fixture->server, "/query", "function=OVERVIEW&symbol=KEY", 200, "alphavantage/badkey.json");

	list = quotes(provider, "KO", &error);
	g_assert_no_error(error);
	assert_decimal(&((TickerQuote *)g_ptr_array_index(list, 0))->price, "63.91");
	assert_decimal(&((TickerQuote *)g_ptr_array_index(list, 0))->previous_close, "63.5");
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "apikey=demo"));
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* "200 OK" with a rate-limit note, a premium note, a bad key */
	list = quotes(provider, "BUSY", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED);
	g_clear_error(&error);
	bars = history(provider, "PAID", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
	g_clear_error(&error);
	facts = fundamentals(provider, "KEY", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_AUTH);
	g_assert_null(strstr(error->message, "apikey=demo"));
	g_clear_error(&error);

	/* daily: a bad key row skipped; the compact series for a short range */
	bars = history(provider, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 2);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "outputsize=full"));
	g_clear_pointer(&bars, ticker_bar_series_unref);
	bars = history(provider, "KO", ticker_day_today() - 30, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "outputsize=compact"));

	/* dividends: four dates, "None" missing, as-paid amounts restated by
	 * the splits fetched alongside; bad rows skipped */
	list = dividends(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 4);
	dividend = g_ptr_array_index(list, 1);
	g_assert_cmpint(dividend->ex_day, ==, day("2020-08-07"));
	assert_decimal(&dividend->amount, "0.82");
	assert_decimal(&dividend->adjusted_amount, "0.205");
	g_assert_cmpint(dividend->declared_day, ==, day("2020-07-30"));
	g_assert_cmpint(dividend->record_day, ==, day("2020-08-10"));
	g_assert_cmpint(dividend->pay_day, ==, day("2020-08-13"));
	dividend = g_ptr_array_index(list, 0);
	g_assert_cmpint(dividend->declared_day, ==, TICKER_DAY_NONE);
	g_assert_cmpint(dividend->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	g_clear_pointer(&list, g_ptr_array_unref);

	list = splits(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 3);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* the overview: fundamentals and a profile with readable sectors */
	facts = fundamentals(provider, "O", &error);
	g_assert_no_error(error);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_DIVIDEND_YIELD, &value));
	g_assert_cmpfloat_with_epsilon(value, 0.0562, 1e-12);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_PAYOUT_RATIO, &value));
	g_assert_cmpfloat_with_epsilon(value, 3.156 / 1.1, 1e-9);
	info = profile(provider, "O", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->sector, ==, "Real Estate");
	g_assert_cmpstr(info->industry, ==, "Reit - retail");
	g_clear_pointer(&info, ticker_profile_unref);
	info = profile(provider, "NOPE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	list = search(provider, "dividend", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 2);
	g_assert_cmpint(((TickerSearchHit *)g_ptr_array_index(list, 0))->kind, ==, TICKER_INSTRUMENT_KIND_FUND);
}

/* ---------------------------------------------------------------------------
 * Finnhub
 * ------------------------------------------------------------------------- */

static void
test_finnhub(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerFinnhubProvider) finnhub = local(ticker_finnhub_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(finnhub);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerFundamentals) facts = NULL;
	g_autoptr(TickerProfile) info = NULL;
	gdouble value;

	(void)data;
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(finnhub), "fh-key");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=KO", 200, "finnhub/quote-ko.json");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=NOPE", 200, "finnhub/quote-zero.json");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=BUSY", 429, "finnhub/limit.json");
	ticker_test_server_add_file(fixture->server, "/stock/profile2", "symbol=KO", 200, "finnhub/profile-ko.json");
	ticker_test_server_add_body(fixture->server, "/stock/profile2", "symbol=NOPE", 200, "{}");
	ticker_test_server_add_file(fixture->server, "/stock/metric", "symbol=KO", 200, "finnhub/metric-ko.json");
	ticker_test_server_add_file(fixture->server, "/stock/metric", "symbol=NOPE", 200, "finnhub/metric-empty.json");
	ticker_test_server_add_file(fixture->server, "/search", NULL, 200, "finnhub/search.json");

	list = quotes(provider, "KO", &error);
	g_assert_no_error(error);
	assert_decimal(&((TickerQuote *)g_ptr_array_index(list, 0))->price, "63.91");
	g_assert_cmpstr(ticker_test_server_get_last_header(fixture->server, "X-Finnhub-Token"), ==, "fh-key");
	g_assert_null(strstr(ticker_test_server_get_last_query(fixture->server), "fh-key"));
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* a 429 explained in the body, retried, then RATE_LIMITED */
	list = quotes(provider, "BUSY", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED);
	g_assert_nonnull(strstr(error->message, "API limit"));
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, "/quote"), ==, 2 + 3);
	g_clear_error(&error);

	/* percentages become fractions, millions become units */
	facts = fundamentals(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_DIVIDEND_YIELD, &value));
	g_assert_cmpfloat_with_epsilon(value, 0.0304, 1e-12);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_PAYOUT_RATIO, &value));
	g_assert_cmpfloat_with_epsilon(value, 0.785, 1e-12);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_MARKET_CAP, &value));
	g_assert_cmpfloat_with_epsilon(value, 275326.2e6, 1.0);
	g_assert_false(ticker_fundamentals_get(facts, TICKER_METRIC_FORWARD_PE, &value));
	g_clear_pointer(&facts, ticker_fundamentals_unref);
	facts = fundamentals(provider, "NOPE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	info = profile(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->industry, ==, "Beverages");
	g_clear_pointer(&info, ticker_profile_unref);
	info = profile(provider, "NOPE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	list = search(provider, "coca", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 2);
}

/* ---------------------------------------------------------------------------
 * Tiingo
 * ------------------------------------------------------------------------- */

static void
test_tiingo(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerTiingoProvider) tiingo = local(ticker_tiingo_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(tiingo);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(TickerProfile) info = NULL;
	TickerDividend *dividend;
	TickerSplit *split;

	(void)data;
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(tiingo), "tk");
	ticker_test_server_add_file(fixture->server, "/tiingo/daily/AAPL/prices", NULL, 200, "tiingo/prices-aapl.json");
	ticker_test_server_add_file(fixture->server, "/tiingo/daily/NOPE/prices", NULL, 404, "tiingo/notfound.json");
	ticker_test_server_add_file(fixture->server, "/tiingo/daily/AAPL", NULL, 200, "tiingo/meta-aapl.json");
	ticker_test_server_add_file(fixture->server, "/iex/", "tickers=AAPL", 200, "tiingo/iex-aapl.json");
	ticker_test_server_add_file(fixture->server, "/iex/", "tickers=NOPE", 200, "tiingo/empty.json");

	/* history from 1970 when open-ended; the null row skipped */
	bars = history(provider, "AAPL", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 4);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "startDate=1970-01-01"));
	assert_decimal(&ticker_bar_series_get_bar(bars, 1)->adj_close, "109.9");

	/* dividends from divCash, restated by the split in the same answer */
	list = dividends(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 2);
	dividend = g_ptr_array_index(list, 0);
	assert_decimal(&dividend->amount, "0.82");
	assert_decimal(&dividend->adjusted_amount, "0.205");
	g_clear_pointer(&list, g_ptr_array_unref);

	list = splits(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 1);
	split = g_ptr_array_index(list, 0);
	g_assert_cmpuint(split->numerator, ==, 4);
	g_assert_cmpuint(split->denominator, ==, 1);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* {"detail": "... not found"} with a 404 */
	g_assert_null(dividends(provider, "NOPE", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	info = profile(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(info->exchange, ==, "NASDAQ");

	list = quotes(provider, "AAPL", &error);
	g_assert_no_error(error);
	assert_decimal(&((TickerQuote *)g_ptr_array_index(list, 0))->price, "235.06");
	g_assert_cmpint(((TickerQuote *)g_ptr_array_index(list, 0))->market_time, >, 0);
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
}

/* ---------------------------------------------------------------------------
 * Financial Modeling Prep
 * ------------------------------------------------------------------------- */

static void
test_fmp(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerFmpProvider) fmp = local(ticker_fmp_provider_new(), fixture);
	TickerProvider *provider = TICKER_PROVIDER(fmp);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(TickerProfile) info = NULL;
	TickerDividend *dividend;

	(void)data;
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(fmp), "fk");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=KO", 200, "fmp/quote-ko.json");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=NOPE", 200, "fmp/empty.json");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=KEY", 401, "fmp/badkey.json");
	ticker_test_server_add_file(fixture->server, "/quote", "symbol=BUSY", 200, "fmp/limit.json");
	ticker_test_server_add_file(fixture->server, "/historical-price-eod/full", "symbol=KO", 200, "fmp/history-ko.json");
	ticker_test_server_add_file(fixture->server, "/dividends", "symbol=KO", 200, "fmp/dividends-ko.json");
	ticker_test_server_add_file(fixture->server, "/splits", "symbol=AAPL", 200, "fmp/splits-aapl.json");
	ticker_test_server_add_file(fixture->server, "/profile", "symbol=SCHD", 200, "fmp/profile-schd.json");
	ticker_test_server_add_file(fixture->server, "/search-symbol", NULL, 200, "fmp/search.json");

	list = quotes(provider, "KO", &error);
	g_assert_no_error(error);
	assert_decimal(&((TickerQuote *)g_ptr_array_index(list, 0))->price, "63.91");
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "NOPE", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 0);
	g_clear_pointer(&list, g_ptr_array_unref);
	list = quotes(provider, "KEY", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_AUTH);
	g_clear_error(&error);
	list = quotes(provider, "BUSY", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED);
	g_clear_error(&error);

	/* history newest first in the answer, oldest first in the series */
	bars = history(provider, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), ==, 2);
	g_assert_cmpint(ticker_bar_series_get_bar(bars, 0)->day, ==, day("2024-11-25"));

	/* all four dates; blanks are missing; amounts as strings or numbers */
	list = dividends(provider, "KO", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 4);
	dividend = g_ptr_array_index(list, 3);
	g_assert_cmpint(dividend->ex_day, ==, day("2024-11-29"));
	g_assert_cmpint(dividend->pay_day, ==, day("2024-12-16"));
	g_assert_cmpint(dividend->declared_day, ==, day("2024-10-17"));
	g_assert_cmpint(dividend->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	dividend = g_ptr_array_index(list, 1);
	g_assert_cmpint(dividend->pay_day, ==, TICKER_DAY_NONE);
	g_assert_cmpint(dividend->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);   /* inferred */
	assert_decimal(&((TickerDividend *)g_ptr_array_index(list, 0))->amount, "0.485");
	g_clear_pointer(&list, g_ptr_array_unref);

	/* splits: a 0:1 row is nonsense and skipped */
	list = splits(provider, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 2);
	g_assert_cmpint(((TickerSplit *)g_ptr_array_index(list, 0))->day, ==, day("2014-06-09"));
	g_clear_pointer(&list, g_ptr_array_unref);

	info = profile(provider, "SCHD", &error);
	g_assert_no_error(error);
	g_assert_cmpint(info->kind, ==, TICKER_INSTRUMENT_KIND_FUND);
	g_assert_cmpint(info->fund_kind, ==, TICKER_FUND_KIND_ETF);
	g_assert_cmpstr(info->isin, ==, "US8085247976");
	g_clear_pointer(&info, ticker_profile_unref);
	info = profile(provider, "NOPE", &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	list = search(provider, "vanguard", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 1);
	g_assert_nonnull(strstr(ticker_test_server_get_last_query(fixture->server), "query=vanguard"));
}


/* ---------------------------------------------------------------------------
 * The market service merging two providers' dividends
 * ------------------------------------------------------------------------- */

static GPtrArray *
service_dividends(
	TickerMarketService  *market,
	const gchar          *symbol,
	TickerFetchPolicy     policy,
	GError              **error
){
	TickerTestWait wait;
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_market_service_dividends_async(market, symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, policy, NULL,
		ticker_test_wait_callback, &wait);
	result = ticker_market_service_dividends_finish(market, ticker_test_wait_run(&wait), error);
	ticker_test_wait_clear(&wait);
	return result;
}

static void
test_merge(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerStore) store = NULL;
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerMarketService) market = NULL;
	g_autoptr(TickerYahooProvider) yahoo = local(ticker_yahoo_provider_new(), fixture);
	g_autoptr(TickerFmpProvider) fmp = local(ticker_fmp_provider_new(), fixture);
	g_autoptr(TickerDemoProvider) demo = ticker_demo_provider_new(ticker_day_parse("2026-12-02", NULL));
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) notes = NULL;
	const gchar *order[] = { "yahoo", "fmp", NULL };
	const gchar *demo_first[] = { "demo", "yahoo", "fmp", NULL };
	TickerDividend *d;
	guint hits;
	guint i;

	(void)data;
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/AAPL", NULL, 200, "yahoo/chart-aapl-max.json");
	ticker_test_server_add_file(fixture->server, "/dividends", "symbol=AAPL", 200, "fmp/dividends-aapl.json");
	ticker_test_server_add_file(fixture->server, "/v8/finance/chart/KO", NULL, 200, "yahoo/chart-ko-history.json");
	ticker_test_server_add_body(fixture->server, "/dividends", "symbol=KO", 500, "{}");
	ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(fmp), "fk");

	store = ticker_store_new(":memory:", &error);
	g_assert_no_error(error);
	config = ticker_config_new();
	ticker_config_set_demo(config, FALSE);
	ticker_config_set_provider_order(config, TICKER_PROVIDER_CAPABILITY_NONE, order);
	market = ticker_market_service_new(store, config);
	ticker_market_service_add_provider(market, TICKER_PROVIDER(yahoo));
	ticker_market_service_add_provider(market, TICKER_PROVIDER(fmp));
	ticker_market_service_add_provider(market, TICKER_PROVIDER(demo));

	/* Yahoo's five payments completed by FMP's dates and its extra one */
	list = service_dividends(market, "AAPL", TICKER_FETCH_CACHED, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 6);
	for (i = 0; i < list->len; i++) {
		d = g_ptr_array_index(list, i);
		if (d->ex_day == ticker_day_parse("2020-08-07", NULL)) {
			assert_decimal(&d->amount, "0.82");
			g_assert_cmpint(d->pay_day, ==, ticker_day_parse("2020-08-13", NULL));
			g_assert_cmpint(d->declared_day, ==, ticker_day_parse("2020-07-30", NULL));
			g_assert_cmpstr(d->provider, ==, "yahoo+fmp");
		}
		if (d->ex_day == ticker_day_parse("2021-05-07", NULL))
			g_assert_cmpstr(d->provider, ==, "fmp");
		if (d->ex_day == ticker_day_parse("2020-02-07", NULL))
			g_assert_cmpstr(d->provider, ==, "yahoo");
	}
	/* the disagreement (0.205 against 0.21 on 2021-02-05) is kept as a note */
	notes = ticker_store_get_dividend_notes(store, "AAPL", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_strv_length(notes), ==, 1);
	g_assert_nonnull(strstr(notes[0], "2021-02-05"));
	g_clear_pointer(&list, g_ptr_array_unref);

	/* cached: no request at all */
	hits = ticker_test_server_get_hits(fixture->server, NULL);
	list = service_dividends(market, "AAPL", TICKER_FETCH_CACHED, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 6);
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, NULL), ==, hits);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* the second provider failing costs nothing but its additions */
	list = service_dividends(market, "KO", TICKER_FETCH_REFRESH, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, ==, 1);
	g_assert_cmpstr(((TickerDividend *)g_ptr_array_index(list, 0))->provider, ==, "yahoo");
	g_clear_pointer(&list, g_ptr_array_unref);

	/* the demo market first: synthetic data stands alone, nobody else asked */
	ticker_config_set_provider_order(config, TICKER_PROVIDER_CAPABILITY_NONE, demo_first);
	hits = ticker_test_server_get_hits(fixture->server, NULL);
	list = service_dividends(market, "KO", TICKER_FETCH_REFRESH, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(list->len, >, 50);
	g_assert_cmpstr(((TickerDividend *)g_ptr_array_index(list, 0))->provider, ==, "demo");
	g_assert_cmpuint(ticker_test_server_get_hits(fixture->server, NULL), ==, hits);
	g_assert_true(ticker_provider_is_synthetic(TICKER_PROVIDER(demo)));
	g_assert_false(ticker_provider_is_synthetic(TICKER_PROVIDER(yahoo)));
	g_clear_pointer(&list, g_ptr_array_unref);

	/* a refresh replaces the stored history: the earlier real records are gone */
	list = service_dividends(market, "KO", TICKER_FETCH_OFFLINE, &error);
	g_assert_no_error(error);
	for (i = 0; i < list->len; i++)
		g_assert_cmpstr(((TickerDividend *)g_ptr_array_index(list, i))->provider, ==, "demo");
}


/* ---------------------------------------------------------------------------
 * Live: the real APIs (make test-live). Each checks what a working
 * provider must give for well-known symbols, not exact numbers. Keyed
 * providers run when LIBRETICKER_<NAME>_KEY is set; SEC needs a contact
 * in TICKER_TEST_CONTACT ("you@example.com").
 * ------------------------------------------------------------------------- */

static gboolean
live_or_skip(void)
{
	if (ticker_test_live() && g_getenv("LIBRETICKER_NO_NETWORK") == NULL)
		return TRUE;
	g_test_skip("live provider tests run with TICKER_TEST_LIVE=1 (make test-live)");
	return FALSE;
}

/* the expected path of one provider against the real API */
static void
live_check(
	TickerProvider *provider
){
	g_autoptr(GError) error = NULL;
	TickerProviderCapability caps = ticker_provider_get_capabilities(provider);

	if (caps & TICKER_PROVIDER_CAPABILITY_QUOTE) {
		g_autoptr(GPtrArray) list = quotes(provider, "KO", &error);

		g_assert_no_error(error);
		g_assert_cmpuint(list->len, ==, 1);
		g_assert_cmpint(ticker_decimal_sign(&((TickerQuote *)g_ptr_array_index(list, 0))->price), >, 0);
	}
	if (caps & TICKER_PROVIDER_CAPABILITY_HISTORY) {
		g_autoptr(TickerBarSeries) bars = history(provider, "KO", ticker_day_today() - 60, TICKER_DAY_NONE, &error);

		g_assert_no_error(error);
		g_assert_cmpuint(ticker_bar_series_get_n_bars(bars), >, 20);
	}
	if (caps & TICKER_PROVIDER_CAPABILITY_DIVIDENDS) {
		g_autoptr(GPtrArray) list = dividends(provider, "KO", &error);

		g_assert_no_error(error);
		/* Coca-Cola has paid quarterly for decades */
		g_assert_cmpuint(list->len, >, 20);
		g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, list->len - 1))->frequency, ==,
			TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	}
	if (caps & TICKER_PROVIDER_CAPABILITY_PROFILE) {
		g_autoptr(TickerProfile) info = profile(provider, "KO", &error);

		g_assert_no_error(error);
		g_assert_nonnull(info->name);
	}
	if (caps & TICKER_PROVIDER_CAPABILITY_METRICS) {
		g_autoptr(TickerMetricSeries) series = metric(provider, "KO", "eps_diluted", &error);

		g_assert_no_error(error);
		g_assert_cmpuint(ticker_metric_series_get_n_points(series), >, 4);
	}
	if (caps & TICKER_PROVIDER_CAPABILITY_SEARCH) {
		g_autoptr(GPtrArray) hits = search(provider, "coca cola", &error);

		g_assert_no_error(error);
		g_assert_cmpuint(hits->len, >, 0);
	}
}

static void
test_live(
	gconstpointer data
){
	const gchar *name = data;
	g_autoptr(GObject) provider = NULL;
	g_autofree gchar *variable = NULL;
	const gchar *key;

	if (!live_or_skip())
		return;
	if (g_strcmp0(name, "yahoo") == 0)
		provider = G_OBJECT(ticker_yahoo_provider_new());
	else if (g_strcmp0(name, "stooq") == 0)
		provider = G_OBJECT(ticker_stooq_provider_new());
	else if (g_strcmp0(name, "sec") == 0)
		provider = G_OBJECT(ticker_sec_provider_new());
	else if (g_strcmp0(name, "fmp") == 0)
		provider = G_OBJECT(ticker_fmp_provider_new());
	else if (g_strcmp0(name, "alphavantage") == 0)
		provider = G_OBJECT(ticker_alpha_vantage_provider_new());
	else if (g_strcmp0(name, "tiingo") == 0)
		provider = G_OBJECT(ticker_tiingo_provider_new());
	else
		provider = G_OBJECT(ticker_finnhub_provider_new());

	if (g_strcmp0(name, "sec") == 0) {
		g_autofree gchar *agent = NULL;

		if (g_getenv("TICKER_TEST_CONTACT") == NULL) {
			g_test_skip("SEC EDGAR needs a contact: set TICKER_TEST_CONTACT");
			return;
		}
		agent = g_strdup_printf("libreticker-tests %s", g_getenv("TICKER_TEST_CONTACT"));
		ticker_http_provider_set_user_agent(TICKER_HTTP_PROVIDER(provider), agent);
	}
	{
		g_autofree gchar *lower = g_strdup_printf("LIBRETICKER_%s_KEY", name);

		variable = g_ascii_strup(lower, -1);
	}
	key = g_getenv(variable);
	if (g_strcmp0(name, "yahoo") != 0 && g_strcmp0(name, "stooq") != 0 && g_strcmp0(name, "sec") != 0) {
		if (key == NULL) {
			g_test_skip("no key in the environment");
			return;
		}
		ticker_http_provider_set_api_key(TICKER_HTTP_PROVIDER(provider), key);
	}
	/* Stooq turns away non-browser clients: say so rather than fail */
	if (g_strcmp0(name, "stooq") == 0) {
		g_autoptr(GError) error = NULL;
		g_autoptr(TickerBarSeries) bars = history(TICKER_PROVIDER(provider), "KO", ticker_day_today() - 30,
			TICKER_DAY_NONE, &error);

		if (g_error_matches(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED)) {
			g_test_skip(error->message);
			return;
		}
	}
	live_check(TICKER_PROVIDER(provider));
}

/* ---------------------------------------------------------------------------
 * Main
 * ------------------------------------------------------------------------- */

#define ADD(path, func) \
	g_test_add(path, Fixture, NULL, fixture_set_up, func, fixture_tear_down)

/* a timestamp to the New York trading day: either side of both DST
 * changes, and many calls (the zone is read once) give the same answers */
static void
test_market_day(
	void
){
	gint64 day;
	guint i;

	/* 2024-03-10 03:30 UTC is still 2024-03-09 in New York (EST, -5) */
	g_assert_cmpint(ticker_unix_to_market_day(1710041400), ==, ticker_day_from_ymd(2024, 3, 9));
	/* 2024-03-11 03:30 UTC is 2024-03-10 23:30 EDT (-4) */
	g_assert_cmpint(ticker_unix_to_market_day(1710127800), ==, ticker_day_from_ymd(2024, 3, 10));
	/* 2024-11-03 04:30 UTC: 00:30 EDT, still the 3rd; 2024-11-04 04:30 UTC: 23:30 EST, the 3rd */
	g_assert_cmpint(ticker_unix_to_market_day(1730608200), ==, ticker_day_from_ymd(2024, 11, 3));
	g_assert_cmpint(ticker_unix_to_market_day(1730694600), ==, ticker_day_from_ymd(2024, 11, 3));
	/* Yahoo's 09:30 New York opens, 20000 days in a row: one day each */
	for (i = 0, day = 1262356200; i < 20000; i++, day += 86400)
		g_assert_cmpint(ticker_unix_to_market_day(day), ==, ticker_day_from_ymd(2010, 1, 1) + (gint)i);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/http/market-day", test_market_day);
	ADD("/http/base/retries", test_base_retries);
	ADD("/http/base/statuses", test_base_statuses);
	ADD("/http/base/keys-and-limits", test_base_keys_and_limits);
	ADD("/http/base/cancel-and-offline", test_base_cancel_and_offline);
	ADD("/http/yahoo", test_yahoo);
	ADD("/http/stooq", test_stooq);
	ADD("/http/sec", test_sec);
	ADD("/http/alpha-vantage", test_alpha_vantage);
	ADD("/http/finnhub", test_finnhub);
	ADD("/http/tiingo", test_tiingo);
	ADD("/http/fmp", test_fmp);
	ADD("/http/merge", test_merge);
	g_test_add_data_func("/live/yahoo", "yahoo", test_live);
	g_test_add_data_func("/live/stooq", "stooq", test_live);
	g_test_add_data_func("/live/sec", "sec", test_live);
	g_test_add_data_func("/live/fmp", "fmp", test_live);
	g_test_add_data_func("/live/alphavantage", "alphavantage", test_live);
	g_test_add_data_func("/live/tiingo", "tiingo", test_live);
	g_test_add_data_func("/live/finnhub", "finnhub", test_live);
	return g_test_run();
}
