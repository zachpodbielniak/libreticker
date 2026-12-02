/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-fmp-provider.c - Financial Modeling Prep (an API key, ?apikey=),
 * its "stable" API.
 *
 *   GET /quote?symbol=KO                          [{price, previousClose, ...}]
 *   GET /historical-price-eod/full?symbol=KO&from=..&to=..
 *                                                 [{date, open, high, low, close, volume}]
 *   GET /dividends?symbol=KO                      [{date, recordDate, paymentDate,
 *                                                   declarationDate, dividend,
 *                                                   adjDividend, frequency}]
 *   GET /splits?symbol=KO                         [{date, numerator, denominator}]
 *   GET /profile?symbol=KO                        [{companyName, exchange, sector, ...}]
 *   GET /search-symbol?query=..&limit=..          [{symbol, name, exchange}]
 *
 * An unknown symbol is an empty list; errors come as {"Error Message":
 * ".."} (an invalid key, a plan limit). The dividends carry all four
 * dates, which is what the merge wants from a second source.
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define FMP_BASE_URL "https://financialmodelingprep.com/stable"

struct _TickerFmpProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_fmp_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerFmpProvider, ticker_fmp_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_fmp_provider_iface_init))

static gboolean
fmp_check_body(
	TickerHttpProvider  *self,
	guint                status,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *lower = NULL;
	const gchar *message;
	gint code;

	(void)self;
	root = ticker_json_parse(body, "fmp", NULL);
	message = ticker_json_get_string(ticker_json_object(root), "Error Message");
	if (message == NULL)
		return TRUE;
	lower = g_ascii_strdown(message, -1);
	if (strstr(lower, "limit") != NULL || status == 429)
		code = TICKER_ERROR_RATE_LIMITED;
	else if (strstr(lower, "api key") != NULL || strstr(lower, "apikey") != NULL || status == 401 || status == 403)
		code = TICKER_ERROR_AUTH;
	else if (strstr(lower, "subscription") != NULL || strstr(lower, "plan") != NULL)
		code = TICKER_ERROR_UNSUPPORTED;
	else
		code = TICKER_ERROR_FAILED;
	g_set_error(error, TICKER_ERROR, code, "fmp: %s", message);
	return FALSE;
}

/* the answer's list; an empty one means the symbol is unknown */
static JsonArray *
list_answer(
	GBytes       *body,
	const gchar  *symbol,
	gboolean      empty_is_unknown,
	JsonNode    **root,
	GError      **error
){
	JsonArray *list;

	*root = ticker_json_parse(body, "fmp", error);
	if (*root == NULL)
		return NULL;
	list = ticker_json_array(*root);
	if (list == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "fmp: expected a list");
		return NULL;
	}
	if (empty_is_unknown && json_array_get_length(list) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "fmp does not know %s", symbol);
		return NULL;
	}
	return list;
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonArray *list;
	JsonObject *row;
	TickerQuote *quote;
	TickerDecimal price;
	gdouble value;
	gdouble high;
	gdouble low;
	gint64 integer;

	(void)self;
	list = list_answer(body, call->symbol, TRUE, &root, error);
	if (list == NULL)
		return NULL;
	row = json_array_get_object_element(list, 0);
	if (!ticker_json_get_double(row, "price", &value) || !ticker_http_decimal(value, 4, &price)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "fmp has no price for %s", call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, "USD", &price);
	if (ticker_json_get_double(row, "previousClose", &value) && ticker_http_decimal(value, 4, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (ticker_json_get_double(row, "dayHigh", &high) && ticker_json_get_double(row, "dayLow", &low) &&
	    ticker_http_decimal(high, 4, &quote->high) && ticker_http_decimal(low, 4, &quote->low)) {
		quote->has_range = TRUE;
		if (!ticker_json_get_double(row, "open", &value) || !ticker_http_decimal(value, 4, &quote->open))
			quote->open = price;
	}
	if (ticker_json_get_int(row, "volume", &integer))
		quote->volume = integer;
	if (ticker_json_get_int(row, "timestamp", &integer) && integer > 0)
		quote->market_time = integer * G_USEC_PER_SEC;
	ticker_quote_set_provider(quote, "fmp");
	return quote;
}

static gpointer
parse_history(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	TickerBarSeries *series;
	JsonArray *list;
	guint i;

	(void)self;
	list = list_answer(body, call->symbol, FALSE, &root, error);
	if (list == NULL)
		return NULL;
	series = ticker_bar_series_new(call->symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	/* newest first in the answer; the series sorts itself */
	for (i = 0; i < json_array_get_length(list); i++) {
		JsonObject *row = json_array_get_object_element(list, i);
		TickerBar bar;
		gdouble open;
		gdouble high;
		gdouble low;
		gdouble close;
		gdouble adj;
		gint64 volume;

		memset(&bar, 0, sizeof bar);
		bar.day = ticker_json_get_day(row, "date");
		if (bar.day == TICKER_DAY_NONE || !ticker_json_get_double(row, "close", &close))
			continue;
		if ((call->from != TICKER_DAY_NONE && bar.day < call->from) ||
		    (call->to != TICKER_DAY_NONE && bar.day > call->to))
			continue;
		if (!ticker_json_get_double(row, "open", &open))
			open = close;
		if (!ticker_json_get_double(row, "high", &high))
			high = MAX(open, close);
		if (!ticker_json_get_double(row, "low", &low))
			low = MIN(open, close);
		if (!ticker_json_get_double(row, "adjClose", &adj))
			adj = close;
		if (!ticker_http_decimal(open, 4, &bar.open) || !ticker_http_decimal(high, 4, &bar.high) ||
		    !ticker_http_decimal(low, 4, &bar.low) || !ticker_http_decimal(close, 4, &bar.close) ||
		    !ticker_http_decimal(adj, 4, &bar.adj_close))
			continue;
		bar.volume = ticker_json_get_int(row, "volume", &volume) ? volume : 0;
		ticker_bar_series_add(series, &bar);
	}
	ticker_bar_series_set_provider(series, "fmp");
	return series;
}

static TickerDividendFrequency
frequency_of(
	const gchar *text
){
	g_autofree gchar *lower = NULL;

	if (text == NULL)
		return TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	lower = g_ascii_strdown(text, -1);
	if (strstr(lower, "month") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_MONTHLY;
	if (strstr(lower, "quarter") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_QUARTERLY;
	if (strstr(lower, "semi") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL;
	if (strstr(lower, "annual") != NULL || strstr(lower, "year") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_ANNUAL;
	if (strstr(lower, "week") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_WEEKLY;
	if (strstr(lower, "irregular") != NULL || strstr(lower, "special") != NULL)
		return TICKER_DIVIDEND_FREQUENCY_IRREGULAR;
	return TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
}

static gpointer
parse_dividends(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	GPtrArray *dividends;
	JsonArray *list;
	guint i;

	(void)self;
	list = list_answer(body, call->symbol, FALSE, &root, error);
	if (list == NULL)
		return NULL;
	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; i < json_array_get_length(list); i++) {
		JsonObject *row = json_array_get_object_element(list, i);
		TickerDividend *dividend;
		TickerDecimal amount;
		TickerDecimal adjusted;
		TickerDay ex_day;

		ex_day = ticker_json_get_day(row, "date");
		if (ex_day == TICKER_DAY_NONE || !ticker_json_get_decimal(row, "dividend", &amount) ||
		    ticker_decimal_sign(&amount) <= 0)
			continue;
		if ((call->from != TICKER_DAY_NONE && ex_day < call->from) ||
		    (call->to != TICKER_DAY_NONE && ex_day > call->to))
			continue;
		dividend = ticker_dividend_new(call->symbol, "USD", ex_day, &amount);
		if (ticker_json_get_decimal(row, "adjDividend", &adjusted) && ticker_decimal_sign(&adjusted) > 0)
			dividend->adjusted_amount = adjusted;
		dividend->record_day = ticker_json_get_day(row, "recordDate");
		dividend->pay_day = ticker_json_get_day(row, "paymentDate");
		dividend->declared_day = ticker_json_get_day(row, "declarationDate");
		dividend->frequency = frequency_of(ticker_json_get_string(row, "frequency"));
		ticker_dividend_set_provider(dividend, "fmp");
		g_ptr_array_add(dividends, dividend);
	}
	g_ptr_array_sort_values(dividends, (GCompareFunc)ticker_dividend_compare);
	ticker_dividends_infer_frequency(dividends);
	return dividends;
}

static gpointer
parse_splits(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	GPtrArray *splits;
	JsonArray *list;
	guint i;

	(void)self;
	list = list_answer(body, call->symbol, FALSE, &root, error);
	if (list == NULL)
		return NULL;
	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	for (i = json_array_get_length(list); i > 0; i--) {
		JsonObject *row = json_array_get_object_element(list, i - 1);
		TickerSplit *split;
		gint64 numerator;
		gint64 denominator;
		TickerDay day;

		day = ticker_json_get_day(row, "date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_int(row, "numerator", &numerator) ||
		    !ticker_json_get_int(row, "denominator", &denominator) || numerator <= 0 || denominator <= 0 ||
		    numerator > G_MAXUINT32 || denominator > G_MAXUINT32 || numerator == denominator)
			continue;
		if ((call->from != TICKER_DAY_NONE && day < call->from) || (call->to != TICKER_DAY_NONE && day > call->to))
			continue;
		split = ticker_split_new(call->symbol, day, (guint32)numerator, (guint32)denominator);
		ticker_split_set_provider(split, "fmp");
		g_ptr_array_add(splits, split);
	}
	return splits;
}

/* a boolean member, FALSE when missing or not a boolean */
static gboolean
json_flag(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return FALSE;
	node = json_object_get_member(object, name);
	return JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_BOOLEAN &&
		json_node_get_boolean(node);
}

static gpointer
parse_profile(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonArray *list;
	JsonObject *row;
	TickerProfile *profile;

	(void)self;
	list = list_answer(body, call->symbol, TRUE, &root, error);
	if (list == NULL)
		return NULL;
	row = json_array_get_object_element(list, 0);
	profile = ticker_profile_new(call->symbol, TICKER_INSTRUMENT_KIND_EQUITY);
	/* isEtf / isFund are booleans: an ETF, or another (mutual) fund */
	if (json_flag(row, "isEtf")) {
		profile->kind = TICKER_INSTRUMENT_KIND_FUND;
		profile->fund_kind = TICKER_FUND_KIND_ETF;
	} else if (json_flag(row, "isFund")) {
		profile->kind = TICKER_INSTRUMENT_KIND_FUND;
		profile->fund_kind = TICKER_FUND_KIND_MUTUAL_FUND;
	}
	ticker_profile_set_string(profile, "name", ticker_json_get_string(row, "companyName"));
	ticker_profile_set_string(profile, "exchange", ticker_json_get_string(row, "exchangeFullName") != NULL ?
		ticker_json_get_string(row, "exchangeFullName") : ticker_json_get_string(row, "exchange"));
	ticker_profile_set_string(profile, "currency", ticker_json_get_string(row, "currency"));
	ticker_profile_set_string(profile, "sector", ticker_json_get_string(row, "sector"));
	ticker_profile_set_string(profile, "industry", ticker_json_get_string(row, "industry"));
	ticker_profile_set_string(profile, "country", ticker_json_get_string(row, "country"));
	ticker_profile_set_string(profile, "description", ticker_json_get_string(row, "description"));
	ticker_profile_set_string(profile, "website", ticker_json_get_string(row, "website"));
	ticker_profile_set_string(profile, "cik", ticker_json_get_string(row, "cik"));
	ticker_profile_set_string(profile, "cusip", ticker_json_get_string(row, "cusip"));
	ticker_profile_set_string(profile, "isin", ticker_json_get_string(row, "isin"));
	ticker_profile_set_string(profile, "provider", "fmp");
	return profile;
}

static gpointer
parse_search(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	GPtrArray *hits;
	JsonArray *list;
	guint i;

	(void)self;
	list = list_answer(body, NULL, FALSE, &root, error);
	if (list == NULL)
		return NULL;
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	for (i = 0; i < json_array_get_length(list) && hits->len < call->limit; i++) {
		JsonObject *row = json_array_get_object_element(list, i);
		g_autofree gchar *symbol = ticker_symbol_normalize(ticker_json_get_string(row, "symbol") != NULL ?
			ticker_json_get_string(row, "symbol") : "");
		TickerSearchHit *hit;

		if (!ticker_symbol_is_valid(symbol))
			continue;
		hit = ticker_search_hit_new(symbol, ticker_json_get_string(row, "name"), TICKER_INSTRUMENT_KIND_UNKNOWN,
			1.0 / (i + 1));
		g_free(hit->exchange);
		hit->exchange = g_strdup(ticker_json_get_string(row, "exchange"));
		g_free(hit->provider);
		hit->provider = g_strdup("fmp");
		g_ptr_array_add(hits, hit);
	}
	return hits;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
fmp_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "fmp";
}

static const gchar *
fmp_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Financial Modeling Prep";
}

static TickerProviderCapability
fmp_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_HISTORY |
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS | TICKER_PROVIDER_CAPABILITY_SPLITS |
		TICKER_PROVIDER_CAPABILITY_PROFILE | TICKER_PROVIDER_CAPABILITY_SEARCH;
}

/* one GET of @path for @symbol, after the key check */
static void
fetch(
	TickerProvider      *provider,
	const gchar         *path,
	TickerHttpCall      *call,
	const gchar         *from,
	const gchar         *to,
	TickerHttpParseFunc  parse,
	GDestroyNotify       free_func,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *url = NULL;
	GError *error = NULL;

	if (!ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error)) {
		ticker_http_call_free(call);
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), path, "symbol", call->symbol, "from", from,
		"to", to, NULL);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse, free_func, cancellable, callback,
		user_data);
}

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	return ticker_http_provider_url(self, "/quote", "symbol", symbol, NULL);
}

static void
fmp_fetch_quotes_async(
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

TICKER_HTTP_DEFINE_FINISH(fmp_fetch_quotes_finish, GPtrArray)

static void
fmp_fetch_history_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *start = from != TICKER_DAY_NONE ? ticker_day_to_iso(from) : g_strdup("1970-01-01");
	g_autofree gchar *end = to != TICKER_DAY_NONE ? ticker_day_to_iso(to) : NULL;
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	fetch(provider, "/historical-price-eod/full", call, start, end, parse_history,
		(GDestroyNotify)ticker_bar_series_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(fmp_fetch_history_finish, TickerBarSeries)

static void
fmp_fetch_dividends_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	fetch(provider, "/dividends", call, NULL, NULL, parse_dividends, (GDestroyNotify)g_ptr_array_unref,
		cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(fmp_fetch_dividends_finish, GPtrArray)

static void
fmp_fetch_splits_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	fetch(provider, "/splits", call, NULL, NULL, parse_splits, (GDestroyNotify)g_ptr_array_unref, cancellable,
		callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(fmp_fetch_splits_finish, GPtrArray)

static void
fmp_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	fetch(provider, "/profile", ticker_http_call_new(symbol), NULL, NULL, parse_profile,
		(GDestroyNotify)ticker_profile_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(fmp_fetch_profile_finish, TickerProfile)

static void
fmp_search_async(
	TickerProvider      *provider,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *count = NULL;
	g_autofree gchar *url = NULL;
	TickerHttpCall *call;
	GError *error = NULL;

	if (!ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error)) {
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	call = ticker_http_call_new(NULL);
	call->limit = limit > 0 ? limit : 10;
	count = g_strdup_printf("%u", call->limit);
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), "/search-symbol", "query", query, "limit",
		count, NULL);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_search,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(fmp_search_finish, GPtrArray)

static void
ticker_fmp_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = fmp_get_name;
	iface->get_label = fmp_get_label;
	iface->get_capabilities = fmp_get_capabilities;
	iface->fetch_quotes_async = fmp_fetch_quotes_async;
	iface->fetch_quotes_finish = fmp_fetch_quotes_finish;
	iface->fetch_history_async = fmp_fetch_history_async;
	iface->fetch_history_finish = fmp_fetch_history_finish;
	iface->fetch_dividends_async = fmp_fetch_dividends_async;
	iface->fetch_dividends_finish = fmp_fetch_dividends_finish;
	iface->fetch_splits_async = fmp_fetch_splits_async;
	iface->fetch_splits_finish = fmp_fetch_splits_finish;
	iface->fetch_profile_async = fmp_fetch_profile_async;
	iface->fetch_profile_finish = fmp_fetch_profile_finish;
	iface->search_async = fmp_search_async;
	iface->search_finish = fmp_search_finish;
}

static void
ticker_fmp_provider_class_init(
	TickerFmpProviderClass *klass
){
	TICKER_HTTP_PROVIDER_CLASS(klass)->check_body = fmp_check_body;
}

static void
ticker_fmp_provider_init(
	TickerFmpProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), FMP_BASE_URL);
	ticker_http_provider_set_key_parameter(TICKER_HTTP_PROVIDER(self), "apikey");
	/* the free plan: 250 calls a day; spread them */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 60);
}

/**
 * ticker_fmp_provider_new:
 *
 * Returns: (transfer full): a Financial Modeling Prep provider; give it a
 *   key with ticker_http_provider_set_api_key()
 */
TickerFmpProvider *
ticker_fmp_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_FMP_PROVIDER, NULL);
}
