/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tiingo-provider.c - Tiingo (an API key, "Authorization: Token").
 *
 *   GET /tiingo/daily/KO/prices?startDate=..&endDate=..
 *       [{date, open, high, low, close, volume, adjClose, divCash, splitFactor}]
 *   GET /tiingo/daily/KO          {ticker, name, description, exchangeCode}
 *   GET /iex/?tickers=KO          [{ticker, tngoLast, last, prevClose, open,
 *                                   high, low, volume, timestamp}]
 *
 * The daily prices carry the dividends (divCash, as paid, on the ex-day)
 * and splits (splitFactor, 4.0 for a 4-for-1) of each day, so history,
 * dividends and splits all come from that one endpoint. Without a
 * startDate Tiingo answers with the latest day only: a full history is
 * asked for from 1970.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define TIINGO_BASE_URL "https://api.tiingo.com"

struct _TickerTiingoProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_tiingo_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerTiingoProvider, ticker_tiingo_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_tiingo_provider_iface_init))

/* {"detail": "..."} is how Tiingo explains itself */
static gboolean
tiingo_check_body(
	TickerHttpProvider  *self,
	guint                status,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *lower = NULL;
	const gchar *detail;
	gint code;

	(void)self;
	root = ticker_json_parse(body, "tiingo", NULL);
	detail = ticker_json_get_string(ticker_json_object(root), "detail");
	if (detail == NULL)
		return TRUE;
	lower = g_ascii_strdown(detail, -1);
	if (strstr(lower, "not found") != NULL)
		code = TICKER_ERROR_NOT_FOUND;
	else if (strstr(lower, "limit") != NULL || status == 429)
		code = TICKER_ERROR_RATE_LIMITED;
	else if (strstr(lower, "token") != NULL || strstr(lower, "authoriz") != NULL || status == 401 ||
	         status == 403)
		code = TICKER_ERROR_AUTH;
	else
		code = TICKER_ERROR_FAILED;
	g_set_error(error, TICKER_ERROR, code, "tiingo: %s", detail);
	return FALSE;
}

/* a split factor (4.0, 0.1, 1.5) as a fraction with a small denominator */
static gboolean
factor_to_ratio(
	gdouble  factor,
	guint32 *numerator,
	guint32 *denominator
){
	guint32 d;

	if (!isfinite(factor) || factor <= 0 || fabs(factor - 1.0) < 1e-9)
		return FALSE;
	for (d = 1; d <= 1000; d++) {
		gdouble n = factor * d;

		if (fabs(n - round(n)) < 1e-6 * d && round(n) >= 1 && round(n) < 1e9) {
			*numerator = (guint32)round(n);
			*denominator = d;
			return TRUE;
		}
	}
	return FALSE;
}

static JsonArray *
price_rows(
	GBytes     *body,
	JsonNode  **root,
	GError    **error
){
	JsonArray *rows;

	*root = ticker_json_parse(body, "tiingo", error);
	if (*root == NULL)
		return NULL;
	rows = ticker_json_array(*root);
	if (rows == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "tiingo: expected a list of prices");
		return NULL;
	}
	return rows;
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
	JsonArray *rows;
	guint i;

	(void)self;
	rows = price_rows(body, &root, error);
	if (rows == NULL)
		return NULL;
	series = ticker_bar_series_new(call->symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	for (i = 0; i < json_array_get_length(rows); i++) {
		JsonObject *row = json_array_get_object_element(rows, i);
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
	ticker_bar_series_set_provider(series, "tiingo");
	return series;
}

static GPtrArray *
read_splits(
	JsonArray   *rows,
	const gchar *symbol
){
	GPtrArray *splits;
	guint i;

	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	for (i = 0; i < json_array_get_length(rows); i++) {
		JsonObject *row = json_array_get_object_element(rows, i);
		TickerSplit *split;
		guint32 numerator;
		guint32 denominator;
		gdouble factor;
		TickerDay day;

		day = ticker_json_get_day(row, "date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_double(row, "splitFactor", &factor) ||
		    !factor_to_ratio(factor, &numerator, &denominator))
			continue;
		split = ticker_split_new(symbol, day, numerator, denominator);
		ticker_split_set_provider(split, "tiingo");
		g_ptr_array_add(splits, split);
	}
	return splits;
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
	GPtrArray *dividends;
	JsonArray *rows;
	guint i;

	(void)self;
	rows = price_rows(body, &root, error);
	if (rows == NULL)
		return NULL;
	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; i < json_array_get_length(rows); i++) {
		JsonObject *row = json_array_get_object_element(rows, i);
		TickerDividend *dividend;
		TickerDecimal amount;
		gdouble cash;
		TickerDay day;

		day = ticker_json_get_day(row, "date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_double(row, "divCash", &cash) || cash <= 0 ||
		    !ticker_http_decimal(cash, 6, &amount))
			continue;
		if ((call->from != TICKER_DAY_NONE && day < call->from) || (call->to != TICKER_DAY_NONE && day > call->to))
			continue;
		dividend = ticker_dividend_new(call->symbol, "USD", day, &amount);
		ticker_dividend_set_provider(dividend, "tiingo");
		g_ptr_array_add(dividends, dividend);
	}
	splits = read_splits(rows, call->symbol);
	if (!ticker_dividends_apply_splits(dividends, splits, FALSE, error)) {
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
	JsonArray *rows;

	(void)self;
	rows = price_rows(body, &root, error);
	if (rows == NULL)
		return NULL;
	return read_splits(rows, call->symbol);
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
	root = ticker_json_parse(body, "tiingo", error);
	if (root == NULL)
		return NULL;
	object = ticker_json_object(root);
	if (ticker_json_get_string(object, "name") == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "tiingo does not know %s", call->symbol);
		return NULL;
	}
	profile = ticker_profile_new(call->symbol, TICKER_INSTRUMENT_KIND_UNKNOWN);
	ticker_profile_set_string(profile, "name", ticker_json_get_string(object, "name"));
	ticker_profile_set_string(profile, "exchange", ticker_json_get_string(object, "exchangeCode"));
	ticker_profile_set_string(profile, "description", ticker_json_get_string(object, "description"));
	ticker_profile_set_string(profile, "currency", "USD");
	ticker_profile_set_string(profile, "provider", "tiingo");
	return profile;
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonArray *rows;
	JsonObject *row;
	TickerQuote *quote;
	TickerDecimal price;
	gdouble value;
	gdouble high;
	gdouble low;
	gint64 volume;

	(void)self;
	rows = price_rows(body, &root, error);
	if (rows == NULL)
		return NULL;
	row = json_array_get_length(rows) > 0 ? json_array_get_object_element(rows, 0) : NULL;
	if (row == NULL || !(ticker_json_get_double(row, "tngoLast", &value) || ticker_json_get_double(row, "last", &value)) ||
	    !ticker_http_decimal(value, 4, &price)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "tiingo has no quote for %s", call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, "USD", &price);
	if (ticker_json_get_double(row, "prevClose", &value) && ticker_http_decimal(value, 4, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (ticker_json_get_double(row, "high", &high) && ticker_json_get_double(row, "low", &low) &&
	    ticker_http_decimal(high, 4, &quote->high) && ticker_http_decimal(low, 4, &quote->low)) {
		quote->has_range = TRUE;
		if (!ticker_json_get_double(row, "open", &value) || !ticker_http_decimal(value, 4, &quote->open))
			quote->open = price;
	}
	if (ticker_json_get_int(row, "volume", &volume))
		quote->volume = volume;
	{
		const gchar *stamp = ticker_json_get_string(row, "timestamp");
		g_autoptr(GDateTime) time = stamp != NULL ? g_date_time_new_from_iso8601(stamp, NULL) : NULL;

		if (time != NULL)
			quote->market_time = g_date_time_to_unix_usec(time);
	}
	ticker_quote_set_provider(quote, "tiingo");
	return quote;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
tiingo_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "tiingo";
}

static const gchar *
tiingo_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Tiingo";
}

static TickerProviderCapability
tiingo_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_HISTORY |
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS | TICKER_PROVIDER_CAPABILITY_SPLITS |
		TICKER_PROVIDER_CAPABILITY_PROFILE;
}

static gboolean
check_key(
	TickerProvider      *provider,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GError *error = NULL;

	if (ticker_http_provider_require_key(TICKER_HTTP_PROVIDER(provider), &error))
		return TRUE;
	ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
	return FALSE;
}

/* the daily prices of a symbol between two days (from 1970 when open) */
static gchar *
prices_url(
	TickerHttpProvider *self,
	const gchar        *symbol,
	TickerDay           from,
	TickerDay           to
){
	g_autofree gchar *escaped = g_uri_escape_string(symbol, NULL, FALSE);
	g_autofree gchar *path = g_strdup_printf("/tiingo/daily/%s/prices", escaped);
	g_autofree gchar *start = from != TICKER_DAY_NONE ? ticker_day_to_iso(from) : g_strdup("1970-01-01");
	g_autofree gchar *end = to != TICKER_DAY_NONE ? ticker_day_to_iso(to) : NULL;

	return ticker_http_provider_url(self, path, "startDate", start, "endDate", end, NULL);
}

static void
prices(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	TickerHttpParseFunc  parse,
	GDestroyNotify       free_func,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *url = NULL;
	TickerHttpCall *call;

	if (!check_key(provider, callback, user_data))
		return;
	/* dividends and splits read the whole history: a range would cut
	 * the splits that restate older payments */
	url = parse == parse_history ? prices_url(TICKER_HTTP_PROVIDER(provider), symbol, from, to) :
		prices_url(TICKER_HTTP_PROVIDER(provider), symbol, TICKER_DAY_NONE, TICKER_DAY_NONE);
	call = ticker_http_call_new(symbol);
	call->from = from;
	call->to = to;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse, free_func, cancellable, callback,
		user_data);
}

static void
tiingo_fetch_history_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	prices(provider, symbol, from, to, parse_history, (GDestroyNotify)ticker_bar_series_unref, cancellable,
		callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(tiingo_fetch_history_finish, TickerBarSeries)

static void
tiingo_fetch_dividends_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	prices(provider, symbol, from, to, parse_dividends, (GDestroyNotify)g_ptr_array_unref, cancellable,
		callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(tiingo_fetch_dividends_finish, GPtrArray)

static void
tiingo_fetch_splits_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	prices(provider, symbol, from, to, parse_splits, (GDestroyNotify)g_ptr_array_unref, cancellable,
		callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(tiingo_fetch_splits_finish, GPtrArray)

static void
tiingo_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;

	if (!check_key(provider, callback, user_data))
		return;
	escaped = g_uri_escape_string(symbol, NULL, FALSE);
	path = g_strdup_printf("/tiingo/daily/%s", escaped);
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), path, NULL);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, ticker_http_call_new(symbol), parse_profile,
		(GDestroyNotify)ticker_profile_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(tiingo_fetch_profile_finish, TickerProfile)

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	return ticker_http_provider_url(self, "/iex/", "tickers", symbol, NULL);
}

static void
tiingo_fetch_quotes_async(
	TickerProvider      *provider,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	if (!check_key(provider, callback, user_data))
		return;
	ticker_http_provider_run_each(TICKER_HTTP_PROVIDER(provider), symbols, quote_url, parse_quote,
		(GDestroyNotify)ticker_quote_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(tiingo_fetch_quotes_finish, GPtrArray)

static void
ticker_tiingo_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = tiingo_get_name;
	iface->get_label = tiingo_get_label;
	iface->get_capabilities = tiingo_get_capabilities;
	iface->fetch_quotes_async = tiingo_fetch_quotes_async;
	iface->fetch_quotes_finish = tiingo_fetch_quotes_finish;
	iface->fetch_history_async = tiingo_fetch_history_async;
	iface->fetch_history_finish = tiingo_fetch_history_finish;
	iface->fetch_dividends_async = tiingo_fetch_dividends_async;
	iface->fetch_dividends_finish = tiingo_fetch_dividends_finish;
	iface->fetch_splits_async = tiingo_fetch_splits_async;
	iface->fetch_splits_finish = tiingo_fetch_splits_finish;
	iface->fetch_profile_async = tiingo_fetch_profile_async;
	iface->fetch_profile_finish = tiingo_fetch_profile_finish;
}

static void
ticker_tiingo_provider_class_init(
	TickerTiingoProviderClass *klass
){
	TICKER_HTTP_PROVIDER_CLASS(klass)->check_body = tiingo_check_body;
}

static void
ticker_tiingo_provider_init(
	TickerTiingoProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), TIINGO_BASE_URL);
	ticker_http_provider_set_key_header(TICKER_HTTP_PROVIDER(self), "Authorization", "Token ");
	/* the free tier allows 50 an hour; the user's tier may be higher */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 50);
}

/**
 * ticker_tiingo_provider_new:
 *
 * Returns: (transfer full): a Tiingo provider; give it a key with
 *   ticker_http_provider_set_api_key()
 */
TickerTiingoProvider *
ticker_tiingo_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_TIINGO_PROVIDER, NULL);
}
