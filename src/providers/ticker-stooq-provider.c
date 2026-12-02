/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-stooq-provider.c - Stooq, without a key: daily history and the
 * latest quote as CSV.
 *
 *   GET /q/d/l/?s=ko.us&i=d&d1=20240101&d2=20241231
 *       Date,Open,High,Low,Close,Volume
 *       2024-01-02,59.4,59.7,59.1,59.33,12000000
 *   GET /q/l/?s=ko.us&f=sd2t2ohlcvp&h&e=csv
 *       Symbol,Date,Time,Open,High,Low,Close,Volume,Prev
 *       KO.US,2024-11-26,22:00:09,63.6,64.12,63.38,63.91,10871234,63.5
 *
 * US symbols are lower case with ".us" (BRK.B is brk-b.us); a few indices
 * have their own names (^GSPC is ^spx). An unknown symbol answers "No
 * data" or a row of "N/D". Stooq's closes are already adjusted for
 * splits and dividends, so adj_close is the close.
 *
 * Since late 2026 Stooq answers clients that are not browsers with a
 * JavaScript proof-of-work page, and the quote endpoint is gone. Either
 * is reported as %TICKER_ERROR_UNSUPPORTED with what happened, so the
 * market service moves on; Stooq is not in the default provider order.
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define STOOQ_BASE_URL "https://stooq.com"

struct _TickerStooqProvider
{
	TickerHttpProvider parent_instance;
};

static void ticker_stooq_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerStooqProvider, ticker_stooq_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_stooq_provider_iface_init))

static const struct {
	const gchar *symbol;
	const gchar *stooq;
} indices[] = {
	{ "^GSPC", "^spx" }, { "^SPX", "^spx" }, { "^DJI", "^dji" }, { "^IXIC", "^ndq" },
	{ "^NDX", "^ndx" }, { "^RUT", "^rut" }, { "^VIX", "^vix" }
};

/* Stooq's name for a symbol, or NULL when it has none */
static gchar *
stooq_symbol(
	const gchar *symbol
){
	g_autofree gchar *lower = NULL;
	guint i;

	for (i = 0; i < G_N_ELEMENTS(indices); i++)
		if (g_ascii_strcasecmp(symbol, indices[i].symbol) == 0)
			return g_strdup(indices[i].stooq);
	if (symbol[0] == '^' || strchr(symbol, '=') != NULL || strchr(symbol, '/') != NULL)
		return NULL;
	lower = g_ascii_strdown(symbol, -1);
	g_strdelimit(lower, ".", '-');
	return g_strconcat(lower, ".us", NULL);
}

/* the CSV's lines, without the header; NULL with NOT_FOUND when empty */
static gchar **
csv_lines(
	GBytes       *body,
	const gchar  *symbol,
	const gchar  *header,
	GError      **error
){
	g_autofree gchar *text = NULL;
	gsize length;
	gconstpointer data;
	gchar **lines;

	data = g_bytes_get_data(body, &length);
	text = g_strndup(data, length);
	g_strstrip(text);
	if (*text == '\0' || g_ascii_strncasecmp(text, "No data", 7) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "stooq does not know %s", symbol);
		return NULL;
	}
	if (g_ascii_strncasecmp(text, header, strlen(header)) != 0) {
		/* the browser check, a page that no longer exists, a limit page
		 * ("Exceeded the daily hits limit"), or another HTML page */
		if (strstr(text, "verify your browser") != NULL || strstr(text, "requires JavaScript") != NULL)
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
				"stooq: the site asks every client to pass a browser check, which libreticker cannot");
		else if (strstr(text, "does not exist") != NULL)
			g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
				"stooq: the endpoint no longer exists");
		else if (strstr(text, "limit") != NULL)
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_RATE_LIMITED, "stooq: %.80s", text);
		else
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "stooq: unexpected answer: %.60s", text);
		return NULL;
	}
	/* CRLF or LF: split on LF, drop the CRs and the blank lines */
	{
		g_auto(GStrv) raw = g_strsplit(text, "\n", -1);
		GStrvBuilder *builder = g_strv_builder_new();
		guint i;

		for (i = 0; raw[i] != NULL; i++) {
			g_strstrip(raw[i]);
			if (*raw[i] != '\0')
				g_strv_builder_add(builder, raw[i]);
		}
		lines = g_strv_builder_end(builder);
		g_strv_builder_unref(builder);
	}
	return lines;
}

/* field @index of a row, or NULL past its end */
static const gchar *
field(
	gchar **fields,
	guint   index
){
	return index < g_strv_length(fields) ? fields[index] : NULL;
}

static gboolean
field_decimal(
	gchar         **fields,
	guint           index,
	TickerDecimal  *out
){
	if (index >= g_strv_length(fields) || g_ascii_strcasecmp(fields[index], "N/D") == 0)
		return FALSE;
	return ticker_decimal_parse(fields[index], out, NULL);
}

static gpointer
parse_history(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_auto(GStrv) lines = NULL;
	TickerBarSeries *series;
	guint i;

	(void)self;
	lines = csv_lines(body, call->symbol, "Date,", error);
	if (lines == NULL)
		return NULL;
	series = ticker_bar_series_new(call->symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	for (i = 1; lines[i] != NULL; i++) {
		g_auto(GStrv) fields = g_strsplit(lines[i], ",", -1);
		TickerBar bar;
		gint64 volume;

		if (g_strv_length(fields) < 5)
			continue;
		memset(&bar, 0, sizeof bar);
		bar.day = ticker_day_parse(fields[0], NULL);
		if (bar.day == TICKER_DAY_NONE || !field_decimal(fields, 4, &bar.close))
			continue;
		if ((call->from != TICKER_DAY_NONE && bar.day < call->from) ||
		    (call->to != TICKER_DAY_NONE && bar.day > call->to))
			continue;
		if (!field_decimal(fields, 1, &bar.open))
			bar.open = bar.close;
		if (!field_decimal(fields, 2, &bar.high))
			bar.high = bar.close;
		if (!field_decimal(fields, 3, &bar.low))
			bar.low = bar.close;
		bar.adj_close = bar.close;
		if (field(fields, 5) != NULL && g_ascii_string_to_signed(field(fields, 5), 10, 0, G_MAXINT64, &volume, NULL))
			bar.volume = volume;
		ticker_bar_series_add(series, &bar);
	}
	if (ticker_bar_series_get_n_bars(series) == 0 && call->from == TICKER_DAY_NONE && call->to == TICKER_DAY_NONE) {
		ticker_bar_series_unref(series);
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "stooq has no prices for %s", call->symbol);
		return NULL;
	}
	ticker_bar_series_set_provider(series, "stooq");
	return series;
}

static gpointer
parse_quote(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_auto(GStrv) lines = NULL;
	g_auto(GStrv) fields = NULL;
	TickerQuote *quote;
	TickerDecimal price;
	gint64 volume;
	TickerDay day;

	(void)self;
	lines = csv_lines(body, call->symbol, "Symbol,", error);
	if (lines == NULL)
		return NULL;
	fields = lines[1] != NULL ? g_strsplit(lines[1], ",", -1) : g_new0(gchar *, 1);
	if (!field_decimal(fields, 6, &price)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "stooq does not know %s", call->symbol);
		return NULL;
	}
	quote = ticker_quote_new(call->symbol, "USD", &price);
	if (field_decimal(fields, 8, &quote->previous_close))
		quote->has_previous_close = TRUE;
	if (field_decimal(fields, 4, &quote->high) && field_decimal(fields, 5, &quote->low)) {
		quote->has_range = TRUE;
		if (!field_decimal(fields, 3, &quote->open))
			quote->open = price;
	}
	if (field(fields, 7) != NULL && g_ascii_string_to_signed(field(fields, 7), 10, 0, G_MAXINT64, &volume, NULL))
		quote->volume = volume;
	day = field(fields, 1) != NULL ? ticker_day_parse(field(fields, 1), NULL) : TICKER_DAY_NONE;
	if (day != TICKER_DAY_NONE)
		quote->market_time = ticker_day_to_unix_usec(day);
	ticker_quote_set_provider(quote, "stooq");
	return quote;
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
stooq_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "stooq";
}

static const gchar *
stooq_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "Stooq";
}

static TickerProviderCapability
stooq_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_QUOTE | TICKER_PROVIDER_CAPABILITY_HISTORY;
}

static gchar *
quote_url(
	TickerHttpProvider *self,
	const gchar        *symbol
){
	g_autofree gchar *mapped = stooq_symbol(symbol);

	/* a symbol Stooq cannot name gets a URL its server answers "No data" to */
	return ticker_http_provider_url(self, "/q/l/", "s", mapped != NULL ? mapped : "unsupported", "f",
		"sd2t2ohlcvp", "h", "", "e", "csv", NULL);
}

static void
stooq_fetch_quotes_async(
	TickerProvider      *provider,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_http_provider_run_each(TICKER_HTTP_PROVIDER(provider), symbols, quote_url, parse_quote,
		(GDestroyNotify)ticker_quote_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(stooq_fetch_quotes_finish, GPtrArray)

/* a day as Stooq's YYYYMMDD */
static gchar *
compact_day(
	TickerDay day
){
	gint year;
	gint month;
	gint mday;

	if (day == TICKER_DAY_NONE)
		return NULL;
	ticker_day_get_ymd(day, &year, &month, &mday);
	return g_strdup_printf("%04d%02d%02d", year, month, mday);
}

static void
stooq_fetch_history_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autofree gchar *mapped = stooq_symbol(symbol);
	g_autofree gchar *start = compact_day(from);
	g_autofree gchar *end = compact_day(to);
	g_autofree gchar *url = NULL;
	TickerHttpCall *call;

	if (mapped == NULL) {
		ticker_http_provider_fail(TICKER_HTTP_PROVIDER(provider), g_error_new(TICKER_ERROR,
			TICKER_ERROR_NOT_FOUND, "stooq has no name for %s", symbol), callback, user_data);
		return;
	}
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(provider), "/q/d/l/", "s", mapped, "i", "d", "d1", start,
		"d2", end, NULL);
	call = ticker_http_call_new(symbol);
	call->from = from;
	call->to = to;
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(provider), url, call, parse_history,
		(GDestroyNotify)ticker_bar_series_unref, cancellable, callback, user_data);
}

TICKER_HTTP_DEFINE_FINISH(stooq_fetch_history_finish, TickerBarSeries)

static void
ticker_stooq_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = stooq_get_name;
	iface->get_label = stooq_get_label;
	iface->get_capabilities = stooq_get_capabilities;
	iface->fetch_quotes_async = stooq_fetch_quotes_async;
	iface->fetch_quotes_finish = stooq_fetch_quotes_finish;
	iface->fetch_history_async = stooq_fetch_history_async;
	iface->fetch_history_finish = stooq_fetch_history_finish;
}

static void
ticker_stooq_provider_class_init(
	TickerStooqProviderClass *klass
){
	(void)klass;
}

static void
ticker_stooq_provider_init(
	TickerStooqProvider *self
){
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), STOOQ_BASE_URL);
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 60);
}

/**
 * ticker_stooq_provider_new:
 *
 * Returns: (transfer full): a Stooq provider
 */
TickerStooqProvider *
ticker_stooq_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_STOOQ_PROVIDER, NULL);
}
