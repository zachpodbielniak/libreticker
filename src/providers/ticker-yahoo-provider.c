/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-yahoo-provider.c - Yahoo Finance, without a key.
 *
 * Everything but search comes from one endpoint, the chart:
 *
 *   GET /v8/finance/chart/KO?range=1d&interval=1d               quote, profile
 *   GET /v8/finance/chart/KO?period1=..&period2=..&interval=1d
 *       &events=div,split                                         history
 *   GET /v8/finance/chart/KO?period1=-631152000&period2=..&interval=1wk
 *       &events=div,split                                         dividends, splits
 *   GET /v1/finance/search?q=..&quotesCount=..                    search
 *
 * A chart answer is {"chart": {"result": [ {meta, timestamp[],
 * events: {dividends: {ts: {amount, date}}, splits: {ts: {date,
 * numerator, denominator}}}, indicators: {quote: [{open[], high[], low[],
 * close[], volume[]}], adjclose: [{adjclose[]}]}} ], "error": null}};
 * an unknown symbol is "result": null with "error": {"code": "Not Found"}.
 *
 * "range=max" is not used: its answers leave out decades of dividends
 * (KO's stop in 2004, then jump to the latest). An explicit start in 1950
 * returns them all; weekly bars keep that answer small.
 *
 * Yahoo's dividend amounts are already restated for later splits: the
 * as-paid amount is worked out from the splits in the same answer. Its
 * symbols write a class with a dash (BRK-B for BRK.B).
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define YAHOO_BASE_URL "https://query1.finance.yahoo.com"

/* 1950-01-01: before any history Yahoo has */
#define YAHOO_EPOCH    (-631152000)

struct _TickerYahooProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_yahoo_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerYahooProvider, ticker_yahoo_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_yahoo_provider_iface_init))

/* ---------------------------------------------------------------------------
 * Answers
 * ------------------------------------------------------------------------- */

/* "BRK.B" -> "BRK-B" */
static gchar *
yahoo_symbol(
	const gchar *symbol
){
	gchar *out;

	out = g_strdup(symbol);
	g_strdelimit(out, ".", '-');
	return out;
}

/* the one chart result of an answer, or an error; *root keeps it alive */
static JsonObject *
chart_result(
	GBytes     *body,
	JsonNode  **root,
	GError    **error
){
	JsonObject *chart;
	JsonObject *problem;
	JsonArray *results;

	*root = ticker_json_parse(body, "yahoo", error);
	if (*root == NULL)
		return NULL;
	chart = ticker_json_get_object(ticker_json_object(*root), "chart");
	problem = ticker_json_get_object(chart, "error");
	if (problem != NULL) {
		const gchar *description = ticker_json_get_string(problem, "description");

		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "yahoo: %s",
			description != NULL ? description : "no data for the symbol");
		return NULL;
	}
	results = ticker_json_get_array(chart, "result");
	if (results == NULL || json_array_get_length(results) == 0 ||
	    !JSON_NODE_HOLDS_OBJECT(json_array_get_element(results, 0))) {
		g_set_error_literal(error, TICKER_ERROR, chart == NULL ? TICKER_ERROR_PARSE : TICKER_ERROR_NOT_FOUND,
			"yahoo: the answer has no chart");
		return NULL;
	}
	return json_array_get_object_element(results, 0);
}

/* a 404 carries the same chart error: read it, so the message is Yahoo's */
static gboolean
yahoo_check_body(
	TickerHttpProvider  *self,
	guint                status,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;

	(void)self;
	if (status != 404)
		return TRUE;
	if (chart_result(body, &root, error) == NULL && *error != NULL &&
	    (*error)->code == TICKER_ERROR_NOT_FOUND)
		return FALSE;
	g_clear_error(error);
	return TRUE;
}

static TickerInstrumentKind
kind_of(
	const gchar    *type,
	TickerFundKind *fund_kind
){
	*fund_kind = TICKER_FUND_KIND_ETF;
	if (type == NULL)
		return TICKER_INSTRUMENT_KIND_UNKNOWN;
	if (g_ascii_strcasecmp(type, "EQUITY") == 0)
		return TICKER_INSTRUMENT_KIND_EQUITY;
	if (g_ascii_strcasecmp(type, "ETF") == 0)
		return TICKER_INSTRUMENT_KIND_FUND;
	if (g_ascii_strcasecmp(type, "MUTUALFUND") == 0) {
		*fund_kind = TICKER_FUND_KIND_MUTUAL_FUND;
		return TICKER_INSTRUMENT_KIND_FUND;
	}
	if (g_ascii_strcasecmp(type, "MONEYMARKET") == 0)
		return TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT;
	if (g_ascii_strcasecmp(type, "INDEX") == 0)
		return TICKER_INSTRUMENT_KIND_INDEX;
	if (g_ascii_strcasecmp(type, "CRYPTOCURRENCY") == 0)
		return TICKER_INSTRUMENT_KIND_CRYPTO;
	if (g_ascii_strcasecmp(type, "FUTURE") == 0)
		return TICKER_INSTRUMENT_KIND_FUTURE;
	if (g_ascii_strcasecmp(type, "OPTION") == 0)
		return TICKER_INSTRUMENT_KIND_OPTION;
	return TICKER_INSTRUMENT_KIND_UNKNOWN;
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *result;
	JsonObject *meta;
	TickerQuote *quote;
	TickerDecimal price;
	gdouble value;
	gdouble high;
	gdouble low;
	gint64 integer;

	(void)self;
	result = chart_result(body, &root, error);
	if (result == NULL)
		return NULL;
	meta = ticker_json_get_object(result, "meta");
	if (!ticker_json_get_double(meta, "regularMarketPrice", &value) || !ticker_http_decimal(value, 4, &price)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "yahoo: no price for %s", call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, ticker_json_get_string(meta, "currency"), &price);
	/* previousClose is yesterday's close; chartPreviousClose is the close
	 * before the chart's range, the same thing for a one-day range */
	if ((ticker_json_get_double(meta, "previousClose", &value) ||
	     ticker_json_get_double(meta, "chartPreviousClose", &value)) &&
	    ticker_http_decimal(value, 4, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (ticker_json_get_double(meta, "regularMarketDayHigh", &high) &&
	    ticker_json_get_double(meta, "regularMarketDayLow", &low) &&
	    ticker_http_decimal(high, 4, &quote->high) && ticker_http_decimal(low, 4, &quote->low)) {
		quote->has_range = TRUE;
		quote->open = quote->previous_close;
		if (ticker_json_get_double(meta, "regularMarketOpen", &value))
			ticker_http_decimal(value, 4, &quote->open);
	}
	if (ticker_json_get_int(meta, "regularMarketVolume", &integer))
		quote->volume = integer;
	if (ticker_json_get_int(meta, "regularMarketTime", &integer))
		quote->market_time = integer * G_USEC_PER_SEC;
	ticker_quote_set_provider(quote, "yahoo");
	return quote;
}

/* the value at @index of a numeric array, or FALSE for null */
static gboolean
array_double(
	JsonArray *array,
	guint      index,
	gdouble   *out
){
	if (array == NULL || index >= json_array_get_length(array))
		return FALSE;
	return ticker_json_node_get_double(json_array_get_element(array, index), out);
}

static gpointer
parse_history(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(TickerBarSeries) series = NULL;
	JsonObject *result;
	JsonObject *quote;
	JsonArray *stamps;
	JsonArray *opens;
	JsonArray *highs;
	JsonArray *lows;
	JsonArray *closes;
	JsonArray *volumes;
	JsonArray *adjusted;
	guint i;

	(void)self;
	result = chart_result(body, &root, error);
	if (result == NULL)
		return NULL;
	stamps = ticker_json_get_array(result, "timestamp");
	quote = json_array_get_length(ticker_json_get_array(ticker_json_get_object(result, "indicators"), "quote")) > 0 ?
		json_array_get_object_element(ticker_json_get_array(ticker_json_get_object(result, "indicators"),
			"quote"), 0) : NULL;
	opens = ticker_json_get_array(quote, "open");
	highs = ticker_json_get_array(quote, "high");
	lows = ticker_json_get_array(quote, "low");
	closes = ticker_json_get_array(quote, "close");
	volumes = ticker_json_get_array(quote, "volume");
	{
		JsonArray *list = ticker_json_get_array(ticker_json_get_object(result, "indicators"), "adjclose");

		adjusted = list != NULL && json_array_get_length(list) > 0 ?
			ticker_json_get_array(json_array_get_object_element(list, 0), "adjclose") : NULL;
	}
	series = ticker_bar_series_new(call->symbol,
		ticker_json_get_string(ticker_json_get_object(result, "meta"), "currency"), TICKER_BAR_INTERVAL_DAY);
	for (i = 0; stamps != NULL && i < json_array_get_length(stamps); i++) {
		TickerBar bar;
		gdouble open;
		gdouble high;
		gdouble low;
		gdouble close;
		gdouble adj;
		gdouble volume;
		gdouble stamp;

		/* a row with no close (a holiday, a halted day) is not a bar */
		if (!ticker_json_node_get_double(json_array_get_element(stamps, i), &stamp) ||
		    !array_double(closes, i, &close))
			continue;
		memset(&bar, 0, sizeof bar);
		bar.day = ticker_unix_to_market_day((gint64)stamp);
		if ((call->from != TICKER_DAY_NONE && bar.day < call->from) ||
		    (call->to != TICKER_DAY_NONE && bar.day > call->to))
			continue;
		if (!array_double(opens, i, &open))
			open = close;
		if (!array_double(highs, i, &high))
			high = MAX(open, close);
		if (!array_double(lows, i, &low))
			low = MIN(open, close);
		if (!array_double(adjusted, i, &adj))
			adj = close;
		if (!ticker_http_decimal(open, 4, &bar.open) || !ticker_http_decimal(high, 4, &bar.high) ||
		    !ticker_http_decimal(low, 4, &bar.low) || !ticker_http_decimal(close, 4, &bar.close) ||
		    !ticker_http_decimal(adj, 4, &bar.adj_close))
			continue;
		bar.volume = array_double(volumes, i, &volume) ? (gint64)volume : 0;
		ticker_bar_series_add(series, &bar);
	}
	ticker_bar_series_set_provider(series, "yahoo");
	return g_steal_pointer(&series);
}

/* the splits of a chart's events, oldest first */
static GPtrArray *
read_splits(
	JsonObject  *result,
	const gchar *symbol
){
	GPtrArray *splits;
	JsonObject *events;
	g_autoptr(GList) members = NULL;
	GList *l;

	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	events = ticker_json_get_object(ticker_json_get_object(result, "events"), "splits");
	members = events != NULL ? json_object_get_members(events) : NULL;
	for (l = members; l != NULL; l = l->next) {
		JsonObject *split = ticker_json_get_object(events, l->data);
		TickerSplit *record;
		gint64 numerator;
		gint64 denominator;
		TickerDay day;

		day = ticker_json_get_day(split, "date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_int(split, "numerator", &numerator) ||
		    !ticker_json_get_int(split, "denominator", &denominator) || numerator <= 0 || denominator <= 0 ||
		    numerator > G_MAXUINT32 || denominator > G_MAXUINT32 || numerator == denominator)
			continue;
		record = ticker_split_new(symbol, day, (guint32)numerator, (guint32)denominator);
		ticker_split_set_provider(record, "yahoo");
		g_ptr_array_add(splits, record);
	}
	return splits;
}

static gint
compare_splits(
	gconstpointer a,
	gconstpointer b
){
	const TickerSplit *x = *(TickerSplit * const *)a;
	const TickerSplit *y = *(TickerSplit * const *)b;

	return x->day < y->day ? -1 : x->day > y->day;
}

static gpointer
parse_dividends(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GPtrArray) splits = NULL;
	g_autoptr(GList) members = NULL;
	GPtrArray *dividends;
	JsonObject *result;
	JsonObject *events;
	const gchar *currency;
	GList *l;

	(void)self;
	result = chart_result(body, &root, error);
	if (result == NULL)
		return NULL;
	currency = ticker_json_get_string(ticker_json_get_object(result, "meta"), "currency");
	splits = read_splits(result, call->symbol);
	events = ticker_json_get_object(ticker_json_get_object(result, "events"), "dividends");
	members = events != NULL ? json_object_get_members(events) : NULL;
	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (l = members; l != NULL; l = l->next) {
		JsonObject *event = ticker_json_get_object(events, l->data);
		TickerDividend *dividend;
		TickerDecimal amount;
		gdouble value;
		TickerDay day;

		day = ticker_json_get_day(event, "date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_double(event, "amount", &value) || value <= 0 ||
		    !ticker_http_decimal(value, 6, &amount))
			continue;
		if ((call->from != TICKER_DAY_NONE && day < call->from) || (call->to != TICKER_DAY_NONE && day > call->to))
			continue;
		dividend = ticker_dividend_new(call->symbol, currency, day, &amount);
		ticker_dividend_set_provider(dividend, "yahoo");
		g_ptr_array_add(dividends, dividend);
	}
	g_ptr_array_sort_values(dividends, (GCompareFunc)ticker_dividend_compare);
	if (!ticker_dividends_apply_splits(dividends, splits, TRUE, error)) {
		g_ptr_array_unref(dividends);
		return NULL;
	}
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
	JsonObject *result;
	guint i;

	(void)self;
	result = chart_result(body, &root, error);
	if (result == NULL)
		return NULL;
	splits = read_splits(result, call->symbol);
	g_ptr_array_sort(splits, compare_splits);
	for (i = splits->len; i > 0; i--) {
		TickerSplit *split = g_ptr_array_index(splits, i - 1);

		if ((call->from != TICKER_DAY_NONE && split->day < call->from) ||
		    (call->to != TICKER_DAY_NONE && split->day > call->to))
			g_ptr_array_remove_index(splits, i - 1);
	}
	return splits;
}

static gpointer
parse_profile(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *result;
	JsonObject *meta;
	TickerProfile *profile;
	TickerFundKind fund_kind;
	const gchar *name;

	(void)self;
	result = chart_result(body, &root, error);
	if (result == NULL)
		return NULL;
	meta = ticker_json_get_object(result, "meta");
	profile = ticker_profile_new(call->symbol, kind_of(ticker_json_get_string(meta, "instrumentType"), &fund_kind));
	profile->fund_kind = fund_kind;
	name = ticker_json_get_string(meta, "longName");
	ticker_profile_set_string(profile, "name", name != NULL ? name : ticker_json_get_string(meta, "shortName"));
	ticker_profile_set_string(profile, "exchange", ticker_json_get_string(meta, "fullExchangeName") != NULL ?
		ticker_json_get_string(meta, "fullExchangeName") : ticker_json_get_string(meta, "exchangeName"));
	ticker_profile_set_string(profile, "currency", ticker_json_get_string(meta, "currency"));
	ticker_profile_set_string(profile, "provider", "yahoo");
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
	JsonArray *quotes;
	guint i;

	(void)self;
	root = ticker_json_parse(body, "yahoo", error);
	if (root == NULL)
		return NULL;
	quotes = ticker_json_get_array(ticker_json_object(root), "quotes");
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	for (i = 0; quotes != NULL && i < json_array_get_length(quotes) && hits->len < call->limit; i++) {
		JsonObject *quote = json_array_get_object_element(quotes, i);
		const gchar *symbol = ticker_json_get_string(quote, "symbol");
		const gchar *name = ticker_json_get_string(quote, "longname");
		g_autofree gchar *normal = NULL;
		TickerFundKind fund_kind;
		TickerSearchHit *hit;
		gdouble score;

		if (symbol == NULL)
			continue;
		/* Yahoo's share-class dash back to libreticker's dot (BRK-B is
		 * BRK.B), but not a pair such as BTC-USD */
		normal = ticker_symbol_normalize(symbol);
		{
			gchar *dash = strrchr(normal, '-');

			if (dash != NULL && strlen(dash + 1) >= 1 && strlen(dash + 1) <= 2 && strchr(normal, '=') == NULL)
				*dash = '.';
		}
		if (!ticker_symbol_is_valid(normal))
			continue;
		if (!ticker_json_get_double(quote, "score", &score))
			score = 1.0 / (i + 1);
		hit = ticker_search_hit_new(normal, name != NULL ? name : ticker_json_get_string(quote, "shortname"),
			kind_of(ticker_json_get_string(quote, "quoteType"), &fund_kind), score);
		g_free(hit->exchange);
		hit->exchange = g_strdup(ticker_json_get_string(quote, "exchDisp") != NULL ?
			ticker_json_get_string(quote, "exchDisp") : ticker_json_get_string(quote, "exchange"));
		g_free(hit->provider);
		hit->provider = g_strdup("yahoo");
		g_ptr_array_add(hits, hit);
	}
	return hits;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
yahoo_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "yahoo";
}

static const gchar *
yahoo_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Yahoo Finance";
}

static TickerProviderCapability
yahoo_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_HISTORY |
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS | TICKER_PROVIDER_CAPABILITY_SPLITS |
		TICKER_PROVIDER_CAPABILITY_PROFILE | TICKER_PROVIDER_CAPABILITY_SEARCH;
}

/* the chart URL of a symbol with extra parameters */
static gchar *
chart_url(
	TickerHttpProvider *self,
	const gchar        *symbol,
	const gchar        *range,
	const gchar        *interval,
	const gchar        *period1,
	const gchar        *period2,
	const gchar        *events
){
	g_autofree gchar *mapped = yahoo_symbol(symbol);
	g_autofree gchar *escaped = g_uri_escape_string(mapped, NULL, FALSE);
	g_autofree gchar *path = g_strdup_printf("/v8/finance/chart/%s", escaped);

	return ticker_http_provider_url(self, path, "range", range, "interval", interval, "period1", period1,
		"period2", period2, "events", events, NULL);
}

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	return chart_url(self, symbol, "1d", "1d", NULL, NULL, NULL);
}

static void
yahoo_fetch_quotes_async(
	TickerProvider      *provider,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_http_provider_run_each(TICKER_HTTP_PROVIDER(provider), symbols, quote_url, parse_quote,
		(GDestroyNotify)ticker_quote_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_fetch_quotes_finish, GPtrArray)

/* the unix seconds of the start of a day (UTC), as text */
static gchar *
period(
	TickerDay day,
	gint64    fallback
){
	return g_strdup_printf("%" G_GINT64_FORMAT,
		day != TICKER_DAY_NONE ? ticker_day_to_unix_usec(day) / G_USEC_PER_SEC : fallback);
}

static void
yahoo_fetch_history_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *start = period(from, YAHOO_EPOCH);
	/* the end is exclusive: a day past @to */
	g_autofree gchar *end = period(to != TICKER_DAY_NONE ? to + 1 : TICKER_DAY_NONE, g_get_real_time() / G_USEC_PER_SEC);
	g_autofree gchar *url = chart_url(TICKER_HTTP_PROVIDER(provider), symbol, NULL, "1d", start, end,
		"div,split");
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_history,
		(GDestroyNotify)ticker_bar_series_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_fetch_history_finish, TickerBarSeries)

static void
yahoo_fetch_dividends_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *start = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)YAHOO_EPOCH);
	g_autofree gchar *end = g_strdup_printf("%" G_GINT64_FORMAT, g_get_real_time() / G_USEC_PER_SEC + 86400);
	g_autofree gchar *url = chart_url(TICKER_HTTP_PROVIDER(provider), symbol, NULL, "1wk", start, end,
		"div,split");
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_dividends,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_fetch_dividends_finish, GPtrArray)

static void
yahoo_fetch_splits_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *start = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)YAHOO_EPOCH);
	g_autofree gchar *end = g_strdup_printf("%" G_GINT64_FORMAT, g_get_real_time() / G_USEC_PER_SEC + 86400);
	g_autofree gchar *url = chart_url(TICKER_HTTP_PROVIDER(provider), symbol, NULL, "1wk", start, end,
		"div,split");
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->from = from;
	call->to = to;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_splits,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_fetch_splits_finish, GPtrArray)

static void
yahoo_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *url = quote_url(TICKER_HTTP_PROVIDER(provider), symbol);

	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, ticker_http_call_new(symbol), parse_profile,
		(GDestroyNotify)ticker_profile_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_fetch_profile_finish, TickerProfile)

static void
yahoo_search_async(
	TickerProvider      *provider,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *count = g_strdup_printf("%u", limit);
	g_autofree gchar *url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), "/v1/finance/search",
		"q", query, "quotesCount", count, "newsCount", "0", NULL);
	TickerHttpCall *call = ticker_http_call_new(NULL);

	call->query = g_strdup(query);
	call->limit = limit > 0 ? limit : 10;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_search,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(yahoo_search_finish, GPtrArray)

static void
ticker_yahoo_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = yahoo_get_name;
	iface->get_label = yahoo_get_label;
	iface->get_capabilities = yahoo_get_capabilities;
	iface->fetch_quotes_async = yahoo_fetch_quotes_async;
	iface->fetch_quotes_finish = yahoo_fetch_quotes_finish;
	iface->fetch_history_async = yahoo_fetch_history_async;
	iface->fetch_history_finish = yahoo_fetch_history_finish;
	iface->fetch_dividends_async = yahoo_fetch_dividends_async;
	iface->fetch_dividends_finish = yahoo_fetch_dividends_finish;
	iface->fetch_splits_async = yahoo_fetch_splits_async;
	iface->fetch_splits_finish = yahoo_fetch_splits_finish;
	iface->fetch_profile_async = yahoo_fetch_profile_async;
	iface->fetch_profile_finish = yahoo_fetch_profile_finish;
	iface->search_async = yahoo_search_async;
	iface->search_finish = yahoo_search_finish;
}

static void
ticker_yahoo_provider_class_init(
	TickerYahooProviderClass *klass
){
	TICKER_HTTP_PROVIDER_CLASS(klass)->check_body = yahoo_check_body;
}

static void
ticker_yahoo_provider_init(
	TickerYahooProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), YAHOO_BASE_URL);
	/* Yahoo refuses clients that do not look like a browser */
	{
		g_autofree gchar *agent = g_strdup_printf("Mozilla/5.0 (X11; Linux x86_64) libreticker/%s",
			ticker_version_string());

		ticker_http_provider_set_user_agent(TICKER_HTTP_PROVIDER(self), agent);
	}
	/* Yahoo throttles bursts: two a second is well inside it */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 120);
	ticker_http_provider_set_rate_burst(TICKER_HTTP_PROVIDER(self), 10);
}

/**
 * ticker_yahoo_provider_new:
 *
 * Returns: (transfer full): a Yahoo Finance provider
 */
TickerYahooProvider *
ticker_yahoo_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_YAHOO_PROVIDER, NULL);
}
