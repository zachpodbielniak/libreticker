/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-market-service.c - configuration loading, and the market service's
 * routing: cache freshness, policies, provider fallback, stale fallback,
 * incremental history, partial quote failures, search merging.
 */

#include <string.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"
#include "market/ticker-derived-private.h"

/* ---------------------------------------------------------------------------
 * A scriptable provider
 * ------------------------------------------------------------------------- */

#define TEST_TYPE_FLAKY (test_flaky_get_type())
G_DECLARE_FINAL_TYPE(TestFlaky, test_flaky, TEST, FLAKY, TickerLocalProvider)

struct _TestFlaky
{
	TickerLocalProvider parent_instance;

	gint      fail_code;       /* -1: succeed */
	guint     calls;
	TickerDay last_from;       /* the from-day of the last history request */
	gint64    price_units;
};

G_DEFINE_FINAL_TYPE(TestFlaky, test_flaky, TICKER_TYPE_LOCAL_PROVIDER)

static TickerQuote *
flaky_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	TestFlaky *self;
	TickerDecimal price;

	self = TEST_FLAKY(provider);
	self->calls++;
	if (self->fail_code >= 0) {
		g_set_error(error, TICKER_ERROR, self->fail_code, "scripted failure");
		return NULL;
	}
	if (g_strcmp0(symbol, "GHOST") == 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no such symbol");
		return NULL;
	}
	price.units = self->price_units;
	return ticker_quote_new(symbol, NULL, &price);
}

static TickerBarSeries *
flaky_history(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	TestFlaky *self;
	TickerBarSeries *series;
	TickerDay day;
	TickerDay first;

	(void)to;
	self = TEST_FLAKY(provider);
	self->calls++;
	self->last_from = from;
	if (self->fail_code >= 0) {
		g_set_error(error, TICKER_ERROR, self->fail_code, "scripted failure");
		return NULL;
	}
	/* ten days ending 2026-12-01, priced from price_units */
	series = ticker_bar_series_new(symbol, NULL, TICKER_BAR_INTERVAL_DAY);
	first = ticker_day_from_ymd(2026, 11, 22);
	for (day = first; day <= first + 9; day++) {
		TickerBar bar = { 0 };

		if (from != TICKER_DAY_NONE && day < from)
			continue;
		bar.day = day;
		bar.close.units = self->price_units + (day - first);
		bar.open = bar.high = bar.low = bar.adj_close = bar.close;
		bar.volume = 100;
		ticker_bar_series_add(series, &bar);
	}
	return series;
}

static GPtrArray *
flaky_search(
	TickerLocalProvider  *provider,
	const gchar          *query,
	guint                 limit,
	GError              **error
){
	GPtrArray *hits;

	(void)provider;
	(void)query;
	(void)limit;
	(void)error;
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	/* O again, scored lower than the fixture's exact match */
	g_ptr_array_add(hits, ticker_search_hit_new("O", "Flaky O", TICKER_INSTRUMENT_KIND_EQUITY, 0.3));
	g_ptr_array_add(hits, ticker_search_hit_new("OXY", "Flaky Oxy", TICKER_INSTRUMENT_KIND_EQUITY, 0.7));
	return hits;
}

static void
test_flaky_class_init(
	TestFlakyClass *klass
){
	TickerLocalProviderClass *local;

	local = TICKER_LOCAL_PROVIDER_CLASS(klass);
	local->lookup_quote = flaky_quote;
	local->lookup_history = flaky_history;
	local->search = flaky_search;
}

static void
test_flaky_init(
	TestFlaky *self
){
	self->fail_code = -1;
	self->price_units = 10000000;
	self->last_from = TICKER_DAY_NONE;
}

static TestFlaky *
flaky_new(
	const gchar *name
){
	return g_object_new(TEST_TYPE_FLAKY, "name", name, NULL);
}

/* ---------------------------------------------------------------------------
 * A service fixture: in-memory store, providers "flaky", "backup", "fixture"
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerStore         *store;
	TickerConfig        *config;
	TickerMarketService *service;
	TestFlaky           *flaky;
	TestFlaky           *backup;
	guint                updates;
} ServiceFixture;

static void
on_updated(
	TickerMarketService      *service,
	TickerProviderCapability  capability,
	const gchar              *symbol,
	gpointer                  data
){
	(void)service;
	(void)capability;
	(void)symbol;
	((ServiceFixture *)data)->updates++;
}

static void
service_setup(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autofree gchar *dir = NULL;
	g_autoptr(TickerFixtureProvider) files = NULL;
	const gchar *order[] = { "flaky", "missing", "backup", "fixture", NULL };

	(void)data;
	fixture->store = ticker_store_new(":memory:", NULL);
	fixture->config = ticker_config_new();
	ticker_config_set_demo(fixture->config, FALSE);
	ticker_config_set_provider_order(fixture->config, TICKER_PROVIDER_CAPABILITY_NONE, order);
	fixture->service = ticker_market_service_new(fixture->store, fixture->config);
	fixture->flaky = flaky_new("flaky");
	fixture->backup = flaky_new("backup");
	fixture->backup->price_units = 20000000;
	dir = ticker_test_fixture_path("market", NULL);
	files = ticker_fixture_provider_new(dir);
	ticker_market_service_add_provider(fixture->service, TICKER_PROVIDER(fixture->flaky));
	ticker_market_service_add_provider(fixture->service, TICKER_PROVIDER(fixture->backup));
	ticker_market_service_add_provider(fixture->service, TICKER_PROVIDER(files));
	g_signal_connect(fixture->service, "updated", G_CALLBACK(on_updated), fixture);
}

static void
service_teardown(
	ServiceFixture *fixture,
	gconstpointer   data
){
	(void)data;
	g_clear_object(&fixture->service);
	g_clear_object(&fixture->flaky);
	g_clear_object(&fixture->backup);
	g_clear_object(&fixture->config);
	g_clear_object(&fixture->store);
}

static GPtrArray *
quotes(
	ServiceFixture       *fixture,
	const gchar * const  *symbols,
	TickerFetchPolicy     policy,
	GStrv                *failures,
	GError              **error
){
	TickerTestWait wait;
	GPtrArray *result;

	ticker_test_wait_init(&wait);
	ticker_market_service_quotes_async(fixture->service, symbols, policy, NULL,
		ticker_test_wait_callback, &wait);
	result = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&wait),
		failures, error);
	ticker_test_wait_clear(&wait);
	return result;
}

static TickerQuote *
one_quote(
	ServiceFixture     *fixture,
	const gchar        *symbol,
	TickerFetchPolicy   policy,
	GError            **error
){
	g_autoptr(GPtrArray) result = NULL;
	g_auto(GStrv) failures = NULL;
	const gchar *symbols[2];

	symbols[0] = symbol;
	symbols[1] = NULL;
	result = quotes(fixture, symbols, policy, &failures, error);
	if (result == NULL || result->len == 0) {
		if (failures != NULL)
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_FAILED, failures[0]);
		return NULL;
	}
	return ticker_quote_ref(g_ptr_array_index(result, 0));
}

/* ---------------------------------------------------------------------------
 * Configuration
 * ------------------------------------------------------------------------- */

/* writes @text to a fresh file named @name in a temporary directory */
static gchar *
write_temp(
	const gchar *name,
	const gchar *text,
	gint         mode
){
	g_autofree gchar *dir = NULL;
	gchar *path;

	dir = g_dir_make_tmp("ticker-config-XXXXXX", NULL);
	path = g_build_filename(dir, name, NULL);
	g_assert_true(g_file_set_contents(path, text, -1, NULL));
	g_chmod(path, mode);
	return path;
}

static void
test_config_defaults(
	void
){
	g_autoptr(TickerConfig) config = NULL;
	g_auto(GStrv) order = NULL;
	g_autoptr(GError) error = NULL;

	config = ticker_config_load("/nonexistent/libreticker/config.yaml", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_config_get_base_currency(config), ==, "USD");
	/* real providers by default: yahoo first, keyed ones only with a key */
	g_assert_false(ticker_config_get_demo(config));
	order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_QUOTE);
	g_assert_cmpstr(order[0], ==, "yahoo");
	g_assert_false(g_strv_contains((const gchar * const *)order, "demo"));
	g_assert_false(g_strv_contains((const gchar * const *)order, "fmp"));
	g_assert_true(g_strv_contains((const gchar * const *)order, "sec"));
	g_assert_cmpstr(order[g_strv_length(order) - 1], ==, "fixture");
	g_clear_pointer(&order, g_strfreev);

	/* a key brings its provider in, before the keyless stooq and sec */
	g_setenv("LIBRETICKER_FMP_KEY", "k", TRUE);
	order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_DIVIDENDS);
	g_unsetenv("LIBRETICKER_FMP_KEY");
	g_assert_cmpstr(order[0], ==, "yahoo");
	g_assert_cmpstr(order[1], ==, "fmp");
	g_clear_pointer(&order, g_strfreev);

	/* demo on: the demo market first */
	ticker_config_set_demo(config, TRUE);
	order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_QUOTE);
	g_assert_cmpstr(order[0], ==, "demo");
	g_assert_cmpint(ticker_config_get_cache_ttl(config, TICKER_PROVIDER_CAPABILITY_QUOTE), ==, 60);
	g_assert_true(g_str_has_suffix(ticker_config_get_fixture_directory(config), "/libreticker/fixtures"));
}

static void
test_config_file(
	void
){
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *yaml = NULL;
	g_auto(GStrv) quote_order = NULL;
	g_auto(GStrv) dividend_order = NULL;

	path = write_temp("config.yaml",
		"# my config\n"
		"database: ~/ticker-test.db\n"
		"base_currency: EUR\n"
		"demo: no\n"
		"providers:\n"
		"  order: [yahoo, stooq]\n"
		"  dividends: [alphavantage]\n"
		"cache:\n"
		"  quote: 15\n", 0600);
	config = ticker_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_config_get_base_currency(config), ==, "EUR");
	g_assert_false(ticker_config_get_demo(config));
	g_assert_true(g_str_has_prefix(ticker_config_get_database(config), g_get_home_dir()));
	quote_order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_QUOTE);
	g_assert_cmpuint(g_strv_length(quote_order), ==, 2);
	g_assert_cmpstr(quote_order[1], ==, "stooq");
	dividend_order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_DIVIDENDS);
	g_assert_cmpstr(dividend_order[0], ==, "alphavantage");
	g_assert_null(dividend_order[1]);
	g_assert_cmpint(ticker_config_get_cache_ttl(config, TICKER_PROVIDER_CAPABILITY_QUOTE), ==, 15);
	g_assert_cmpint(ticker_config_get_cache_ttl(config, TICKER_PROVIDER_CAPABILITY_HISTORY), ==, 43200);

	yaml = ticker_config_to_yaml(config);
	g_assert_nonnull(strstr(yaml, "base_currency: EUR"));
	g_assert_nonnull(strstr(yaml, "dividends: [alphavantage]"));
}

static void
test_config_errors(
	void
){
	static const struct {
		const gchar *text;
		const gchar *expect;
	} cases[] = {
		{ "databse: x\n", "databse" },
		{ "providers:\n  ordr: [a]\n", "providers.ordr" },
		{ "cache:\n  quote: soon\n", "quote" },
		{ "cache:\n  quote: -5\n", "negative" },
		{ "demo: maybe\n", "demo" },
		{ "base_currency: dollars\n", "base_currency" },
		{ "providers: [a, b]\n", "providers" },
		{ "- just\n- a list\n", "mapping" },
		{ "key: [unclosed\n", "config.yaml" }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(GError) error = NULL;
		g_autoptr(TickerConfig) config = NULL;
		g_autofree gchar *path = NULL;

		path = write_temp("config.yaml", cases[i].text, 0600);
		config = ticker_config_load(path, &error);
		g_assert_null(config);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
		if (strstr(error->message, cases[i].expect) == NULL)
			g_error("case %u: '%s' does not mention '%s'", i, error->message, cases[i].expect);
	}
}

static void
test_config_empty_file(
	void
){
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;

	path = write_temp("config.yaml", "# nothing configured yet\n", 0600);
	config = ticker_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_config_get_path(config), ==, path);
}

static void
test_config_secrets(
	void
){
	g_autoptr(TickerConfig) config = NULL;
	g_autofree gchar *config_path = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *secrets = NULL;
	g_autofree gchar *key = NULL;

	config_path = write_temp("config.yaml", "demo: false\n", 0600);
	dir = g_path_get_dirname(config_path);
	secrets = g_build_filename(dir, "secrets.yaml", NULL);
	g_assert_true(g_file_set_contents(secrets, "alphavantage: AV-SECRET\nfmp: ''\n", -1, NULL));

	/* group-readable: refused, with a warning */
	g_chmod(secrets, 0640);
	config = ticker_config_load(config_path, NULL);
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*readable by other users*");
	key = ticker_config_dup_secret(config, "alphavantage");
	g_test_assert_expected_messages();
	g_assert_null(key);
	g_clear_object(&config);

	/* private: read; an empty value is no key */
	g_chmod(secrets, 0600);
	config = ticker_config_load(config_path, NULL);
	key = ticker_config_dup_secret(config, "alphavantage");
	g_assert_cmpstr(key, ==, "AV-SECRET");
	g_clear_pointer(&key, g_free);
	g_assert_null(ticker_config_dup_secret(config, "fmp"));

	/* the environment wins */
	g_setenv("LIBRETICKER_ALPHAVANTAGE_KEY", "FROM-ENV", TRUE);
	key = ticker_config_dup_secret(config, "alphavantage");
	g_assert_cmpstr(key, ==, "FROM-ENV");
	g_unsetenv("LIBRETICKER_ALPHAVANTAGE_KEY");
}

/* ---------------------------------------------------------------------------
 * Routing
 * ------------------------------------------------------------------------- */

static void
test_cache_freshness(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	TickerQuote *quote;

	(void)data;
	quote = one_quote(fixture, "ko", TICKER_FETCH_CACHED, &error);
	g_assert_no_error(error);
	g_assert_cmpint(quote->price.units, ==, 10000000);
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);
	g_assert_cmpuint(fixture->updates, ==, 1);
	ticker_quote_unref(quote);

	/* fresh: answered from the store, no provider call, no update */
	fixture->flaky->price_units = 11000000;
	quote = one_quote(fixture, "KO", TICKER_FETCH_CACHED, &error);
	g_assert_cmpint(quote->price.units, ==, 10000000);
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);
	g_assert_cmpuint(fixture->updates, ==, 1);
	ticker_quote_unref(quote);

	/* refresh: asks again */
	quote = one_quote(fixture, "KO", TICKER_FETCH_REFRESH, &error);
	g_assert_cmpint(quote->price.units, ==, 11000000);
	g_assert_cmpuint(fixture->flaky->calls, ==, 2);
	ticker_quote_unref(quote);

	/* a TTL of zero always fetches */
	{
		g_autoptr(TickerConfig) cfg = NULL;
		g_autofree gchar *path = write_temp("config.yaml",
			"demo: false\nproviders:\n  order: [flaky]\ncache:\n  quote: 0\n", 0600);

		cfg = ticker_config_load(path, NULL);
		g_set_object(&fixture->config, cfg);
		g_clear_object(&fixture->service);
		fixture->service = ticker_market_service_new(fixture->store, cfg);
		ticker_market_service_add_provider(fixture->service, TICKER_PROVIDER(fixture->flaky));
		quote = one_quote(fixture, "KO", TICKER_FETCH_CACHED, &error);
		ticker_quote_unref(quote);
		g_assert_cmpuint(fixture->flaky->calls, ==, 3);
	}
}

static void
test_offline(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) result = NULL;
	g_auto(GStrv) failures = NULL;
	const gchar *symbols[] = { "PEP", NULL };
	TickerQuote *quote;

	(void)data;
	result = quotes(fixture, symbols, TICKER_FETCH_OFFLINE, &failures, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(result->len, ==, 0);
	g_assert_nonnull(failures);
	g_assert_nonnull(strstr(failures[0], "never been fetched"));
	g_assert_cmpuint(fixture->flaky->calls, ==, 0);

	quote = one_quote(fixture, "PEP", TICKER_FETCH_CACHED, &error);
	ticker_quote_unref(quote);
	quote = one_quote(fixture, "PEP", TICKER_FETCH_OFFLINE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);
	ticker_quote_unref(quote);
}

static void
test_fallback(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *provider = NULL;
	TickerQuote *quote;

	(void)data;
	/* the first provider is rate limited: the second answers */
	fixture->flaky->fail_code = TICKER_ERROR_RATE_LIMITED;
	quote = one_quote(fixture, "PEP", TICKER_FETCH_CACHED, &error);
	g_assert_no_error(error);
	g_assert_cmpint(quote->price.units, ==, 20000000);
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);
	g_assert_cmpuint(fixture->backup->calls, ==, 1);
	ticker_store_get_fetch_time(fixture->store, "PEP", TICKER_PROVIDER_CAPABILITY_QUOTE, &provider);
	g_assert_cmpstr(provider, ==, "backup");
	ticker_quote_unref(quote);

	/* everyone fails: the cached quote is served rather than nothing */
	fixture->backup->fail_code = TICKER_ERROR_NETWORK;
	quote = one_quote(fixture, "PEP", TICKER_FETCH_REFRESH, &error);
	g_assert_no_error(error);
	g_assert_cmpint(quote->price.units, ==, 20000000);
	ticker_quote_unref(quote);
}

static void
test_exhausted(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerBarSeries) bars = NULL;
	TickerTestWait wait;

	(void)data;
	/* no cache, everyone fails: the error names each provider and keeps
	 * the most serious code */
	fixture->flaky->fail_code = TICKER_ERROR_NETWORK;
	fixture->backup->fail_code = TICKER_ERROR_AUTH;
	ticker_test_wait_init(&wait);
	ticker_market_service_history_async(fixture->service, "NOPE", TICKER_DAY_NONE, TICKER_DAY_NONE,
		TICKER_FETCH_CACHED, NULL, ticker_test_wait_callback, &wait);
	bars = ticker_market_service_history_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_null(bars);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_AUTH);
	g_assert_nonnull(strstr(error->message, "flaky: scripted failure"));
	g_assert_nonnull(strstr(error->message, "missing: not available"));
	g_assert_nonnull(strstr(error->message, "fixture:"));
}

static void
test_non_fallthrough_error(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	TickerQuote *quote;

	(void)data;
	/* a store-level failure in a provider is not "try the next one" */
	fixture->flaky->fail_code = TICKER_ERROR_STORE;
	quote = one_quote(fixture, "KO", TICKER_FETCH_CACHED, &error);
	g_assert_null(quote);
	g_assert_cmpuint(fixture->backup->calls, ==, 0);
}

static void
test_partial_quotes(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) result = NULL;
	g_auto(GStrv) failures = NULL;
	const gchar *symbols[] = { "KO", "GHOST", "bad symbol;", "PEP", NULL };

	(void)data;
	result = quotes(fixture, symbols, TICKER_FETCH_CACHED, &failures, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(result->len, ==, 2);
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(result, 0))->symbol, ==, "KO");
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(result, 1))->symbol, ==, "PEP");
	g_assert_cmpuint(g_strv_length(failures), ==, 2);
}

static void
test_history_incremental(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerBarSeries) first = NULL;
	g_autoptr(TickerBarSeries) second = NULL;
	TickerTestWait wait;

	(void)data;
	ticker_test_wait_init(&wait);
	ticker_market_service_history_async(fixture->service, "KO", TICKER_DAY_NONE, TICKER_DAY_NONE,
		TICKER_FETCH_REFRESH, NULL, ticker_test_wait_callback, &wait);
	first = ticker_market_service_history_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(first), ==, 10);
	g_assert_cmpint(fixture->flaky->last_from, ==, TICKER_DAY_NONE);

	/* the second refresh asks only from a week before the newest bar */
	ticker_test_wait_init(&wait);
	ticker_market_service_history_async(fixture->service, "KO", ticker_day_from_ymd(2026, 11, 30),
		TICKER_DAY_NONE, TICKER_FETCH_REFRESH, NULL, ticker_test_wait_callback, &wait);
	second = ticker_market_service_history_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpint(fixture->flaky->last_from, ==, ticker_day_from_ymd(2026, 12, 1) - 7);
	g_assert_cmpuint(ticker_bar_series_get_n_bars(second), ==, 2);
}

static void
test_search_merge(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) hits = NULL;
	TickerTestWait wait;
	TickerSearchHit *top;
	guint i;
	guint seen_o;

	(void)data;
	ticker_test_wait_init(&wait);
	ticker_market_service_search_async(fixture->service, "o", 0, NULL, ticker_test_wait_callback, &wait);
	hits = ticker_market_service_search_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);

	/* O is found by three providers but listed once, with its best score */
	top = g_ptr_array_index(hits, 0);
	g_assert_cmpstr(top->symbol, ==, "O");
	g_assert_cmpfloat(top->score, ==, 1.0);
	seen_o = 0;
	for (i = 0; i < hits->len; i++)
		if (g_strcmp0(((TickerSearchHit *)g_ptr_array_index(hits, i))->symbol, "O") == 0)
			seen_o++;
	g_assert_cmpuint(seen_o, ==, 1);
	g_clear_pointer(&hits, g_ptr_array_unref);

	/* a blank query finds nothing */
	ticker_test_wait_init(&wait);
	ticker_market_service_search_async(fixture->service, "   ", 0, NULL, ticker_test_wait_callback, &wait);
	hits = ticker_market_service_search_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_cmpuint(hits->len, ==, 0);
}

static void
test_dividends_through_service(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) dividends = NULL;
	TickerTestWait wait;

	(void)data;
	/* flaky and backup have no dividends: unsupported falls to the fixture */
	ticker_test_wait_init(&wait);
	ticker_market_service_dividends_async(fixture->service, "O", ticker_day_from_ymd(2026, 9, 1),
		TICKER_DAY_NONE, TICKER_FETCH_CACHED, NULL, ticker_test_wait_callback, &wait);
	dividends = ticker_market_service_dividends_finish(fixture->service, ticker_test_wait_run(&wait),
		&error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(dividends->len, ==, 2);
	g_assert_cmpstr(((TickerDividend *)g_ptr_array_index(dividends, 0))->provider, ==, "fixture");
}

/* the quote of @symbol, asked for without waiting for the answer */
static void
quote_soon(
	ServiceFixture *fixture,
	const gchar    *symbol,
	GCancellable   *cancellable,
	TickerTestWait *wait
){
	const gchar *symbols[] = { symbol, NULL };

	ticker_test_wait_init(wait);
	ticker_market_service_quotes_async(fixture->service, symbols, TICKER_FETCH_CACHED, cancellable,
		ticker_test_wait_callback, wait);
	/* the call has returned: an answer arriving while another request is
	 * waited on (a waiter answered with its leader) is not synchronous */
	g_assert_null(wait->result);
	wait->returned = TRUE;
}

/* the same data asked for many times at once goes to the providers once;
 * a failure is shared; a cancelled first request hands over to the next */
static void
test_coalesced_fetches(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GCancellable) cancellable = g_cancellable_new();
	TickerTestWait waits[4];
	guint i;

	(void)data;

	/* four at once: one call, four quotes */
	for (i = 0; i < G_N_ELEMENTS(waits); i++)
		quote_soon(fixture, "PEP", NULL, &waits[i]);
	for (i = 0; i < G_N_ELEMENTS(waits); i++) {
		g_autoptr(GPtrArray) got = NULL;
		g_autoptr(GError) error = NULL;

		got = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&waits[i]), NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpuint(got->len, ==, 1);
		ticker_test_wait_clear(&waits[i]);
	}
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);

	/* every provider failing: the waiters share the failure, nothing is
	 * asked again for them */
	fixture->flaky->fail_code = TICKER_ERROR_NOT_FOUND;
	fixture->backup->fail_code = TICKER_ERROR_NOT_FOUND;
	fixture->flaky->calls = 0;
	for (i = 0; i < 3; i++)
		quote_soon(fixture, "GHOSTLY", NULL, &waits[i]);
	for (i = 0; i < 3; i++) {
		g_autoptr(GPtrArray) got = NULL;
		g_auto(GStrv) failures = NULL;
		g_autoptr(GError) error = NULL;

		got = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&waits[i]), &failures,
			&error);
		g_assert_no_error(error);
		g_assert_cmpuint(got->len, ==, 0);
		g_assert_nonnull(strstr(failures[0], "flaky does not know the symbol"));
		ticker_test_wait_clear(&waits[i]);
	}
	g_assert_cmpuint(fixture->flaky->calls, ==, 1);

	/* the first request cancelled: the second fetches for itself */
	fixture->flaky->fail_code = -1;
	fixture->backup->fail_code = -1;
	fixture->flaky->calls = 0;
	quote_soon(fixture, "KDP", cancellable, &waits[0]);
	quote_soon(fixture, "KDP", NULL, &waits[1]);
	g_cancellable_cancel(cancellable);
	{
		g_autoptr(GPtrArray) got = NULL;
		g_autoptr(GError) error = NULL;

		got = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&waits[0]), NULL, &error);
		g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		ticker_test_wait_clear(&waits[0]);
		g_clear_error(&error);
		g_clear_pointer(&got, g_ptr_array_unref);
		got = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&waits[1]), NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpuint(got->len, ==, 1);
		ticker_test_wait_clear(&waits[1]);
	}

	/* different data still goes at once */
	fixture->flaky->calls = 0;
	quote_soon(fixture, "AAPL", NULL, &waits[0]);
	quote_soon(fixture, "MSFT", NULL, &waits[1]);
	for (i = 0; i < 2; i++) {
		g_autoptr(GPtrArray) got = NULL;

		got = ticker_market_service_quotes_finish(fixture->service, ticker_test_wait_run(&waits[i]), NULL, NULL);
		g_assert_cmpuint(got->len, ==, 1);
		ticker_test_wait_clear(&waits[i]);
	}
	g_assert_cmpuint(fixture->flaky->calls, ==, 2);
}

/* a history cached before outliers were marked comes back marked, even
 * when the window asked for holds the outlier but not its neighbours */
static void
test_dividends_marked_on_load(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(GPtrArray) stored = NULL;
	g_autoptr(GPtrArray) served = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	const gchar *amounts[] = { "0.75", "0.75", "0.75", "51.06", "0.75", "0.75", "0.75", NULL };
	guint i;

	(void)data;
	stored = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; amounts[i] != NULL; i++) {
		TickerDecimal amount;
		TickerDividend *dividend;

		g_assert_true(ticker_decimal_parse(amounts[i], &amount, NULL));
		dividend = ticker_dividend_new("MO", "USD", ticker_day_from_ymd(2007, 1 + 2 * (gint)i, 15), &amount);
		dividend->frequency = TICKER_DIVIDEND_FREQUENCY_QUARTERLY;
		g_ptr_array_add(stored, dividend);
	}
	g_assert_true(ticker_store_replace_dividends(fixture->store, "MO", stored, &error));
	g_assert_true(ticker_store_note_fetch(fixture->store, "MO", TICKER_PROVIDER_CAPABILITY_DIVIDENDS, "yahoo",
		&error));
	g_assert_no_error(error);

	/* only the outlier's month */
	ticker_test_wait_init(&wait);
	ticker_market_service_dividends_async(fixture->service, "MO", ticker_day_from_ymd(2007, 7, 1),
		ticker_day_from_ymd(2007, 7, 31), TICKER_FETCH_OFFLINE, NULL, ticker_test_wait_callback, &wait);
	served = ticker_market_service_dividends_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(served->len, ==, 1);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(served, 0))->kind, ==, TICKER_DIVIDEND_KIND_SPECIAL);
	g_assert_cmpuint(fixture->flaky->calls, ==, 0);
}

#define ADD(path, func) \
	g_test_add(path, ServiceFixture, NULL, service_setup, func, service_teardown)


/* fundamentals nobody supplies are worked out from what is known */
static void
test_derived_fundamentals(
	ServiceFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerFundamentals) facts = NULL;
	g_autoptr(GError) error = NULL;
	TickerTestWait wait;
	gdouble value;

	(void)data;
	ticker_test_wait_init(&wait);
	ticker_market_service_fundamentals_async(fixture->service, "DRV", TICKER_FETCH_CACHED, NULL,
		ticker_test_wait_callback, &wait);
	facts = ticker_market_service_fundamentals_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpstr(facts->provider, ==, "derived");
	/* EPS: 2.00 for 2025, plus 2026's Q1 (0.60) minus 2025's (0.40) */
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_EPS_TTM, &value));
	g_assert_cmpfloat_with_epsilon(value, 2.20, 1e-9);
	/* one price behind P/E, market cap and yield (whichever provider quoted it) */
	{
		gdouble cap;
		gdouble pe;
		gdouble yield;
		gdouble price;

		g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_MARKET_CAP, &cap));
		price = cap / 1.0e6;   /* a million shares */
		g_assert_cmpfloat(price, >, 0.0);
		g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_PE_TTM, &pe));
		g_assert_cmpfloat_with_epsilon(pe, price / 2.20, 1e-6);
		g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_DIVIDEND_RATE, &value));
		g_assert_cmpfloat_with_epsilon(value, 2.0, 1e-9);
		g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_DIVIDEND_YIELD, &yield));
		g_assert_cmpfloat_with_epsilon(yield, 2.0 / price, 1e-9);
	}
	g_clear_pointer(&facts, ticker_fundamentals_unref);

	/* cached as from "derived": a second ask reads the store */
	ticker_test_wait_init(&wait);
	ticker_market_service_fundamentals_async(fixture->service, "DRV", TICKER_FETCH_OFFLINE, NULL,
		ticker_test_wait_callback, &wait);
	facts = ticker_market_service_fundamentals_finish(fixture->service, ticker_test_wait_run(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpstr(facts->provider, ==, "derived");
	g_clear_pointer(&facts, ticker_fundamentals_unref);
}

/* the computation itself, on hand-made inputs and a fixed day */
static void
test_derive_computation(
	void
){
	g_autoptr(TickerMetricSeries) eps = ticker_metric_series_new("X", "eps_diluted", "USD/shares");
	g_autoptr(TickerBarSeries) bars = ticker_bar_series_new("X", "USD", TICKER_BAR_INTERVAL_DAY);
	g_autoptr(TickerFundamentals) facts = NULL;
	g_autoptr(TickerQuote) quote = NULL;
	TickerMetricPoint point;
	TickerDecimal price;
	TickerBar bar;
	gdouble value;

	memset(&point, 0, sizeof point);
	point.period_end = ticker_day_parse("2025-12-31", NULL);
	g_strlcpy(point.fiscal_period, "FY", sizeof point.fiscal_period);
	point.value = 4.0;
	ticker_metric_series_add(eps, &point);
	/* a quarter after the year without its year-earlier match: the year stands */
	point.period_end = ticker_day_parse("2026-03-31", NULL);
	g_strlcpy(point.fiscal_period, "Q1", sizeof point.fiscal_period);
	point.value = 1.5;
	ticker_metric_series_add(eps, &point);
	g_assert_cmpfloat(ticker_metric_trailing_year(eps), ==, 4.0);

	/* bars: one older than a year is outside the range */
	memset(&bar, 0, sizeof bar);
	bar.day = ticker_day_parse("2025-01-02", NULL);
	g_assert_true(ticker_decimal_parse("500", &bar.high, NULL));
	g_assert_true(ticker_decimal_parse("1", &bar.low, NULL));
	ticker_bar_series_add(bars, &bar);
	bar.day = ticker_day_parse("2026-06-01", NULL);
	g_assert_true(ticker_decimal_parse("110", &bar.high, NULL));
	g_assert_true(ticker_decimal_parse("90", &bar.low, NULL));
	ticker_bar_series_add(bars, &bar);

	g_assert_true(ticker_decimal_parse("100", &price, NULL));
	quote = ticker_quote_new("X", "USD", &price);
	facts = ticker_fundamentals_derive("X", quote, bars, eps, NULL, NULL, ticker_day_parse("2026-07-01", NULL));
	g_assert_nonnull(facts);
	g_assert_cmpint(facts->as_of, ==, ticker_day_parse("2026-07-01", NULL));
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_PE_TTM, &value));
	g_assert_cmpfloat(value, ==, 25.0);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_HIGH_52W, &value));
	g_assert_cmpfloat(value, ==, 110.0);
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_LOW_52W, &value));
	g_assert_cmpfloat(value, ==, 90.0);
	/* no shares, no dividends: those metrics are absent, not zero */
	g_assert_false(ticker_fundamentals_get(facts, TICKER_METRIC_MARKET_CAP, &value));
	g_assert_false(ticker_fundamentals_get(facts, TICKER_METRIC_DIVIDEND_YIELD, &value));
	g_clear_pointer(&facts, ticker_fundamentals_unref);

	/* losses: an EPS but no P/E */
	g_clear_pointer(&eps, ticker_metric_series_unref);
	eps = ticker_metric_series_new("X", "eps_diluted", "USD/shares");
	point.period_end = ticker_day_parse("2025-12-31", NULL);
	g_strlcpy(point.fiscal_period, "FY", sizeof point.fiscal_period);
	point.value = -1.0;
	ticker_metric_series_add(eps, &point);
	facts = ticker_fundamentals_derive("X", quote, NULL, eps, NULL, NULL, ticker_day_parse("2026-07-01", NULL));
	g_assert_true(ticker_fundamentals_get(facts, TICKER_METRIC_EPS_TTM, &value));
	g_assert_false(ticker_fundamentals_get(facts, TICKER_METRIC_PE_TTM, &value));
	g_clear_pointer(&facts, ticker_fundamentals_unref);

	/* nothing at all */
	g_assert_null(ticker_fundamentals_derive("X", NULL, NULL, NULL, NULL, NULL, ticker_day_parse("2026-07-01", NULL)));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/config/defaults", test_config_defaults);
	ADD("/service/derived-fundamentals", test_derived_fundamentals);
	g_test_add_func("/derive/computation", test_derive_computation);
	g_test_add_func("/config/file", test_config_file);
	g_test_add_func("/config/errors", test_config_errors);
	g_test_add_func("/config/empty-file", test_config_empty_file);
	g_test_add_func("/config/secrets", test_config_secrets);
	ADD("/service/cache-freshness", test_cache_freshness);
	ADD("/service/offline", test_offline);
	ADD("/service/fallback", test_fallback);
	ADD("/service/exhausted", test_exhausted);
	ADD("/service/non-fallthrough", test_non_fallthrough_error);
	ADD("/service/partial-quotes", test_partial_quotes);
	ADD("/service/history-incremental", test_history_incremental);
	ADD("/service/search-merge", test_search_merge);
	ADD("/service/dividends", test_dividends_through_service);
	ADD("/service/dividends-marked-on-load", test_dividends_marked_on_load);
	ADD("/service/coalesced-fetches", test_coalesced_fetches);

	return g_test_run();
}
