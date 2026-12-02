/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-local-provider.c - synchronous lookups behind the asynchronous
 * provider contract.
 *
 * Each fetch creates a GTask on the caller's thread-default context, runs
 * the lookup at once and returns the result through the task. GTask defers
 * the callback to a later main-loop iteration, so callers see the same
 * ordering as with a network provider: the callback never runs before the
 * _async call has returned.
 */

#include "ticker.h"

typedef struct
{
	gchar *name;
	gchar *label;
} TickerLocalProviderPrivate;

static void ticker_local_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_ABSTRACT_TYPE_WITH_CODE(TickerLocalProvider, ticker_local_provider, G_TYPE_OBJECT,
	G_ADD_PRIVATE(TickerLocalProvider)
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_local_provider_iface_init))

enum
{
	PROP_0,
	PROP_NAME,
	PROP_LABEL,
	N_PROPS
};

static GParamSpec *properties[N_PROPS];

static void
ticker_local_provider_finalize(
	GObject *object
){
	TickerLocalProviderPrivate *priv;

	priv = ticker_local_provider_get_instance_private(TICKER_LOCAL_PROVIDER(object));
	g_free(priv->name);
	g_free(priv->label);

	G_OBJECT_CLASS(ticker_local_provider_parent_class)->finalize(object);
}

static void
ticker_local_provider_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	TickerLocalProviderPrivate *priv;

	priv = ticker_local_provider_get_instance_private(TICKER_LOCAL_PROVIDER(object));
	switch (prop_id) {
	case PROP_NAME:
		g_value_set_string(value, priv->name);
		break;
	case PROP_LABEL:
		g_value_set_string(value, priv->label);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
ticker_local_provider_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	TickerLocalProviderPrivate *priv;

	priv = ticker_local_provider_get_instance_private(TICKER_LOCAL_PROVIDER(object));
	switch (prop_id) {
	case PROP_NAME:
		g_free(priv->name);
		priv->name = g_value_dup_string(value);
		break;
	case PROP_LABEL:
		g_free(priv->label);
		priv->label = g_value_dup_string(value);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
ticker_local_provider_class_init(
	TickerLocalProviderClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = ticker_local_provider_finalize;
	object_class->get_property = ticker_local_provider_get_property;
	object_class->set_property = ticker_local_provider_set_property;

	/**
	 * TickerLocalProvider:name:
	 *
	 * The provider's stable identifier.
	 */
	properties[PROP_NAME] = g_param_spec_string("name", "Name",
		"The provider's stable identifier", "local",
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerLocalProvider:label:
	 *
	 * A human-readable name.
	 */
	properties[PROP_LABEL] = g_param_spec_string("label", "Label",
		"A human-readable name", NULL,
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

	g_object_class_install_properties(object_class, N_PROPS, properties);
}

static void
ticker_local_provider_init(
	TickerLocalProvider *self
){
	(void)self;
}

/**
 * ticker_local_provider_get_name:
 * @self: a local provider
 *
 * Returns: (transfer none): the provider's name
 */
const gchar *
ticker_local_provider_get_name(
	TickerLocalProvider *self
){
	TickerLocalProviderPrivate *priv;

	g_return_val_if_fail(TICKER_IS_LOCAL_PROVIDER(self), NULL);

	priv = ticker_local_provider_get_instance_private(self);
	return priv->name;
}

/* ---------------------------------------------------------------------------
 * The provider interface
 * ------------------------------------------------------------------------- */

static const gchar *
local_get_name(
	TickerProvider *provider
){
	return ticker_local_provider_get_name(TICKER_LOCAL_PROVIDER(provider));
}

static const gchar *
local_get_label(
	TickerProvider *provider
){
	TickerLocalProviderPrivate *priv;

	priv = ticker_local_provider_get_instance_private(TICKER_LOCAL_PROVIDER(provider));
	return priv->label != NULL ? priv->label : priv->name;
}

static TickerProviderCapability
local_get_capabilities(
	TickerProvider *provider
){
	TickerLocalProviderClass *klass;
	TickerProviderCapability caps;

	klass = TICKER_LOCAL_PROVIDER_GET_CLASS(provider);
	caps = TICKER_PROVIDER_CAPABILITY_NONE;
	if (klass->lookup_quote != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_QUOTE;
	if (klass->lookup_history != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_HISTORY;
	if (klass->lookup_dividends != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_DIVIDENDS;
	if (klass->lookup_splits != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_SPLITS;
	if (klass->lookup_fundamentals != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS;
	if (klass->lookup_metric != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_METRICS;
	if (klass->lookup_profile != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_PROFILE;
	if (klass->search != NULL)
		caps |= TICKER_PROVIDER_CAPABILITY_SEARCH;
	return caps;
}

/*
 * new_task:
 * A task for one fetch; NULL (after completing it as cancelled) when the
 * cancellable already fired, so a cancelled request never does work.
 */
static GTask *
new_task(
	TickerProvider      *provider,
	gpointer             source_tag,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;

	task = g_task_new(provider, cancellable, callback, user_data);
	g_task_set_source_tag(task, source_tag);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return NULL;
	}
	return task;
}

/*
 * unsupported:
 * Completes @task for a lookup the subclass does not implement.
 */
static void
unsupported(
	GTask       *task,
	const gchar *what
){
	g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
		"the %s provider does not supply %s",
		ticker_provider_get_name(TICKER_PROVIDER(g_task_get_source_object(task))), what);
	g_object_unref(task);
}

/*
 * return_pointer:
 * Completes @task with @result, or with @error when @result is NULL.
 */
static void
return_pointer(
	GTask          *task,
	gpointer        result,
	GDestroyNotify  destroy,
	GError         *error
){
	if (result != NULL)
		g_task_return_pointer(task, result, destroy);
	else if (error != NULL)
		g_task_return_error(task, error);
	else
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no data");
	g_object_unref(task);
}

static void
local_fetch_quotes_async(
	TickerProvider      *provider,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GPtrArray *quotes;
	GTask *task;
	guint i;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_quotes_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_quote == NULL) {
		unsupported(task, "quotes");
		return;
	}

	/* unknown symbols are left out; any other failure fails the request */
	quotes = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_quote_unref);
	for (i = 0; symbols[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		TickerQuote *quote;

		quote = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_quote(self, symbols[i], &error);
		if (quote != NULL) {
			g_ptr_array_add(quotes, quote);
		} else if (!g_error_matches(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND)) {
			g_ptr_array_unref(quotes);
			return_pointer(task, NULL, NULL, g_steal_pointer(&error));
			return;
		}
	}
	return_pointer(task, quotes, (GDestroyNotify)g_ptr_array_unref, NULL);
}

static GPtrArray *
local_fetch_quotes_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_history_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_history_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_history == NULL) {
		unsupported(task, "price history");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_history(self, symbol, from, to, &error);
	return_pointer(task, result, (GDestroyNotify)ticker_bar_series_unref, error);
}

static TickerBarSeries *
local_fetch_history_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_dividends_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_dividends_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_dividends == NULL) {
		unsupported(task, "dividends");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_dividends(self, symbol, from, to,
		&error);
	return_pointer(task, result, (GDestroyNotify)g_ptr_array_unref, error);
}

static GPtrArray *
local_fetch_dividends_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_splits_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_splits_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_splits == NULL) {
		unsupported(task, "splits");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_splits(self, symbol, from, to, &error);
	return_pointer(task, result, (GDestroyNotify)g_ptr_array_unref, error);
}

static GPtrArray *
local_fetch_splits_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_fundamentals_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_fundamentals_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_fundamentals == NULL) {
		unsupported(task, "fundamentals");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_fundamentals(self, symbol, &error);
	return_pointer(task, result, (GDestroyNotify)ticker_fundamentals_unref, error);
}

static TickerFundamentals *
local_fetch_fundamentals_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_metric_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	const gchar         *metric,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_metric_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_metric == NULL) {
		unsupported(task, "metric histories");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_metric(self, symbol, metric, &error);
	return_pointer(task, result, (GDestroyNotify)ticker_metric_series_unref, error);
}

static TickerMetricSeries *
local_fetch_metric_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_fetch_profile_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_profile == NULL) {
		unsupported(task, "profiles");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->lookup_profile(self, symbol, &error);
	return_pointer(task, result, (GDestroyNotify)ticker_profile_unref, error);
}

static TickerProfile *
local_fetch_profile_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
local_search_async(
	TickerProvider      *provider,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerLocalProvider *self;
	GError *error;
	GTask *task;
	gpointer result;

	self = TICKER_LOCAL_PROVIDER(provider);
	task = new_task(provider, local_search_async, cancellable, callback, user_data);
	if (task == NULL)
		return;
	if (TICKER_LOCAL_PROVIDER_GET_CLASS(self)->search == NULL) {
		unsupported(task, "search");
		return;
	}
	error = NULL;
	result = TICKER_LOCAL_PROVIDER_GET_CLASS(self)->search(self, query, limit, &error);
	return_pointer(task, result, (GDestroyNotify)g_ptr_array_unref, error);
}

static GPtrArray *
local_search_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	(void)provider;
	return g_task_propagate_pointer(G_TASK(result), error);
}

/*
 * ticker_local_provider_iface_init:
 * Every method is installed; each checks its lookup exists and reports
 * %TICKER_ERROR_UNSUPPORTED when the subclass has none, matching the
 * capabilities local_get_capabilities() derives from the same lookups.
 */
static gboolean
local_is_synthetic(
	TickerProvider *provider
){
	TickerLocalProviderClass *klass = TICKER_LOCAL_PROVIDER_GET_CLASS(provider);

	return klass->is_synthetic != NULL && klass->is_synthetic(TICKER_LOCAL_PROVIDER(provider));
}

static void
ticker_local_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = local_get_name;
	iface->get_label = local_get_label;
	iface->get_capabilities = local_get_capabilities;
	iface->is_synthetic = local_is_synthetic;
	iface->fetch_quotes_async = local_fetch_quotes_async;
	iface->fetch_quotes_finish = local_fetch_quotes_finish;
	iface->fetch_history_async = local_fetch_history_async;
	iface->fetch_history_finish = local_fetch_history_finish;
	iface->fetch_dividends_async = local_fetch_dividends_async;
	iface->fetch_dividends_finish = local_fetch_dividends_finish;
	iface->fetch_splits_async = local_fetch_splits_async;
	iface->fetch_splits_finish = local_fetch_splits_finish;
	iface->fetch_fundamentals_async = local_fetch_fundamentals_async;
	iface->fetch_fundamentals_finish = local_fetch_fundamentals_finish;
	iface->fetch_metric_async = local_fetch_metric_async;
	iface->fetch_metric_finish = local_fetch_metric_finish;
	iface->fetch_profile_async = local_fetch_profile_async;
	iface->fetch_profile_finish = local_fetch_profile_finish;
	iface->search_async = local_search_async;
	iface->search_finish = local_search_finish;
}
