/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-test-server.h - a loopback HTTP server for provider tests.
 *
 * It answers requests from recorded payloads (tests/fixtures/http/...)
 * or literal bodies, on 127.0.0.1, in the test's main context, so a
 * provider talks real HTTP without the network. A route matches a path
 * and, optionally, a fragment of the query ("function=DIVIDENDS"); the
 * first matching route answers. A route can answer with a sequence of
 * statuses (503 then 200) to exercise retries.
 */

#ifndef TICKER_TEST_SERVER_H
#define TICKER_TEST_SERVER_H

#include <ticker.h>

G_BEGIN_DECLS

typedef struct _TickerTestServer TickerTestServer;

TickerTestServer *
ticker_test_server_new(
	void
);

void
ticker_test_server_free(
	TickerTestServer *self
);

/* the server's base URL: "http://127.0.0.1:PORT" */
const gchar *
ticker_test_server_get_url(
	TickerTestServer *self
);

/* answers @path (and @query_part, if given) with a fixture file's bytes */
void
ticker_test_server_add_file(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query_part,
	guint             status,
	const gchar      *fixture
);

/* answers with a literal body */
void
ticker_test_server_add_body(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query_part,
	guint             status,
	const gchar      *body
);

/* before the route's own answer, answers @count times with @status
 * (and Retry-After: @retry_after seconds when >= 0) */
void
ticker_test_server_fail_first(
	TickerTestServer *self,
	const gchar      *path,
	guint             count,
	guint             status,
	gint              retry_after
);

/* how many requests reached @path (all paths: NULL) */
guint
ticker_test_server_get_hits(
	TickerTestServer *self,
	const gchar      *path
);

/* the last request's query string and a request header */
const gchar *
ticker_test_server_get_last_query(
	TickerTestServer *self
);

const gchar *
ticker_test_server_get_last_header(
	TickerTestServer *self,
	const gchar      *name
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerTestServer, ticker_test_server_free)

G_END_DECLS

#endif /* TICKER_TEST_SERVER_H */
