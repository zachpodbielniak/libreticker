/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-alpha-vantage-provider.c - Alpha Vantage (an API key, ?apikey=).
 *
 * Every call is GET /query?function=NAME&symbol=KO&apikey=..:
 *
 *   GLOBAL_QUOTE      {"Global Quote": {"05. price", "08. previous close", ...}}
 *   TIME_SERIES_DAILY {"Time Series (Daily)": {"2024-11-26": {"1. open", ...}}}
 *   DIVIDENDS         {"data": [{ex_dividend_date, declaration_date,
 *                                record_date, payment_date, amount}]}
 *   SPLITS            {"data": [{effective_date, split_factor}]}
 *   OVERVIEW          {Name, Exchange, Sector, PERatio, DividendYield, ...}
 *   SYMBOL_SEARCH     {"bestMatches": [{"1. symbol", "2. name", "3. type", ...}]}
 *
 * Alpha Vantage answers "200 OK" to almost everything: a rate limit is a
 * {"Note"} or {"Information"} body, a bad symbol or key an
 * {"Error Message"}, an unknown symbol an empty object. Dividends are as
 * paid; a dividend fetch also reads the splits to restate them. The free
 * tier allows few calls a day, so it is best kept for dividends, whose
 * four dates it reports well.
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define ALPHA_VANTAGE_BASE_URL "https://www.alphavantage.co"

struct _TickerAlphaVantageProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_alpha_vantage_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerAlphaVantageProvider, ticker_alpha_vantage_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_alpha_vantage_provider_iface_init))

static gboolean
alpha_vantage_check_body(
	TickerHttpProvider  *self,
	guint                status,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *lower = NULL;
	JsonObject *object;
	const gchar *message;
	gint code;

	(void)self;
	(void)status;
	root = ticker_json_parse(body, "alphavantage", NULL);
	object = ticker_json_object(root);
	message = ticker_json_get_string(object, "Note");
	if (message == NULL)
		message = ticker_json_get_string(object, "Information");
	if (message != NULL) {
		lower = g_ascii_strdown(message, -1);
		code = strstr(lower, "premium") != NULL && strstr(lower, "rate limit") == NULL ?
			TICKER_ERROR_UNSUPPORTED : TICKER_ERROR_RATE_LIMITED;
		g_set_error(error, TICKER_ERROR, code, "alphavantage: %s", message);
		return FALSE;
	}
	message = ticker_json_get_string(object, "Error Message");
	if (message != NULL) {
		lower = g_ascii_strdown(message, -1);
		code = strstr(lower, "apikey") != NULL ? TICKER_ERROR_AUTH : TICKER_ERROR_NOT_FOUND;
		g_set_error(error, TICKER_ERROR, code, "alphavantage: %s", message);
		return FALSE;
	}
	return TRUE;
}

static JsonObject *
object_answer(
	GBytes     *body,
	JsonNode  **root,
	GError    **error
){
	JsonObject *object;

	*root = ticker_json_parse(body, "alphavantage", error);
	if (*root == NULL)
		return NULL;
	object = ticker_json_object(*root);
	if (object == NULL)
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "alphavantage: expected an object");
	return object;
}

static void
not_found(
	GError      **error,
	const gchar  *symbol
){
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "alphavantage does not know %s", symbol);
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *quote_object;
	TickerQuote *quote;
	TickerDecimal price;
	gdouble value;
	gdouble high;
	gdouble low;
	gint64 volume;
	TickerDay day;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	quote_object = ticker_json_get_object(ticker_json_object(root), "Global Quote");
	if (!ticker_json_get_double(quote_object, "05. price", &value) || !ticker_http_decimal(value, 4, &price)) {
		not_found(error, call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, "USD", &price);
	if (ticker_json_get_double(quote_object, "08. previous close", &value) &&
	    ticker_http_decimal(value, 4, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (ticker_json_get_double(quote_object, "03. high", &high) && ticker_json_get_double(quote_object, "04. low", &low) &&
	    ticker_http_decimal(high, 4, &quote->high) && ticker_http_decimal(low, 4, &quote->low)) {
		quote->has_range = TRUE;
		if (!ticker_json_get_double(quote_object, "02. open", &value) || !ticker_http_decimal(value, 4, &quote->open))
			quote->open = price;
	}
	if (ticker_json_get_int(quote_object, "06. volume", &volume))
		quote->volume = volume;
	day = ticker_json_get_day(quote_object, "07. latest trading day");
	if (day != TICKER_DAY_NONE)
		quote->market_time = ticker_day_to_unix_usec(day);
	ticker_quote_set_provider(quote, "alphavantage");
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
	g_autoptr(GList) days = NULL;
	TickerBarSeries *series;
	JsonObject *table;
	GList *l;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	table = ticker_json_get_object(ticker_json_object(root), "Time Series (Daily)");
	if (table == NULL) {
		not_found(error, call->symbol);
		return NULL;
	}
	series = ticker_bar_series_new(call->symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	days = json_object_get_members(table);
	for (l = days; l != NULL; l = l->next) {
		JsonObject *row = ticker_json_get_object(table, l->data);
		TickerBar bar;
		gdouble open;
		gdouble high;
		gdouble low;
		gdouble close;
		gint64 volume;

		memset(&bar, 0, sizeof bar);
		bar.day = ticker_text_to_day(l->data);
		if (bar.day == TICKER_DAY_NONE || !ticker_json_get_double(row, "4. close", &close))
			continue;
		if ((call->from != TICKER_DAY_NONE && bar.day < call->from) ||
		    (call->to != TICKER_DAY_NONE && bar.day > call->to))
			continue;
		if (!ticker_json_get_double(row, "1. open", &open))
			open = close;
		if (!ticker_json_get_double(row, "2. high", &high))
			high = MAX(open, close);
		if (!ticker_json_get_double(row, "3. low", &low))
			low = MIN(open, close);
		if (!ticker_http_decimal(open, 4, &bar.open) || !ticker_http_decimal(high, 4, &bar.high) ||
		    !ticker_http_decimal(low, 4, &bar.low) || !ticker_http_decimal(close, 4, &bar.close))
			continue;
		/* the free series is not adjusted */
		bar.adj_close = bar.close;
		bar.volume = ticker_json_get_int(row, "5. volume", &volume) ? volume : 0;
		ticker_bar_series_add(series, &bar);
	}
	ticker_bar_series_set_provider(series, "alphavantage");
	return series;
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
	JsonArray *data;
	guint i;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	data = ticker_json_get_array(ticker_json_object(root), "data");
	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	for (i = 0; data != NULL && i < json_array_get_length(data); i++) {
		JsonObject *row = json_array_get_object_element(data, i);
		TickerSplit *split;
		gdouble factor;
		gdouble numerator;
		guint32 denominator;
		TickerDay day;

		day = ticker_json_get_day(row, "effective_date");
		if (day == TICKER_DAY_NONE || !ticker_json_get_double(row, "split_factor", &factor) || factor <= 0 ||
		    (factor > 0.9999 && factor < 1.0001))
			continue;
		/* "4.0000" is 4:1, "0.1000" is 1:10, "1.5000" is 3:2 */
		for (denominator = 1; denominator <= 1000; denominator++) {
			numerator = factor * denominator;
			if (numerator >= 1 && ABS(numerator - (gint64)(numerator + 0.5)) < 1e-6 * denominator)
				break;
		}
		if (denominator > 1000)
			continue;
		split = ticker_split_new(call->symbol, day, (guint32)(numerator + 0.5), denominator);
		ticker_split_set_provider(split, "alphavantage");
		g_ptr_array_add(splits, split);
		if ((call->from != TICKER_DAY_NONE && day < call->from) || (call->to != TICKER_DAY_NONE && day > call->to))
			g_ptr_array_remove(splits, split);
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
	GPtrArray *dividends;
	JsonArray *data;
	guint i;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	data = ticker_json_get_array(ticker_json_object(root), "data");
	if (data == NULL) {
		not_found(error, call->symbol);
		return NULL;
	}
	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; i < json_array_get_length(data); i++) {
		JsonObject *row = json_array_get_object_element(data, i);
		TickerDividend *dividend;
		TickerDecimal amount;
		TickerDay ex_day;

		ex_day = ticker_json_get_day(row, "ex_dividend_date");
		if (ex_day == TICKER_DAY_NONE || !ticker_json_get_decimal(row, "amount", &amount) ||
		    ticker_decimal_sign(&amount) <= 0)
			continue;
		if ((call->from != TICKER_DAY_NONE && ex_day < call->from) ||
		    (call->to != TICKER_DAY_NONE && ex_day > call->to))
			continue;
		dividend = ticker_dividend_new(call->symbol, "USD", ex_day, &amount);
		dividend->declared_day = ticker_json_get_day(row, "declaration_date");
		dividend->record_day = ticker_json_get_day(row, "record_date");
		dividend->pay_day = ticker_json_get_day(row, "payment_date");
		ticker_dividend_set_provider(dividend, "alphavantage");
		g_ptr_array_add(dividends, dividend);
	}
	g_ptr_array_sort_values(dividends, (GCompareFunc)ticker_dividend_compare);
	ticker_dividends_infer_frequency(dividends);
	return dividends;
}

/* "12.5" or "0.0412" as a metric; "None" and "-" are missing */
static void
take(
	TickerFundamentals *fundamentals,
	JsonObject         *object,
	const gchar        *metric,
	const gchar        *member
){
	gdouble value;

	if (ticker_json_get_double(object, member, &value))
		ticker_fundamentals_set(fundamentals, metric, value);
}

static gpointer
parse_fundamentals(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	TickerFundamentals *fundamentals;
	JsonObject *object;

	(void)self;
	object = object_answer(body, &root, error);
	if (object == NULL)
		return NULL;
	if (ticker_json_get_string(object, "Symbol") == NULL) {
		not_found(error, call->symbol);
		return NULL;
	}
	fundamentals = ticker_fundamentals_new(call->symbol);
	take(fundamentals, object, TICKER_METRIC_MARKET_CAP, "MarketCapitalization");
	take(fundamentals, object, TICKER_METRIC_PE_TTM, "PERatio");
	take(fundamentals, object, TICKER_METRIC_FORWARD_PE, "ForwardPE");
	take(fundamentals, object, TICKER_METRIC_EPS_TTM, "EPS");
	take(fundamentals, object, TICKER_METRIC_DIVIDEND_RATE, "DividendPerShare");
	take(fundamentals, object, TICKER_METRIC_DIVIDEND_YIELD, "DividendYield");
	take(fundamentals, object, TICKER_METRIC_BETA, "Beta");
	take(fundamentals, object, TICKER_METRIC_HIGH_52W, "52WeekHigh");
	take(fundamentals, object, TICKER_METRIC_LOW_52W, "52WeekLow");
	take(fundamentals, object, TICKER_METRIC_SHARES_OUTSTANDING, "SharesOutstanding");
	take(fundamentals, object, TICKER_METRIC_PROFIT_MARGIN, "ProfitMargin");
	take(fundamentals, object, TICKER_METRIC_PRICE_TO_BOOK, "PriceToBookRatio");
	take(fundamentals, object, TICKER_METRIC_BOOK_VALUE, "BookValue");
	take(fundamentals, object, TICKER_METRIC_REVENUE_TTM, "RevenueTTM");
	/* the payout ratio is not reported: dividend per share over EPS */
	{
		gdouble rate;
		gdouble eps;

		if (ticker_json_get_double(object, "DividendPerShare", &rate) && ticker_json_get_double(object, "EPS", &eps) &&
		    eps > 0)
			ticker_fundamentals_set(fundamentals, TICKER_METRIC_PAYOUT_RATIO, rate / eps);
	}
	ticker_fundamentals_set_provider(fundamentals, "alphavantage");
	return fundamentals;
}

static TickerInstrumentKind
kind_of(
	const gchar    *type,
	TickerFundKind *fund_kind
){
	*fund_kind = TICKER_FUND_KIND_ETF;
	if (type == NULL)
		return TICKER_INSTRUMENT_KIND_UNKNOWN;
	if (g_ascii_strcasecmp(type, "Common Stock") == 0 || g_ascii_strcasecmp(type, "Equity") == 0)
		return TICKER_INSTRUMENT_KIND_EQUITY;
	if (g_ascii_strcasecmp(type, "ETF") == 0)
		return TICKER_INSTRUMENT_KIND_FUND;
	if (g_ascii_strcasecmp(type, "Mutual Fund") == 0) {
		*fund_kind = TICKER_FUND_KIND_MUTUAL_FUND;
		return TICKER_INSTRUMENT_KIND_FUND;
	}
	return TICKER_INSTRUMENT_KIND_UNKNOWN;
}

static gpointer
parse_profile(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	TickerProfile *profile;
	TickerFundKind fund_kind;
	JsonObject *object;
	g_autofree gchar *sector = NULL;
	g_autofree gchar *industry = NULL;

	(void)self;
	object = object_answer(body, &root, error);
	if (object == NULL)
		return NULL;
	if (ticker_json_get_string(object, "Name") == NULL) {
		not_found(error, call->symbol);
		return NULL;
	}
	profile = ticker_profile_new(call->symbol, kind_of(ticker_json_get_string(object, "AssetType"), &fund_kind));
	profile->fund_kind = fund_kind;
	/* sectors come shouting ("REAL ESTATE"): title case them */
	if (ticker_json_get_string(object, "Sector") != NULL) {
		gchar *c;
		gboolean start = TRUE;

		sector = g_ascii_strdown(ticker_json_get_string(object, "Sector"), -1);
		for (c = sector; *c != '\0'; c++) {
			if (start && g_ascii_isalpha(*c))
				*c = g_ascii_toupper(*c);
			start = *c == ' ' || *c == '-';
		}
	}
	if (ticker_json_get_string(object, "Industry") != NULL) {
		industry = g_ascii_strdown(ticker_json_get_string(object, "Industry"), -1);
		industry[0] = g_ascii_toupper(industry[0]);
	}
	ticker_profile_set_string(profile, "name", ticker_json_get_string(object, "Name"));
	ticker_profile_set_string(profile, "exchange", ticker_json_get_string(object, "Exchange"));
	ticker_profile_set_string(profile, "currency", ticker_json_get_string(object, "Currency"));
	ticker_profile_set_string(profile, "country", ticker_json_get_string(object, "Country"));
	ticker_profile_set_string(profile, "sector", sector);
	ticker_profile_set_string(profile, "industry", industry);
	ticker_profile_set_string(profile, "description", ticker_json_get_string(object, "Description"));
	ticker_profile_set_string(profile, "website", ticker_json_get_string(object, "OfficialSite"));
	ticker_profile_set_string(profile, "cik", ticker_json_get_string(object, "CIK"));
	ticker_profile_set_string(profile, "provider", "alphavantage");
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
	JsonArray *matches;
	guint i;

	(void)self;
	if (object_answer(body, &root, error) == NULL)
		return NULL;
	matches = ticker_json_get_array(ticker_json_object(root), "bestMatches");
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	for (i = 0; matches != NULL && i < json_array_get_length(matches) && hits->len < call->limit; i++) {
		JsonObject *match = json_array_get_object_element(matches, i);
		g_autofree gchar *symbol = ticker_symbol_normalize(ticker_json_get_string(match, "1. symbol") != NULL ?
			ticker_json_get_string(match, "1. symbol") : "");
		TickerFundKind fund_kind;
		TickerSearchHit *hit;
		gdouble score;

		if (!ticker_symbol_is_valid(symbol))
			continue;
		if (!ticker_json_get_double(match, "9. matchScore", &score))
			score = 1.0 / (i + 1);
		hit = ticker_search_hit_new(symbol, ticker_json_get_string(match, "2. name"),
			kind_of(ticker_json_get_string(match, "3. type"), &fund_kind), score);
		g_free(hit->exchange);
		hit->exchange = g_strdup(ticker_json_get_string(match, "4. region"));
		g_free(hit->provider);
		hit->provider = g_strdup("alphavantage");
		g_ptr_array_add(hits, hit);
	}
	return hits;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
alpha_vantage_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "alphavantage";
}

static const gchar *
alpha_vantage_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Alpha Vantage";
}

static TickerProviderCapability
alpha_vantage_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_HISTORY |
		TICKER_PROVIDER_CAPABILITY_DIVIDENDS | TICKER_PROVIDER_CAPABILITY_SPLITS |
		TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS | TICKER_PROVIDER_CAPABILITY_PROFILE |
		TICKER_PROVIDER_CAPABILITY_SEARCH;
}

static gchar *
function_url(
	TickerHttpProvider *self,
	const gchar        *function,
	const gchar        *symbol,
	const gchar        *extra_name,
	const gchar        *extra_value
){
	return ticker_http_provider_url(self, "/query", "function", function, "symbol", symbol, extra_name,
		extra_value, NULL);
}

/* one function for one symbol, after the key check; takes @call */
static void
call_function(
	TickerProvider      *provider,
	const gchar         *function,
	TickerHttpCall      *call,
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
		ticker_http_call_free(call);
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), error, callback, user_data);
		return;
	}
	url = function_url(TICKER_HTTP_PROVIDER(provider), function, call->symbol, extra_name, extra_value);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse, free_func, cancellable, callback,
		user_data);
}

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	return function_url(self, "GLOBAL_QUOTE", symbol, NULL, NULL);
}

static void
alpha_vantage_fetch_quotes_async(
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

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_quotes_finish, GPtrArray)

static void
alpha_vantage_fetch_history_async(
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
	/* the compact series (100 days) when it covers the range: the full
	 * one is a paid tier for some keys */
	call_function(provider, "TIME_SERIES_DAILY", call, "outputsize",
		from != TICKER_DAY_NONE && ticker_day_today() - from < 140 ? "compact" : "full", parse_history,
		(GDestroyNotify)ticker_bar_series_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_history_finish, TickerBarSeries)

/* dividends, then the splits to restate them */
static void
dividends_splits_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GPtrArray) splits = NULL;
	GPtrArray *dividends;
	GError *error = NULL;

	dividends = g_task_get_task_data(task);
	splits = ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	/* without the splits the amounts are still right as paid */
	if (splits == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, error);
		return;
	}
	g_clear_error(&error);
	if (!ticker_dividends_apply_splits(dividends, splits, FALSE, &error)) {
		g_task_return_error(task, error);
		return;
	}
	g_task_return_pointer(task, g_ptr_array_ref(dividends), (GDestroyNotify)g_ptr_array_unref);
}

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	GPtrArray *dividends;
	GError *error = NULL;
	TickerHttpCall *call;

	dividends = ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	if (dividends == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_task_set_task_data(task, dividends, (GDestroyNotify)g_ptr_array_unref);
	/* the task's name is the symbol */
	call = ticker_http_call_new(g_task_get_name(task));
	call_function(TICKER_PROVIDER(source), "SPLITS", call, NULL, NULL, parse_splits,
		(GDestroyNotify)g_ptr_array_unref, g_task_get_cancellable(task), dividends_splits_done, task);
}

static void
alpha_vantage_fetch_dividends_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerHttpCall *call = ticker_http_call_new(symbol);
	GTask *task;

	call->from = from;
	call->to = to;
	task = g_task_new(provider, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_run);
	g_task_set_name(task, symbol);
	call_function(provider, "DIVIDENDS", call, NULL, NULL, parse_dividends, (GDestroyNotify)g_ptr_array_unref,
		cancellable, dividends_done, task);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_dividends_finish, GPtrArray)

static void
alpha_vantage_fetch_splits_async(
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
	call_function(provider, "SPLITS", call, NULL, NULL, parse_splits, (GDestroyNotify)g_ptr_array_unref,
		cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_splits_finish, GPtrArray)

static void
alpha_vantage_fetch_fundamentals_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	call_function(provider, "OVERVIEW", ticker_http_call_new(symbol), NULL, NULL, parse_fundamentals,
		(GDestroyNotify)ticker_fundamentals_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_fundamentals_finish, TickerFundamentals)

static void
alpha_vantage_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	call_function(provider, "OVERVIEW", ticker_http_call_new(symbol), NULL, NULL, parse_profile,
		(GDestroyNotify)ticker_profile_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_fetch_profile_finish, TickerProfile)

static void
alpha_vantage_search_async(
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
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), "/query", "function", "SYMBOL_SEARCH",
		"keywords", query, NULL);
	call = ticker_http_call_new(NULL);
	call->limit = limit > 0 ? limit : 10;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_search,
		(GDestroyNotify)g_ptr_array_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(alpha_vantage_search_finish, GPtrArray)

static void
ticker_alpha_vantage_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = alpha_vantage_get_name;
	iface->get_label = alpha_vantage_get_label;
	iface->get_capabilities = alpha_vantage_get_capabilities;
	iface->fetch_quotes_async = alpha_vantage_fetch_quotes_async;
	iface->fetch_quotes_finish = alpha_vantage_fetch_quotes_finish;
	iface->fetch_history_async = alpha_vantage_fetch_history_async;
	iface->fetch_history_finish = alpha_vantage_fetch_history_finish;
	iface->fetch_dividends_async = alpha_vantage_fetch_dividends_async;
	iface->fetch_dividends_finish = alpha_vantage_fetch_dividends_finish;
	iface->fetch_splits_async = alpha_vantage_fetch_splits_async;
	iface->fetch_splits_finish = alpha_vantage_fetch_splits_finish;
	iface->fetch_fundamentals_async = alpha_vantage_fetch_fundamentals_async;
	iface->fetch_fundamentals_finish = alpha_vantage_fetch_fundamentals_finish;
	iface->fetch_profile_async = alpha_vantage_fetch_profile_async;
	iface->fetch_profile_finish = alpha_vantage_fetch_profile_finish;
	iface->search_async = alpha_vantage_search_async;
	iface->search_finish = alpha_vantage_search_finish;
}

static void
ticker_alpha_vantage_provider_class_init(
	TickerAlphaVantageProviderClass *klass
){
	TICKER_HTTP_PROVIDER_CLASS(klass)->check_body = alpha_vantage_check_body;
}

static void
ticker_alpha_vantage_provider_init(
	TickerAlphaVantageProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), ALPHA_VANTAGE_BASE_URL);
	ticker_http_provider_set_key_parameter(TICKER_HTTP_PROVIDER(self), "apikey");
	/* the free tier: 5 a minute (and 25 a day, which the cache respects) */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 5);
}

/**
 * ticker_alpha_vantage_provider_new:
 *
 * Returns: (transfer full): an Alpha Vantage provider; give it a key with
 *   ticker_http_provider_set_api_key()
 */
TickerAlphaVantageProvider *
ticker_alpha_vantage_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_ALPHA_VANTAGE_PROVIDER, NULL);
}
