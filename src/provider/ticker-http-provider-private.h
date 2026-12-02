/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-http-provider-private.h - what HTTP adapters share inside the
 * library: building URLs, running a request through a parser, and
 * reading the loosely typed JSON web APIs answer with.
 */

#ifndef TICKER_HTTP_PROVIDER_PRIVATE_H
#define TICKER_HTTP_PROVIDER_PRIVATE_H

#include <json-glib/json-glib.h>

#include "ticker.h"

G_BEGIN_DECLS

/*
 * TickerHttpCall:
 * What one provider fetch asked for, handed to the parser with the body.
 */
typedef struct
{
	gchar     *symbol;
	gchar    **symbols;
	TickerDay  from;
	TickerDay  to;
	gchar     *metric;
	gchar     *query;
	guint      limit;
	gpointer   extra;          /* adapter data, freed with extra_free */
	GDestroyNotify extra_free;
} TickerHttpCall;

TickerHttpCall *
ticker_http_call_new(
	const gchar *symbol
);

void
ticker_http_call_free(
	TickerHttpCall *call
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerHttpCall, ticker_http_call_free)

/* turns an answer into a record (or array of records), or fails */
typedef gpointer (*TickerHttpParseFunc)(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
);

/*
 * ticker_http_provider_url:
 * base_url + path + "?" + the NULL-terminated name/value pairs, each
 * escaped; NULL values are skipped. The API key is added as
 * key_parameter when the provider has one.
 */
gchar *
ticker_http_provider_url(
	TickerHttpProvider *self,
	const gchar        *path,
	...
) G_GNUC_NULL_TERMINATED;

/* the query-string name the key goes in ("apikey"), or NULL for a header */
void
ticker_http_provider_set_key_parameter(
	TickerHttpProvider *self,
	const gchar        *name
);

/* a header carrying the key: its name, and what precedes the key ("Token ") */
void
ticker_http_provider_set_key_header(
	TickerHttpProvider *self,
	const gchar        *name,
	const gchar        *prefix
);

/* fails with AUTH, naming the provider, when it has no key */
gboolean
ticker_http_provider_require_key(
	TickerHttpProvider  *self,
	GError             **error
);

/*
 * ticker_http_provider_run:
 * GETs @url, parses the body with @parse and completes a task whose
 * source is @self with the result (freed with @free_func) or the error.
 * Takes @call.
 */
void
ticker_http_provider_run(
	TickerHttpProvider  *self,
	const gchar         *url,
	TickerHttpCall      *call,
	TickerHttpParseFunc  parse,
	GDestroyNotify       free_func,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gpointer
ticker_http_provider_run_finish(
	TickerHttpProvider  *self,
	GAsyncResult        *result,
	GError             **error
);

/* the URL for one symbol of a multi-symbol fetch */
typedef gchar *(*TickerHttpUrlFunc)(
	TickerHttpProvider *self,
	const gchar        *symbol
);

/*
 * ticker_http_provider_run_each:
 * Runs one request per symbol, in turn, and completes with a GPtrArray of
 * the parsed records (each freed with @free_item). A symbol the API does
 * not know (NOT_FOUND) is left out; any other failure fails the whole
 * fetch. Finish with ticker_http_provider_run_finish().
 */
void
ticker_http_provider_run_each(
	TickerHttpProvider  *self,
	const gchar * const *symbols,
	TickerHttpUrlFunc    url_func,
	TickerHttpParseFunc  parse,
	GDestroyNotify       free_item,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

/* defines a TickerProvider finish vfunc returning @Type over run_finish */
#define TICKER_HTTP_DEFINE_FINISH(name, Type) \
	static Type * \
	name( \
		TickerProvider  *provider, \
		GAsyncResult    *result, \
		GError         **error \
	){ \
		return ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(provider), result, error); \
	}

/* completes at once with an error, the way run would */
void
ticker_http_provider_fail(
	TickerHttpProvider  *self,
	GError              *error,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

/* ---------------------------------------------------------------------------
 * Reading JSON
 *
 * Web APIs write numbers as numbers, strings ("12.5"), "None", "-" or
 * null. These read what is there and report whether there was a value.
 * ------------------------------------------------------------------------- */

JsonNode *
ticker_json_parse(
	GBytes       *body,
	const gchar  *provider,
	GError      **error
);

JsonObject *
ticker_json_object(
	JsonNode *node
);

JsonArray *
ticker_json_array(
	JsonNode *node
);

JsonObject *
ticker_json_get_object(
	JsonObject  *object,
	const gchar *member
);

JsonArray *
ticker_json_get_array(
	JsonObject  *object,
	const gchar *member
);

const gchar *
ticker_json_get_string(
	JsonObject  *object,
	const gchar *member
);

gboolean
ticker_json_get_double(
	JsonObject  *object,
	const gchar *member,
	gdouble     *out
);

gboolean
ticker_json_get_int(
	JsonObject  *object,
	const gchar *member,
	gint64      *out
);

gboolean
ticker_json_get_decimal(
	JsonObject    *object,
	const gchar   *member,
	TickerDecimal *out
);

/* an ISO date ("2024-03-15", "2024-03-15T00:00:00Z") or unix seconds */
TickerDay
ticker_json_get_day(
	JsonObject  *object,
	const gchar *member
);

gboolean
ticker_json_node_get_double(
	JsonNode *node,
	gdouble  *out
);

/*
 * ticker_http_decimal:
 * An API's floating-point price as an exact decimal rounded to @places
 * (prices travel as float32 artifacts such as 70.19999694824219).
 */
gboolean
ticker_http_decimal(
	gdouble        value,
	guint          places,
	TickerDecimal *out
);

/* a day from a "YYYY-MM-DD..." string, %TICKER_DAY_NONE otherwise */
TickerDay
ticker_text_to_day(
	const gchar *text
);

/* the day of unix seconds in New York, the US markets' calendar */
TickerDay
ticker_unix_to_market_day(
	gint64 seconds
);

G_END_DECLS

#endif /* TICKER_HTTP_PROVIDER_PRIVATE_H */
