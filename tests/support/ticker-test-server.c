/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-test-server.c - a loopback HTTP server answering from fixtures.
 */

#include <string.h>

#include <libsoup/soup.h>

#include "ticker-test-server.h"
#include "ticker-test-support.h"

typedef struct
{
	gchar  *path;
	gchar  *query_part;
	guint   status;
	GBytes *body;
	guint   fail_count;
	guint   fail_status;
	gint    retry_after;
	guint   hits;
} Route;

struct _TickerTestServer
{
	SoupServer *server;
	gchar      *url;
	GPtrArray  *routes;
	guint       hits;
	gchar      *last_query;
	GHashTable *last_headers;
};

static void
route_free(
	gpointer data
){
	Route *route;

	route = data;
	g_free(route->path);
	g_free(route->query_part);
	g_bytes_unref(route->body);
	g_free(route);
}

static Route *
find_route(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query
){
	guint i;

	for (i = 0; i < self->routes->len; i++) {
		Route *route = g_ptr_array_index(self->routes, i);

		if (strcmp(route->path, path) != 0)
			continue;
		if (route->query_part != NULL && (query == NULL || strstr(query, route->query_part) == NULL))
			continue;
		return route;
	}
	return NULL;
}

static void
remember_header(
	const char *name,
	const char *value,
	gpointer    user_data
){
	g_hash_table_insert(user_data, g_ascii_strdown(name, -1), g_strdup(value));
}

static void
handle(
	SoupServer        *server,
	SoupServerMessage *message,
	const char        *path,
	GHashTable        *query,
	gpointer           user_data
){
	TickerTestServer *self;
	GUri *uri;
	const gchar *raw_query;
	Route *route;

	(void)server;
	(void)query;
	self = user_data;
	self->hits++;
	uri = soup_server_message_get_uri(message);
	raw_query = g_uri_get_query(uri);
	g_free(self->last_query);
	self->last_query = g_strdup(raw_query);
	g_hash_table_remove_all(self->last_headers);
	soup_message_headers_foreach(soup_server_message_get_request_headers(message), remember_header,
		self->last_headers);

	route = find_route(self, path, raw_query);
	if (route == NULL) {
		soup_server_message_set_status(message, 404, NULL);
		soup_server_message_set_response(message, "text/plain", SOUP_MEMORY_COPY, "no route", 8);
		return;
	}
	route->hits++;
	if (route->fail_count > 0) {
		route->fail_count--;
		soup_server_message_set_status(message, route->fail_status, NULL);
		if (route->retry_after >= 0) {
			g_autofree gchar *seconds = g_strdup_printf("%d", route->retry_after);

			soup_message_headers_append(soup_server_message_get_response_headers(message), "Retry-After",
				seconds);
		}
		soup_server_message_set_response(message, "text/html", SOUP_MEMORY_COPY,
			"<html>busy</html>", 17);
		return;
	}
	soup_server_message_set_status(message, route->status, NULL);
	{
		gsize length;
		gconstpointer data = g_bytes_get_data(route->body, &length);

		soup_server_message_set_response(message, "application/octet-stream", SOUP_MEMORY_COPY, data, length);
	}
}

TickerTestServer *
ticker_test_server_new(
	void
){
	TickerTestServer *self;
	GError *error;
	GSList *uris;
	GUri *uri;

	self = g_new0(TickerTestServer, 1);
	self->routes = g_ptr_array_new_with_free_func(route_free);
	self->last_headers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->server = soup_server_new(NULL, NULL);
	soup_server_add_handler(self->server, NULL, handle, self, NULL);
	error = NULL;
	if (!soup_server_listen_local(self->server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error))
		g_error("cannot listen on 127.0.0.1: %s", error->message);
	uris = soup_server_get_uris(self->server);
	uri = uris->data;
	self->url = g_strdup_printf("http://127.0.0.1:%d", g_uri_get_port(uri));
	g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);
	return self;
}

void
ticker_test_server_free(
	TickerTestServer *self
){
	if (self == NULL)
		return;
	soup_server_disconnect(self->server);
	g_object_unref(self->server);
	g_ptr_array_unref(self->routes);
	g_hash_table_unref(self->last_headers);
	g_free(self->last_query);
	g_free(self->url);
	g_free(self);
}

const gchar *
ticker_test_server_get_url(
	TickerTestServer *self
){
	return self->url;
}

static Route *
add_route(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query_part,
	guint             status,
	GBytes           *body
){
	Route *route;

	route = g_new0(Route, 1);
	route->path = g_strdup(path);
	route->query_part = g_strdup(query_part);
	route->status = status;
	route->body = body;
	route->retry_after = -1;
	g_ptr_array_add(self->routes, route);
	return route;
}

void
ticker_test_server_add_file(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query_part,
	guint             status,
	const gchar      *fixture
){
	g_autofree gchar *file = ticker_test_fixture_path("http", fixture, NULL);
	g_autoptr(GError) error = NULL;
	gchar *contents;
	gsize length;

	if (!g_file_get_contents(file, &contents, &length, &error))
		g_error("fixture %s: %s", file, error->message);
	add_route(self, path, query_part, status, g_bytes_new_take(contents, length));
}

void
ticker_test_server_add_body(
	TickerTestServer *self,
	const gchar      *path,
	const gchar      *query_part,
	guint             status,
	const gchar      *body
){
	add_route(self, path, query_part, status, g_bytes_new(body, strlen(body)));
}

void
ticker_test_server_fail_first(
	TickerTestServer *self,
	const gchar      *path,
	guint             count,
	guint             status,
	gint              retry_after
){
	Route *route;

	route = find_route(self, path, NULL);
	if (route == NULL) {
		guint i;

		/* a route with a query part: the first on the path */
		for (i = 0; i < self->routes->len && route == NULL; i++)
			if (strcmp(((Route *)g_ptr_array_index(self->routes, i))->path, path) == 0)
				route = g_ptr_array_index(self->routes, i);
	}
	g_assert_nonnull(route);
	route->fail_count = count;
	route->fail_status = status;
	route->retry_after = retry_after;
}

guint
ticker_test_server_get_hits(
	TickerTestServer *self,
	const gchar      *path
){
	guint hits;
	guint i;

	if (path == NULL)
		return self->hits;
	hits = 0;
	for (i = 0; i < self->routes->len; i++) {
		Route *route = g_ptr_array_index(self->routes, i);

		if (strcmp(route->path, path) == 0)
			hits += route->hits;
	}
	return hits;
}

const gchar *
ticker_test_server_get_last_query(
	TickerTestServer *self
){
	return self->last_query;
}

const gchar *
ticker_test_server_get_last_header(
	TickerTestServer *self,
	const gchar      *name
){
	g_autofree gchar *key = g_ascii_strdown(name, -1);

	return g_hash_table_lookup(self->last_headers, key);
}
