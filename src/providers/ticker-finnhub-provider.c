/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-finnhub-provider.c - Finnhub (an API key, free tier 60 calls a
 * minute), sent in the X-Finnhub-Token header.
 *
 *   GET /quote?symbol=KO                 {c, d, dp, h, l, o, pc, t}
 *   GET /stock/profile2?symbol=KO        {name, exchange, currency, country,
 *                                         finnhubIndustry, weburl, ...}
 *   GET /stock/metric?symbol=KO&metric=all
 *                                        {"metric": {peTTM, epsTTM, beta, ...}}
 *   GET /search?q=..                     {"result": [{symbol, description, type}]}
 *
 * An unknown symbol is not an HTTP error here: the quote is all zeros
 * and the profile and metrics are empty objects. Percentages (yield,
 * payout) are percent; market capitalisation and shares are millions.
 * Dividend history and candles are paid tiers and not used.
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define FINNHUB_BASE_URL "https://finnhub.io/api/v1"

struct _TickerFinnhubProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_finnhub_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerFinnhubProvider, ticker_finnhub_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_finnhub_provider_iface_init))

static JsonObject *
object_answer(
	GBytes     *body,
	JsonNode  **root,
	GError    **error
){
	JsonObject *object;

	*root = ticker_json_parse(body, "finnhub", error);
	if (*root == NULL)
		return NULL;
	object = ticker_json_object(*root);
	if (object == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "finnhub: expected an object");
		return NULL;
	}
	return object;
}

static gboolean
finnhub_check_body(
	TickerHttpProvider  *self,
	guint                status,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	const gchar *message;

	(void)self;
	root = ticker_json_parse(body, "finnhub", NULL);
	message = ticker_json_get_string(ticker_json_object(root), "error");
	if (message == NULL)
		return TRUE;
	if (status == 429 || strstr(message, "limit") != NULL)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED, "finnhub: %s", message);
	else if (status == 401 || status == 403 || strstr(message, "API key") != NULL ||
	         strstr(message, "access") != NULL)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_AUTH, "finnhub: %s", message);
	else
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_FAILED, "finnhub: %s", message);
	return FALSE;
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *object;
	TickerQuote *quote;
	TickerDecimal price;
	gdouble value;
	gdouble high;
	gdouble low;
	gint64 stamp;

	(void)self;
	object = object_answer(body, &root, error);
	if (object == NULL)
		return NULL;
	if (!ticker_json_get_double(object, "c", &value) || value <= 0 || !ticker_http_decimal(value, 4, &price)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "finnhub does not know %s", call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, "USD", &price);
	if (ticker_json_get_double(object, "pc", &value) && value > 0 &&
	    ticker_http_decimal(value, 4, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (ticker_json_get_double(object, "h", &high) && ticker_json_get_double(object, "l", &low) && high > 0 &&
	    ticker_http_decimal(high, 4, &quote->high) && ticker_http_decimal(low, 4, &quote->low)) {
		quote->has_range = TRUE;
		if (!ticker_json_get_double(object, "o", &value) || !ticker_http_decimal(value, 4, &quote->open))
			quote->open = price;
	}
	if (ticker_json_get_int(object, "t", &stamp) && stamp > 0)
		quote->market_time = stamp * G_USEC_PER_SEC;
	ticker_quote_set_provider(quote, "finnhub");
	return quote;
}

static gpointer
parse_profile(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *object;
	TickerProfile *profile;

	(void)self;
	object = object_answer(body, &root, error);
	if (object == NULL)
		return NULL;
	if (ticker_json_get_string(object, "name") == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "finnhub does not know %s", call->symbol);
		return NULL;
	}
	profile = ticker_profile_new(call->symbol, TICKER_INSTRUMENT_KIND_EQUITY);
	ticker_profile_set_string(profile, "name", ticker_json_get_string(object, "name"));
	ticker_profile_set_string(profile, "exchange", ticker_json_get_string(object, "exchange"));
	ticker_profile_set_string(profile, "currency", ticker_json_get_string(object, "currency"));
	ticker_profile_set_string(profile, "country", ticker_json_get_string(object, "country"));
	ticker_profile_set_string(profile, "industry", ticker_json_get_string(object, "finnhubIndustry"));
	ticker_profile_set_string(profile, "website", ticker_json_get_string(object, "weburl"));
	ticker_profile_set_string(profile, "provider", "finnhub");
	return profile;
}

/* one fundamentals metric from the first of several names, scaled */
static void
take_metric(
	TickerFundamentals *fundamentals,
	JsonObject         *metrics,
	const gchar        *name,
	gdouble             scale,
	const gchar        *first,
	const gchar        *second
){
	gdouble value;

	if (ticker_json_get_double(metrics, first, &value) ||
	    (second != NULL && ticker_json_get_double(metrics, second, &value)))
		ticker_fundamentals_set(fundamentals, name, value * scale);
}

static gpointer
parse_fundamentals(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *metrics;
	TickerFundamentals *fundamentals;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	metrics = ticker_json_get_object(ticker_json_object(root), "metric");
	if (metrics == NULL || json_object_get_size(metrics) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "finnhub has no metrics for %s", call->symbol);
		return NULL;
	}
	fundamentals = ticker_fundamentals_new(call->symbol);
	take_metric(fundamentals, metrics, TICKER_METRIC_PE_TTM, 1.0, "peTTM", "peBasicExclExtraTTM");
	take_metric(fundamentals, metrics, TICKER_METRIC_EPS_TTM, 1.0, "epsTTM", "epsBasicExclExtraItemsTTM");
	take_metric(fundamentals, metrics, TICKER_METRIC_BETA, 1.0, "beta", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_HIGH_52W, 1.0, "52WeekHigh", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_LOW_52W, 1.0, "52WeekLow", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_DIVIDEND_YIELD, 0.01, "dividendYieldIndicatedAnnual",
		"currentDividendYieldTTM");
	take_metric(fundamentals, metrics, TICKER_METRIC_DIVIDEND_RATE, 1.0, "dividendPerShareAnnual",
		"dividendsPerShareTTM");
	take_metric(fundamentals, metrics, TICKER_METRIC_PAYOUT_RATIO, 0.01, "payoutRatioTTM", "payoutRatioAnnual");
	take_metric(fundamentals, metrics, TICKER_METRIC_MARKET_CAP, 1e6, "marketCapitalization", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_BOOK_VALUE, 1.0, "bookValuePerShareQuarterly", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_PRICE_TO_BOOK, 1.0, "pbQuarterly", "pbAnnual");
	take_metric(fundamentals, metrics, TICKER_METRIC_PROFIT_MARGIN, 0.01, "netProfitMarginTTM", NULL);
	take_metric(fundamentals, metrics, TICKER_METRIC_DEBT_TO_EQUITY, 1.0, "totalDebt/totalEquityQuarterly", NULL);
	ticker_fundamentals_set_provider(fundamentals, "finnhub");
	return fundamentals;
}

static TickerInstrumentKind
kind_of(
	const gchar *type
){
	if (type == NULL)
		return TICKER_INSTRUMENT_KIND_UNKNOWN;
	if (strcmp(type, "Common Stock") == 0 || strcmp(type, "REIT") == 0 || strcmp(type, "ADR") == 0 ||
	    strcmp(type, "MLP") == 0)
		return TICKER_INSTRUMENT_KIND_EQUITY;
	if (strcmp(type, "ETP") == 0 || strcmp(type, "Closed-End Fund") == 0 || strcmp(type, "Mutual Fund") == 0)
		return TICKER_INSTRUMENT_KIND_FUND;
	return TICKER_INSTRUMENT_KIND_UNKNOWN;
}

static gpointer
parse_search(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonArray *results;
	GPtrArray *hits;
	guint i;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	results = ticker_json_get_array(ticker_json_object(root), "result");
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	for (i = 0; results != NULL && i < json_array_get_length(results) && hits->len < call->limit; i++) {
		JsonObject *result = json_array_get_object_element(results, i);
		g_autofree gchar *symbol = ticker_symbol_normalize(ticker_json_get_string(result, "symbol") != NULL ?
			ticker_json_get_string(result, "symbol") : "");
		TickerSearchHit *hit;

		if (!ticker_symbol_is_valid(symbol))
			continue;
		hit = ticker_search_hit_new(symbol, ticker_json_get_string(result, "description"),
			kind_of(ticker_json_get_string(result, "type")), 1.0 / (i + 1));
		g_free(hit->provider);
		hit->provider = g_strdup("finnhub");
		g_ptr_array_add(hits, hit);
	}
	return hits;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
finnhub_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "finnhub";
}

static const gchar *
finnhub_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Finnhub";
}

static TickerProviderCapability
finnhub_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS |
		TICKER_PROVIDER_CAPABILITY_PROFILE | TICKER_PROVIDER_CAPABILITY_SEARCH;
}

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	return ticker_http_provider_url(self, "/quote", "symbol", symbol, NULL);
}

static void
finnhub_fetch_quotes_async(
	TickerProvider      *provider,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GError *error = NULL;

	if (!ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error)) {
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	ticker_http_provider_run_each(TICKER_HTTP_PROVIDER(provider), symbols, quote_url, parse_quote,
		(GDestroyNotify)ticker_quote_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(finnhub_fetch_quotes_finish, GPtrArray)

/* one request for one symbol through a parser, after the key check */
static void
one(
	TickerProvider      *provider,
	const gchar         *path,
	const gchar         *symbol,
	const gchar         *extra_name,
	const gchar         *extra_value,
	TickerHttpParseFunc  parse,
	GDestroyNotify       free_func,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *url = NULL;
	GError *error = NULL;

	if (!ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error)) {
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), path, "symbol", symbol, extra_name,
		extra_value, NULL);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, ticker_http_call_new(symbol), parse,
		free_func, cancellable, callback, user_data);
}

static void
finnhub_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	one(provider, "/stock/profile2", symbol, NULL, NULL, parse_profile, (GDestroyNotify)ticker_profile_unref,
		cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(finnhub_fetch_profile_finish, TickerProfile)

static void
finnhub_fetch_fundamentals_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	one(provider, "/stock/metric", symbol, "metric", "all", parse_fundamentals,
		(GDestroyNotify)ticker_fundamentals_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(finnhub_fetch_fundamentals_finish, TickerFundamentals)

static void
finnhub_search_async(
	TickerProvider      *provider,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *url = NULL;
	TickerHttpCall *call;
	GError *error = NULL;

	if (!ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error)) {
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), "/search", "q", query, NULL);
	call = ticker_http_call_new(NULL);
	call->query = g_strdup(query);
	call->limit = limit > 0 ? limit : 10;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_search,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(finnhub_search_finish, GPtrArray)

static void
ticker_finnhub_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = finnhub_get_name;
	iface->get_label = finnhub_get_label;
	iface->get_capabilities = finnhub_get_capabilities;
	iface->fetch_quotes_async = finnhub_fetch_quotes_async;
	iface->fetch_quotes_finish = finnhub_fetch_quotes_finish;
	iface->fetch_profile_async = finnhub_fetch_profile_async;
	iface->fetch_profile_finish = finnhub_fetch_profile_finish;
	iface->fetch_fundamentals_async = finnhub_fetch_fundamentals_async;
	iface->fetch_fundamentals_finish = finnhub_fetch_fundamentals_finish;
	iface->search_async = finnhub_search_async;
	iface->search_finish = finnhub_search_finish;
}

static void
ticker_finnhub_provider_class_init(
	TickerFinnhubProviderClass *klass
){
	TICKER_HTTP_PROVIDER_CLASS(klass)->check_body = finnhub_check_body;
}

static void
ticker_finnhub_provider_init(
	TickerFinnhubProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), FINNHUB_BASE_URL);
	ticker_http_provider_set_key_header(TICKER_HTTP_PROVIDER(self), "X-Finnhub-Token", "");
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 55);
}

/**
 * ticker_finnhub_provider_new:
 *
 * Returns: (transfer full): a Finnhub provider; give it a key with
 *   ticker_http_provider_set_api_key()
 */
TickerFinnhubProvider *
ticker_finnhub_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_FINNHUB_PROVIDER, NULL);
}
