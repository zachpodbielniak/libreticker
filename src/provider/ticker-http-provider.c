/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-http-provider.c - HTTP for providers: session, key, rate limit,
 * retries, status mapping; and the JSON reading helpers adapters share.
 *
 * A request goes through three steps, all on the caller's thread-default
 * main context:
 *
 *   1. wait for its slot: requests are spaced 60000 / per_minute ms apart
 *      (a per-provider schedule, so a burst of quotes is spread out rather
 *      than refused);
 *   2. send it;
 *   3. classify the answer: success (after the adapter's check_body), a
 *      retryable failure (429, 500, 502, 503, 504, a dropped connection)
 *      which is sent again after base_delay * 2^attempt ms -- or the
 *      server's Retry-After, when it asks for 30 seconds or less -- until
 *      max_retries is used up, or a final error.
 */

#include <math.h>
#include <string.h>

#include <libsoup/soup.h>

#include "ticker.h"
#include "ticker-http-provider-private.h"

#define TICKER_HTTP_DEFAULT_TIMEOUT    (20)        /* seconds */
#define TICKER_HTTP_MAX_RETRY_AFTER    (30)        /* seconds worth waiting for */

typedef struct
{
	SoupSession *session;
	gchar       *base_url;
	gchar       *api_key;
	gchar       *key_parameter;    /* query parameter carrying the key, or NULL */
	gchar       *key_header;       /* header carrying the key, or NULL */
	gchar       *key_format;       /* what precedes the key in the header ("Token ") */
	gchar       *user_agent;
	guint        per_minute;       /* 0: no limit */
	guint        max_retries;
	guint        base_delay_ms;
	gint64       next_slot;        /* monotonic usec of the next free slot */
	guint        burst;            /* requests that may go at once (1: evenly spaced) */
	gdouble      tokens;           /* the bucket: requests that may go now (negative: owed) */
	gint64       refilled;         /* monotonic usec the bucket was last topped up; 0: never */
	guint        requests;         /* sent so far (retries included) */
} TickerHttpProviderPrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE(TickerHttpProvider, ticker_http_provider, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_BASE_URL,
	PROP_API_KEY,
	PROP_USER_AGENT,
	N_PROPS
};

static GParamSpec *properties[N_PROPS];

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_http_provider_finalize(
	GObject *object
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(TICKER_HTTP_PROVIDER(object));
	g_clear_object(&priv->session);
	g_free(priv->base_url);
	g_free(priv->api_key);
	g_free(priv->key_parameter);
	g_free(priv->key_header);
	g_free(priv->key_format);
	g_free(priv->user_agent);

	G_OBJECT_CLASS(ticker_http_provider_parent_class)->finalize(object);
}

static void
ticker_http_provider_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(TICKER_HTTP_PROVIDER(object));
	switch (prop_id) {
	case PROP_BASE_URL:
		g_value_set_string(value, priv->base_url);
		break;
	case PROP_API_KEY:
		g_value_set_string(value, priv->api_key);
		break;
	case PROP_USER_AGENT:
		g_value_set_string(value, priv->user_agent);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
ticker_http_provider_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	TickerHttpProvider *self;

	self = TICKER_HTTP_PROVIDER(object);
	switch (prop_id) {
	case PROP_BASE_URL:
		ticker_http_provider_set_base_url(self, g_value_get_string(value));
		break;
	case PROP_API_KEY:
		ticker_http_provider_set_api_key(self, g_value_get_string(value));
		break;
	case PROP_USER_AGENT:
		ticker_http_provider_set_user_agent(self, g_value_get_string(value));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
ticker_http_provider_class_init(
	TickerHttpProviderClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = ticker_http_provider_finalize;
	object_class->get_property = ticker_http_provider_get_property;
	object_class->set_property = ticker_http_provider_set_property;

	/**
	 * TickerHttpProvider:base-url:
	 *
	 * Where the API lives, without a trailing slash. Tests point it at a
	 * local server.
	 */
	properties[PROP_BASE_URL] = g_param_spec_string("base-url", NULL, NULL, NULL,
		G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
	/**
	 * TickerHttpProvider:api-key:
	 *
	 * The API key, or %NULL for a keyless API.
	 */
	properties[PROP_API_KEY] = g_param_spec_string("api-key", NULL, NULL, NULL,
		G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
	/**
	 * TickerHttpProvider:user-agent:
	 *
	 * The User-Agent every request carries.
	 */
	properties[PROP_USER_AGENT] = g_param_spec_string("user-agent", NULL, NULL, NULL,
		G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, properties);
}

static void
ticker_http_provider_init(
	TickerHttpProvider *self
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(self);
	priv->user_agent = g_strdup_printf("libreticker/%s", ticker_version_string());
	priv->max_retries = 2;
	priv->burst = 1;
	priv->base_delay_ms = 500;
}

/* the session, made on first use so the User-Agent is final */
static SoupSession *
session(
	TickerHttpProvider *self
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(self);
	if (priv->session == NULL)
		priv->session = soup_session_new_with_options("user-agent", priv->user_agent,
			"timeout", (guint)TICKER_HTTP_DEFAULT_TIMEOUT, NULL);
	return priv->session;
}

/* ---------------------------------------------------------------------------
 * Settings
 * ------------------------------------------------------------------------- */

/**
 * ticker_http_provider_get_base_url:
 * @self: a provider
 *
 * Returns: (transfer none) (nullable): where the API lives
 */
const gchar *
ticker_http_provider_get_base_url(
	TickerHttpProvider *self
){
	g_return_val_if_fail(TICKER_IS_HTTP_PROVIDER(self), NULL);

	return ((TickerHttpProviderPrivate *)ticker_http_provider_get_instance_private(self))->base_url;
}

/**
 * ticker_http_provider_set_base_url:
 * @self: a provider
 * @base_url: where the API lives (a trailing slash is dropped)
 *
 * Points the provider at another server: a mirror, or a test server.
 */
void
ticker_http_provider_set_base_url(
	TickerHttpProvider *self,
	const gchar        *base_url
){
	TickerHttpProviderPrivate *priv;
	gsize length;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	priv = ticker_http_provider_get_instance_private(self);
	g_free(priv->base_url);
	priv->base_url = g_strdup(base_url);
	length = priv->base_url != NULL ? strlen(priv->base_url) : 0;
	while (length > 0 && priv->base_url[length - 1] == '/')
		priv->base_url[--length] = '\0';
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_BASE_URL]);
}

/**
 * ticker_http_provider_get_api_key:
 * @self: a provider
 *
 * Returns: (transfer none) (nullable): the API key
 */
const gchar *
ticker_http_provider_get_api_key(
	TickerHttpProvider *self
){
	g_return_val_if_fail(TICKER_IS_HTTP_PROVIDER(self), NULL);

	return ((TickerHttpProviderPrivate *)ticker_http_provider_get_instance_private(self))->api_key;
}

/**
 * ticker_http_provider_set_api_key:
 * @self: a provider
 * @api_key: (nullable): the key; empty or %NULL for none
 *
 * Sets the API key requests carry.
 */
void
ticker_http_provider_set_api_key(
	TickerHttpProvider *self,
	const gchar        *api_key
){
	TickerHttpProviderPrivate *priv;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	priv = ticker_http_provider_get_instance_private(self);
	g_free(priv->api_key);
	priv->api_key = api_key != NULL && *api_key != '\0' ? g_strstrip(g_strdup(api_key)) : NULL;
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_API_KEY]);
}

/**
 * ticker_http_provider_set_user_agent:
 * @self: a provider
 * @user_agent: (nullable): the User-Agent; %NULL for libreticker's own
 *
 * Sets the User-Agent; it takes effect before the first request.
 */
void
ticker_http_provider_set_user_agent(
	TickerHttpProvider *self,
	const gchar        *user_agent
){
	TickerHttpProviderPrivate *priv;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	priv = ticker_http_provider_get_instance_private(self);
	g_free(priv->user_agent);
	priv->user_agent = user_agent != NULL && *user_agent != '\0' ? g_strdup(user_agent) :
		g_strdup_printf("libreticker/%s", ticker_version_string());
	if (priv->session != NULL)
		soup_session_set_user_agent(priv->session, priv->user_agent);
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_USER_AGENT]);
}

/**
 * ticker_http_provider_set_rate_limit:
 * @self: a provider
 * @per_minute: requests allowed per minute; 0 for no limit
 *
 * Spaces requests so the provider's rate limit is never hit.
 */
void
ticker_http_provider_set_rate_limit(
	TickerHttpProvider *self,
	guint               per_minute
){
	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	((TickerHttpProviderPrivate *)ticker_http_provider_get_instance_private(self))->per_minute = per_minute;
}

/**
 * ticker_http_provider_set_rate_burst:
 * @self: a provider
 * @burst: how many requests may go at once (at least 1)
 *
 * Lets up to @burst requests go without waiting -- a dashboard asking for
 * a symbol's quote, history and dividends together -- while the rate set
 * by ticker_http_provider_set_rate_limit() still holds over time: a token
 * bucket of @burst tokens refilled at that rate. 1 (the default) spaces
 * every request evenly. Providers whose quota is counted per minute with
 * no allowance for bursts should keep 1.
 */
void
ticker_http_provider_set_rate_burst(
	TickerHttpProvider *self,
	guint               burst
){
	TickerHttpProviderPrivate *priv;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	priv = ticker_http_provider_get_instance_private(self);
	priv->burst = MAX(burst, 1);
	priv->tokens = priv->burst;
	priv->refilled = 0;
}

/**
 * ticker_http_provider_set_retry:
 * @self: a provider
 * @max_retries: how many times a failed request is sent again
 * @base_delay_ms: the wait before the first retry; it doubles each time
 *
 * Sets how 429/5xx answers and dropped connections are retried.
 */
void
ticker_http_provider_set_retry(
	TickerHttpProvider *self,
	guint               max_retries,
	guint               base_delay_ms
){
	TickerHttpProviderPrivate *priv;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));

	priv = ticker_http_provider_get_instance_private(self);
	priv->max_retries = max_retries;
	priv->base_delay_ms = base_delay_ms;
}

/**
 * ticker_http_provider_get_request_count:
 * @self: a provider
 *
 * Returns: how many requests were sent, retries included
 */
guint
ticker_http_provider_get_request_count(
	TickerHttpProvider *self
){
	g_return_val_if_fail(TICKER_IS_HTTP_PROVIDER(self), 0);

	return ((TickerHttpProviderPrivate *)ticker_http_provider_get_instance_private(self))->requests;
}

void
ticker_http_provider_set_key_parameter(
	TickerHttpProvider *self,
	const gchar        *name
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(self);
	g_free(priv->key_parameter);
	priv->key_parameter = g_strdup(name);
}

void
ticker_http_provider_set_key_header(
	TickerHttpProvider *self,
	const gchar        *name,
	const gchar        *prefix
){
	TickerHttpProviderPrivate *priv;

	priv = ticker_http_provider_get_instance_private(self);
	g_free(priv->key_header);
	g_free(priv->key_format);
	priv->key_header = g_strdup(name);
	priv->key_format = g_strdup(prefix);
}

gboolean
ticker_http_provider_require_key(
	TickerHttpProvider  *self,
	GError             **error
){
	const gchar *name;

	if (ticker_http_provider_get_api_key(self) != NULL)
		return TRUE;
	name = TICKER_IS_PROVIDER(self) ? ticker_provider_get_name(TICKER_PROVIDER(self)) : "provider";
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_AUTH,
		"%s needs an API key: add '%s: KEY' to secrets.yaml or set LIBRETICKER_%s_KEY", name, name,
		name);
	return FALSE;
}

/* ---------------------------------------------------------------------------
 * URLs
 * ------------------------------------------------------------------------- */

gchar *
ticker_http_provider_url(
	TickerHttpProvider *self,
	const gchar        *path,
	...
){
	TickerHttpProviderPrivate *priv;
	GString *url;
	const gchar *name;
	gboolean first;
	va_list args;

	priv = ticker_http_provider_get_instance_private(self);
	url = g_string_new(priv->base_url != NULL ? priv->base_url : "");
	g_string_append(url, path);
	first = strchr(path, '?') == NULL;
	va_start(args, path);
	for (name = va_arg(args, const gchar *); name != NULL; name = va_arg(args, const gchar *)) {
		const gchar *value = va_arg(args, const gchar *);

		if (value == NULL)
			continue;
		g_string_append_c(url, first ? '?' : '&');
		g_string_append_uri_escaped(url, name, NULL, FALSE);
		g_string_append_c(url, '=');
		g_string_append_uri_escaped(url, value, NULL, FALSE);
		first = FALSE;
	}
	va_end(args);
	if (priv->key_parameter != NULL && priv->api_key != NULL) {
		g_string_append_c(url, first ? '?' : '&');
		g_string_append(url, priv->key_parameter);
		g_string_append_c(url, '=');
		g_string_append_uri_escaped(url, priv->api_key, NULL, FALSE);
	}
	return g_string_free(url, FALSE);
}

/* a URL with its API key hidden, for messages */
static gchar *
redact(
	TickerHttpProvider *self,
	const gchar        *url
){
	TickerHttpProviderPrivate *priv;
	g_autofree gchar *escaped = NULL;
	gchar *found;
	GString *out;

	priv = ticker_http_provider_get_instance_private(self);
	if (priv->api_key == NULL)
		return g_strdup(url);
	escaped = g_uri_escape_string(priv->api_key, NULL, FALSE);
	out = g_string_new(url);
	while ((found = strstr(out->str, escaped)) != NULL) {
		gssize at = found - out->str;

		g_string_erase(out, at, (gssize)strlen(escaped));
		g_string_insert(out, at, "REDACTED");
	}
	return g_string_free(out, FALSE);
}

/* ---------------------------------------------------------------------------
 * Requests
 * ------------------------------------------------------------------------- */

typedef struct
{
	gchar       *url;
	SoupMessage *message;
	guint        attempt;
	GSource     *timer;        /* waiting for a slot or a retry */
	GSource     *cancel;       /* ends that wait when cancelled */
	gint64       queued;       /* when it was asked for (monotonic, for the debug log) */
	gint64       sent;         /* when it last went out */
} Request;

/* stops waiting: both sources go */
static void
request_stop_waiting(
	Request *request
){
	if (request->timer != NULL) {
		g_source_destroy(request->timer);
		g_clear_pointer(&request->timer, g_source_unref);
	}
	if (request->cancel != NULL) {
		g_source_destroy(request->cancel);
		g_clear_pointer(&request->cancel, g_source_unref);
	}
}

static void
request_free(
	gpointer data
){
	Request *request;

	request = data;
	request_stop_waiting(request);
	g_free(request->url);
	g_clear_object(&request->message);
	g_free(request);
}

static void send_now(GTask *task);

/* the slot has come: send (the wait owned the task's reference) */
static gboolean
on_slot(
	gpointer data
){
	GTask *task = data;

	request_stop_waiting(g_task_get_task_data(task));
	send_now(task);
	return G_SOURCE_REMOVE;
}

/* cancelled while waiting: fail now rather than when the slot comes */
static gboolean
on_cancelled(
	GCancellable *cancellable,
	gpointer      data
){
	GTask *task = data;

	(void)cancellable;
	request_stop_waiting(g_task_get_task_data(task));
	g_task_return_error_if_cancelled(task);
	g_object_unref(task);
	return G_SOURCE_REMOVE;
}

/* waits @delay_ms on the task's context, then sends; takes @task */
static void
send_after(
	GTask *task,
	guint  delay_ms
){
	Request *request;

	if (delay_ms == 0) {
		send_now(task);
		return;
	}
	request = g_task_get_task_data(task);
	request->timer = g_timeout_source_new(delay_ms);
	g_task_attach_source(task, request->timer, on_slot);
	if (g_task_get_cancellable(task) != NULL) {
		request->cancel = g_cancellable_source_new(g_task_get_cancellable(task));
		g_task_attach_source(task, request->cancel, G_SOURCE_FUNC(on_cancelled));
	}
}

/* the next free slot under the rate limit, in ms from now */
static guint
take_slot(
	TickerHttpProvider *self
){
	TickerHttpProviderPrivate *priv;
	gint64 now;
	gint64 start;

	priv = ticker_http_provider_get_instance_private(self);
	if (priv->per_minute == 0)
		return 0;
	now = g_get_monotonic_time();

	/* a burst allowance: a token bucket refilled at the rate, the debt
	 * of requests sent beyond it paid back in time */
	if (priv->burst > 1) {
		gdouble per_usec = priv->per_minute / (60.0 * G_USEC_PER_SEC);

		if (priv->refilled == 0)
			priv->tokens = priv->burst;
		else
			priv->tokens = MIN((gdouble)priv->burst, priv->tokens + (now - priv->refilled) * per_usec);
		priv->refilled = now;
		priv->tokens -= 1.0;
		return priv->tokens >= 0 ? 0 : (guint)ceil(-priv->tokens / per_usec / 1000.0);
	}

	start = MAX(now, priv->next_slot);
	priv->next_slot = start + (G_USEC_PER_SEC * 60) / priv->per_minute;
	return (guint)((start - now) / 1000);
}

/* whether a failed status is worth sending again */
static gboolean
status_is_retryable(
	guint status
){
	return status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
}

/* the Retry-After header in seconds, or -1 */
static gint
retry_after(
	SoupMessage *message
){
	const gchar *value;
	gint64 seconds;

	value = soup_message_headers_get_one(soup_message_get_response_headers(message), "Retry-After");
	if (value == NULL || !g_ascii_string_to_signed(value, 10, 0, G_MAXINT, &seconds, NULL))
		return -1;
	return (gint)seconds;
}

/* a final error for an HTTP status */
static GError *
status_error(
	TickerHttpProvider *self,
	const gchar        *url,
	guint               status,
	const gchar        *reason
){
	g_autofree gchar *shown = redact(self, url);
	const gchar *name;
	gint code;

	name = TICKER_IS_PROVIDER(self) ? ticker_provider_get_name(TICKER_PROVIDER(self)) : "provider";
	if (status == 401 || status == 403)
		code = TICKER_ERROR_AUTH;
	else if (status == 404)
		code = TICKER_ERROR_NOT_FOUND;
	else if (status == 429)
		code = TICKER_ERROR_RATE_LIMITED;
	else if (status >= 500)
		code = TICKER_ERROR_NETWORK;
	else
		code = TICKER_ERROR_FAILED;
	return g_error_new(TICKER_ERROR, code, "%s answered %u %s (%s)", name, status,
		reason != NULL ? reason : "", shown);
}

static void
send_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GBytes) body = NULL;
	g_autoptr(GError) error = NULL;
	TickerHttpProvider *self;
	TickerHttpProviderPrivate *priv;
	TickerHttpProviderClass *klass;
	Request *request;
	guint status;
	gint wait;

	self = g_task_get_source_object(task);
	priv = ticker_http_provider_get_instance_private(self);
	request = g_task_get_task_data(task);
	body = soup_session_send_and_read_finish(SOUP_SESSION(source), result, &error);
	g_debug("%s: answered in %" G_GINT64_FORMAT " ms (%u)", ticker_provider_get_name(TICKER_PROVIDER(self)),
		(g_get_monotonic_time() - request->sent) / 1000, soup_message_get_status(request->message));

	/* transport failures: cancelled stays cancelled; the rest may retry */
	if (body == NULL) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_task_return_error(task, g_steal_pointer(&error));
			return;
		}
		if (request->attempt < priv->max_retries) {
			request->attempt++;
			send_after(g_steal_pointer(&task), priv->base_delay_ms << (request->attempt - 1));
			return;
		}
		{
			g_autofree gchar *shown = redact(self, request->url);

			g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NETWORK, "%s is unreachable: %s (%s)",
				ticker_provider_get_name(TICKER_PROVIDER(self)), error->message, shown);
		}
		return;
	}

	/* HTTP failures: retry what is worth it, map the rest */
	status = soup_message_get_status(request->message);
	if (status < 200 || status >= 300) {
		wait = retry_after(request->message);
		if (status_is_retryable(status) && request->attempt < priv->max_retries &&
		    wait <= TICKER_HTTP_MAX_RETRY_AFTER) {
			request->attempt++;
			send_after(g_steal_pointer(&task), wait >= 0 ? (guint)wait * 1000 :
				priv->base_delay_ms << (request->attempt - 1));
			return;
		}
		klass = TICKER_HTTP_PROVIDER_GET_CLASS(self);
		/* an API may explain itself in the body: let the adapter say */
		if (klass->check_body != NULL && !klass->check_body(self, status, body, &error)) {
			g_task_return_error(task, g_steal_pointer(&error));
			return;
		}
		g_task_return_error(task, status_error(self, request->url, status,
			soup_message_get_reason_phrase(request->message)));
		return;
	}
	klass = TICKER_HTTP_PROVIDER_GET_CLASS(self);
	if (klass->check_body != NULL && !klass->check_body(self, status, body, &error)) {
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	g_task_return_pointer(task, g_steal_pointer(&body), (GDestroyNotify)g_bytes_unref);
}

static void
send_now(
	GTask *task
){
	TickerHttpProvider *self;
	TickerHttpProviderPrivate *priv;
	Request *request;

	self = g_task_get_source_object(task);
	priv = ticker_http_provider_get_instance_private(self);
	request = g_task_get_task_data(task);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	/* a retry needs a fresh message */
	g_clear_object(&request->message);
	request->message = soup_message_new(SOUP_METHOD_GET, request->url);
	if (priv->key_header != NULL && priv->api_key != NULL) {
		g_autofree gchar *value = g_strconcat(priv->key_format != NULL ? priv->key_format : "", priv->api_key, NULL);

		soup_message_headers_append(soup_message_get_request_headers(request->message),
			priv->key_header, value);
	}
	soup_message_headers_append(soup_message_get_request_headers(request->message), "Accept",
		"application/json, text/csv, */*");
	priv->requests++;
	request->sent = g_get_monotonic_time();
	if (request->attempt == 0) {
		g_autofree gchar *shown = redact(self, request->url);

		g_debug("%s: GET %s (waited %" G_GINT64_FORMAT " ms for its slot)",
			ticker_provider_get_name(TICKER_PROVIDER(self)), shown, (request->sent - request->queued) / 1000);
	}
	soup_session_send_and_read_async(session(self), request->message, G_PRIORITY_DEFAULT,
		g_task_get_cancellable(task), send_done, task);
}

/* whether @url may be fetched while the network is switched off */
static gboolean
network_allowed(
	const gchar *url
){
	const gchar *off;
	g_autoptr(GUri) uri = NULL;
	const gchar *host;

	off = g_getenv("LIBRETICKER_NO_NETWORK");
	if (off == NULL || *off == '\0')
		return TRUE;
	uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
	host = uri != NULL ? g_uri_get_host(uri) : NULL;
	return host != NULL && (strcmp(host, "127.0.0.1") == 0 || strcmp(host, "localhost") == 0);
}

/**
 * ticker_http_provider_get_async:
 * @self: a provider
 * @url: the URL
 * @cancellable: (nullable): a cancellable
 * @callback: called with the answer
 * @user_data: data for @callback
 *
 * GETs @url under the provider's rate limit and retry policy.
 */
void
ticker_http_provider_get_async(
	TickerHttpProvider  *self,
	const gchar         *url,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	Request *request;
	g_autoptr(GUri) uri = NULL;

	g_return_if_fail(TICKER_IS_HTTP_PROVIDER(self));
	g_return_if_fail(url != NULL);

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_get_async);
	uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
	if (uri == NULL || g_uri_get_host(uri) == NULL) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a URL", url);
		g_object_unref(task);
		return;
	}
	if (!network_allowed(url)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NETWORK,
			"network access is switched off (LIBRETICKER_NO_NETWORK)");
		g_object_unref(task);
		return;
	}
	request = g_new0(Request, 1);
	request->url = g_strdup(url);
	request->queued = g_get_monotonic_time();
	g_task_set_task_data(task, request, request_free);
	send_after(task, take_slot(self));
}

/**
 * ticker_http_provider_get_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for a %TICKER_ERROR error
 *
 * Returns: (transfer full) (nullable): the body
 */
GBytes *
ticker_http_provider_get_finish(
	TickerHttpProvider  *self,
	GAsyncResult        *result,
	GError             **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Running a fetch through a parser
 * ------------------------------------------------------------------------- */

TickerHttpCall *
ticker_http_call_new(
	const gchar *symbol
){
	TickerHttpCall *call;

	call = g_new0(TickerHttpCall, 1);
	call->symbol = g_strdup(symbol);
	call->from = TICKER_DAY_NONE;
	call->to = TICKER_DAY_NONE;
	return call;
}

void
ticker_http_call_free(
	TickerHttpCall *call
){
	if (call == NULL)
		return;
	g_free(call->symbol);
	g_strfreev(call->symbols);
	g_free(call->metric);
	g_free(call->query);
	if (call->extra != NULL && call->extra_free != NULL)
		call->extra_free(call->extra);
	g_free(call);
}

typedef struct
{
	TickerHttpCall      *call;
	TickerHttpParseFunc  parse;
	GDestroyNotify       free_func;
} Run;

static void
run_free(
	gpointer data
){
	Run *run;

	run = data;
	ticker_http_call_free(run->call);
	g_free(run);
}

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GBytes) body = NULL;
	GError *error;
	gpointer data;
	Run *run;

	error = NULL;
	run = g_task_get_task_data(task);
	body = ticker_http_provider_get_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	if (body == NULL) {
		g_task_return_error(task, error);
		return;
	}
	data = run->parse(TICKER_HTTP_PROVIDER(source), run->call, body, &error);
	if (data == NULL)
		g_task_return_error(task, error != NULL ? error : g_error_new(TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: the answer could not be read", ticker_provider_get_name(TICKER_PROVIDER(source))));
	else
		g_task_return_pointer(task, data, run->free_func);
}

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
){
	GTask *task;
	Run *run;

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_run);
	run = g_new0(Run, 1);
	run->call = call;
	run->parse = parse;
	run->free_func = free_func;
	g_task_set_task_data(task, run, run_free);
	ticker_http_provider_get_async(self, url, cancellable, run_done, task);
}

gpointer
ticker_http_provider_run_finish(
	TickerHttpProvider  *self,
	GAsyncResult        *result,
	GError             **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

typedef struct
{
	GStrv                symbols;
	guint                next;
	TickerHttpUrlFunc    url_func;
	TickerHttpParseFunc  parse;
	GPtrArray           *items;
} Each;

static void
each_free(
	gpointer data
){
	Each *each;

	each = data;
	g_strfreev(each->symbols);
	g_ptr_array_unref(each->items);
	g_free(each);
}

static void each_next(GTask *task);

static void
each_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task;
	Each *each;
	GError *error;
	gpointer item;

	task = user_data;
	each = g_task_get_task_data(task);
	error = NULL;
	item = ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	if (item != NULL) {
		g_ptr_array_add(each->items, item);
	} else if (g_error_matches(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND)) {
		g_error_free(error);
	} else {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	each_next(task);
}

static void
each_next(
	GTask *task
){
	TickerHttpProvider *self;
	Each *each;
	g_autofree gchar *url = NULL;
	const gchar *symbol;

	self = g_task_get_source_object(task);
	each = g_task_get_task_data(task);
	if (each->symbols[each->next] == NULL) {
		g_task_return_pointer(task, g_ptr_array_ref(each->items), (GDestroyNotify)g_ptr_array_unref);
		g_object_unref(task);
		return;
	}
	symbol = each->symbols[each->next++];
	url = each->url_func(self, symbol);
	ticker_http_provider_run(self, url, ticker_http_call_new(symbol), each->parse, NULL,
		g_task_get_cancellable(task), each_done, task);
}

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
){
	GTask *task;
	Each *each;

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_run);
	each = g_new0(Each, 1);
	each->symbols = g_strdupv((gchar **)symbols);
	each->url_func = url_func;
	each->parse = parse;
	each->items = g_ptr_array_new_with_free_func(free_item);
	g_task_set_task_data(task, each, each_free);
	each_next(task);
}

void
ticker_http_provider_fail(
	TickerHttpProvider  *self,
	GError              *error,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;

	task = g_task_new(self, NULL, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_run);
	g_task_return_error(task, error);
	g_object_unref(task);
}

/* ---------------------------------------------------------------------------
 * JSON
 * ------------------------------------------------------------------------- */

JsonNode *
ticker_json_parse(
	GBytes       *body,
	const gchar  *provider,
	GError      **error
){
	g_autoptr(JsonParser) parser = NULL;
	g_autoptr(GError) cause = NULL;
	gconstpointer data;
	gsize length;

	data = g_bytes_get_data(body, &length);
	parser = json_parser_new_immutable();
	if (length == 0 || !json_parser_load_from_data(parser, data, (gssize)length, &cause)) {
		/* an HTML error page is the usual culprit: say so briefly */
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: the answer is not JSON (%s)", provider,
			length == 0 ? "it is empty" : cause->message);
		return NULL;
	}
	return json_node_ref(json_parser_get_root(parser));
}

JsonObject *
ticker_json_object(
	JsonNode *node
){
	return node != NULL && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

JsonArray *
ticker_json_array(
	JsonNode *node
){
	return node != NULL && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
}

static JsonNode *
member(
	JsonObject  *object,
	const gchar *name
){
	if (object == NULL || name == NULL || !json_object_has_member(object, name))
		return NULL;
	return json_object_get_member(object, name);
}

JsonObject *
ticker_json_get_object(
	JsonObject  *object,
	const gchar *name
){
	return ticker_json_object(member(object, name));
}

JsonArray *
ticker_json_get_array(
	JsonObject  *object,
	const gchar *name
){
	return ticker_json_array(member(object, name));
}

/* a string member; "None", "-", "N/A" and "" count as missing */
const gchar *
ticker_json_get_string(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;
	const gchar *text;

	node = member(object, name);
	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING)
		return NULL;
	text = json_node_get_string(node);
	if (text == NULL || *text == '\0' || strcmp(text, "None") == 0 || strcmp(text, "-") == 0 ||
	    strcmp(text, "N/A") == 0 || strcmp(text, "null") == 0)
		return NULL;
	return text;
}

gboolean
ticker_json_node_get_double(
	JsonNode *node,
	gdouble  *out
){
	GType type;
	gchar *end;
	const gchar *text;
	gdouble value;

	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return FALSE;
	type = json_node_get_value_type(node);
	if (type == G_TYPE_DOUBLE || type == G_TYPE_FLOAT) {
		value = json_node_get_double(node);
	} else if (type == G_TYPE_INT64 || type == G_TYPE_INT || type == G_TYPE_LONG) {
		value = (gdouble)json_node_get_int(node);
	} else if (type == G_TYPE_STRING) {
		text = json_node_get_string(node);
		if (text == NULL || *text == '\0')
			return FALSE;
		value = g_ascii_strtod(text, &end);
		/* "12.5%" is 12.5; anything else after the number is not a number */
		if (end == text || (*end != '\0' && strcmp(end, "%") != 0))
			return FALSE;
	} else {
		return FALSE;
	}
	if (!isfinite(value))
		return FALSE;
	*out = value;
	return TRUE;
}

gboolean
ticker_json_get_double(
	JsonObject  *object,
	const gchar *name,
	gdouble     *out
){
	return ticker_json_node_get_double(member(object, name), out);
}

gboolean
ticker_json_get_int(
	JsonObject  *object,
	const gchar *name,
	gint64      *out
){
	gdouble value;

	if (!ticker_json_get_double(object, name, &value) || value > 9.2e18 || value < -9.2e18)
		return FALSE;
	*out = (gint64)value;
	return TRUE;
}

/*
 * ticker_json_get_decimal:
 * An exact amount: a string is parsed as written ("0.2690" stays exact);
 * a JSON number goes through its shortest decimal form, so 0.1 is 0.1.
 */
gboolean
ticker_json_get_decimal(
	JsonObject    *object,
	const gchar   *name,
	TickerDecimal *out
){
	JsonNode *node;
	gdouble value;
	gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];

	node = member(object, name);
	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return FALSE;
	if (json_node_get_value_type(node) == G_TYPE_STRING) {
		const gchar *text = ticker_json_get_string(object, name);

		return text != NULL && ticker_decimal_parse(text, out, NULL);
	}
	if (!ticker_json_node_get_double(node, &value))
		return FALSE;
	g_ascii_formatd(buffer, sizeof buffer, "%.10g", value);
	return ticker_decimal_parse(buffer, out, NULL);
}

gboolean
ticker_http_decimal(
	gdouble        value,
	guint          places,
	TickerDecimal *out
){
	gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];
	TickerDecimal parsed;

	if (!isfinite(value) || fabs(value) > 9.0e12)
		return FALSE;
	g_ascii_formatd(buffer, sizeof buffer, "%.12g", value);
	if (!ticker_decimal_parse(buffer, &parsed, NULL))
		return FALSE;
	return ticker_decimal_round(&parsed, places, TICKER_ROUND_HALF_EVEN, out, NULL);
}

TickerDay
ticker_text_to_day(
	const gchar *text
){
	gchar date[11];

	if (text == NULL || strlen(text) < 10)
		return TICKER_DAY_NONE;
	memcpy(date, text, 10);
	date[10] = '\0';
	return ticker_day_parse(date, NULL);
}

TickerDay
ticker_unix_to_market_day(
	gint64 seconds
){
	static GTimeZone *zone = NULL;
	g_autoptr(GDateTime) utc = NULL;
	g_autoptr(GDateTime) local = NULL;
	gint year;
	gint month;
	gint day;

	/* the exchange's zone, read once: loading it is a tzfile parse, and a
	 * long price history converts tens of thousands of timestamps */
	if (g_once_init_enter_pointer(&zone)) {
		GTimeZone *loaded = g_time_zone_new_identifier("America/New_York");

		if (loaded == NULL)
			loaded = g_time_zone_new_offset(-5 * 3600);
		g_once_init_leave_pointer(&zone, loaded);
	}
	utc = g_date_time_new_from_unix_utc(seconds);
	if (utc == NULL)
		return TICKER_DAY_NONE;
	local = g_date_time_to_timezone(utc, zone);
	g_date_time_get_ymd(local, &year, &month, &day);
	return ticker_day_from_ymd(year, month, day);
}

TickerDay
ticker_json_get_day(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;
	gint64 seconds;

	node = member(object, name);
	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return TICKER_DAY_NONE;
	if (json_node_get_value_type(node) == G_TYPE_STRING)
		return ticker_text_to_day(ticker_json_get_string(object, name));
	if (!ticker_json_get_int(object, name, &seconds) || seconds <= 0)
		return TICKER_DAY_NONE;
	return ticker_unix_to_market_day(seconds);
}
