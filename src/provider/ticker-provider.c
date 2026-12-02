/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-provider.c - the provider interface and its wrappers.
 *
 * Each wrapper checks the implementation has the operation. A missing one
 * is reported through a GTask tagged with the wrapper itself, and the
 * matching finish wrapper recognises that tag and propagates the error
 * without calling into the implementation. An absent method therefore
 * always fails; it never reports success with an empty result.
 */

#include "ticker.h"

G_DEFINE_FLAGS_TYPE(TickerProviderCapability, ticker_provider_capability,
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_NONE, "none"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_QUOTE, "quote"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_HISTORY, "history"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_DIVIDENDS, "dividends"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_SPLITS, "splits"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS, "fundamentals"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_METRICS, "metrics"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_PROFILE, "profile"),
	G_DEFINE_ENUM_VALUE(TICKER_PROVIDER_CAPABILITY_SEARCH, "search"))

G_DEFINE_INTERFACE(TickerProvider, ticker_provider, G_TYPE_OBJECT)

static void
ticker_provider_default_init(
	TickerProviderInterface *iface
){
	(void)iface;
}

/*
 * report_unsupported:
 * Completes a request the implementation cannot serve.
 */
static void
report_unsupported(
	TickerProvider      *self,
	gpointer             source_tag,
	const gchar         *what,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_task_report_new_error(self, callback, user_data, source_tag,
		TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
		"the %s provider does not supply %s", ticker_provider_get_name(self), what);
}

/**
 * ticker_provider_get_name:
 * @self: a provider
 *
 * Returns: (transfer none): the provider's stable identifier
 */
const gchar *
ticker_provider_get_name(
	TickerProvider *self
){
	TickerProviderInterface *iface;

	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	g_return_val_if_fail(iface->get_name != NULL, G_OBJECT_TYPE_NAME(self));
	return iface->get_name(self);
}

/**
 * ticker_provider_get_label:
 * @self: a provider
 *
 * Returns: (transfer none): a human-readable name
 */
const gchar *
ticker_provider_get_label(
	TickerProvider *self
){
	TickerProviderInterface *iface;

	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->get_label == NULL)
		return ticker_provider_get_name(self);
	return iface->get_label(self);
}

/**
 * ticker_provider_get_capabilities:
 * @self: a provider
 *
 * Returns: what the provider can fetch
 */
TickerProviderCapability
ticker_provider_get_capabilities(
	TickerProvider *self
){
	TickerProviderInterface *iface;

	g_return_val_if_fail(TICKER_IS_PROVIDER(self), TICKER_PROVIDER_CAPABILITY_NONE);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->get_capabilities == NULL)
		return TICKER_PROVIDER_CAPABILITY_NONE;
	return iface->get_capabilities(self);
}

/**
 * ticker_provider_is_synthetic:
 * @self: a provider
 *
 * Returns: whether the provider makes its data up (the demo market); its
 *   records are never merged with a real provider's
 */
gboolean
ticker_provider_is_synthetic(
	TickerProvider *self
){
	TickerProviderInterface *iface;

	g_return_val_if_fail(TICKER_IS_PROVIDER(self), FALSE);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	return iface->is_synthetic != NULL && iface->is_synthetic(self);
}

/**
 * ticker_provider_has_capability:
 * @self: a provider
 * @capability: one or more capabilities
 *
 * Returns: %TRUE when the provider has every capability in @capability
 */
gboolean
ticker_provider_has_capability(
	TickerProvider           *self,
	TickerProviderCapability  capability
){
	return (ticker_provider_get_capabilities(self) & capability) == capability;
}

/**
 * ticker_provider_fetch_quotes_async:
 * @self: a provider
 * @symbols: (array zero-terminated=1): the symbols
 * @cancellable: (nullable): a cancellable
 * @callback: called when the quotes are fetched
 * @user_data: data for @callback
 *
 * Fetches the latest quote of each symbol. A symbol the provider does not
 * know is left out of the result rather than failing the whole request.
 */
void
ticker_provider_fetch_quotes_async(
	TickerProvider      *self,
	const gchar * const *symbols,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbols != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_quotes_async == NULL || iface->fetch_quotes_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_quotes_async, "quotes", callback, user_data);
		return;
	}
	iface->fetch_quotes_async(self, symbols, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_quotes_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerQuote) (nullable): the quotes
 */
GPtrArray *
ticker_provider_fetch_quotes_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_quotes_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_quotes_finish(self, result, error);
}

/**
 * ticker_provider_fetch_history_async:
 * @self: a provider
 * @symbol: the symbol
 * @from: the first day wanted, or %TICKER_DAY_NONE for as far back as there is
 * @to: the last day wanted, or %TICKER_DAY_NONE for today
 * @cancellable: (nullable): a cancellable
 * @callback: called when the history is fetched
 * @user_data: data for @callback
 *
 * Fetches daily bars.
 */
void
ticker_provider_fetch_history_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_history_async == NULL || iface->fetch_history_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_history_async, "price history",
			callback, user_data);
		return;
	}
	iface->fetch_history_async(self, symbol, from, to, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_history_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the bars
 */
TickerBarSeries *
ticker_provider_fetch_history_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_history_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_history_finish(self, result, error);
}

/**
 * ticker_provider_fetch_dividends_async:
 * @self: a provider
 * @symbol: the symbol
 * @from: the first ex-day wanted, or %TICKER_DAY_NONE for all
 * @to: the last ex-day wanted, or %TICKER_DAY_NONE for all, including
 *   announced future payments
 * @cancellable: (nullable): a cancellable
 * @callback: called when the dividends are fetched
 * @user_data: data for @callback
 *
 * Fetches the dividend payment history: every distribution with its
 * amount and whichever of its four days the provider reports.
 */
void
ticker_provider_fetch_dividends_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_dividends_async == NULL || iface->fetch_dividends_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_dividends_async, "dividends",
			callback, user_data);
		return;
	}
	iface->fetch_dividends_async(self, symbol, from, to, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_dividends_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerDividend) (nullable):
 *   the dividends in ascending ex-day order
 */
GPtrArray *
ticker_provider_fetch_dividends_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_dividends_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_dividends_finish(self, result, error);
}

/**
 * ticker_provider_fetch_splits_async:
 * @self: a provider
 * @symbol: the symbol
 * @from: the first day wanted, or %TICKER_DAY_NONE
 * @to: the last day wanted, or %TICKER_DAY_NONE
 * @cancellable: (nullable): a cancellable
 * @callback: called when the splits are fetched
 * @user_data: data for @callback
 *
 * Fetches the split history.
 */
void
ticker_provider_fetch_splits_async(
	TickerProvider      *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_splits_async == NULL || iface->fetch_splits_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_splits_async, "splits",
			callback, user_data);
		return;
	}
	iface->fetch_splits_async(self, symbol, from, to, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_splits_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerSplit) (nullable): the
 *   splits in ascending day order
 */
GPtrArray *
ticker_provider_fetch_splits_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_splits_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_splits_finish(self, result, error);
}

/**
 * ticker_provider_fetch_fundamentals_async:
 * @self: a provider
 * @symbol: the symbol
 * @cancellable: (nullable): a cancellable
 * @callback: called when the snapshot is fetched
 * @user_data: data for @callback
 *
 * Fetches a fundamentals snapshot.
 */
void
ticker_provider_fetch_fundamentals_async(
	TickerProvider      *self,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_fundamentals_async == NULL || iface->fetch_fundamentals_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_fundamentals_async, "fundamentals",
			callback, user_data);
		return;
	}
	iface->fetch_fundamentals_async(self, symbol, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_fundamentals_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the snapshot
 */
TickerFundamentals *
ticker_provider_fetch_fundamentals_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_fundamentals_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_fundamentals_finish(self, result, error);
}

/**
 * ticker_provider_fetch_metric_async:
 * @self: a provider
 * @symbol: the symbol
 * @metric: the metric name, e.g. "eps_diluted" or "revenue"
 * @cancellable: (nullable): a cancellable
 * @callback: called when the history is fetched
 * @user_data: data for @callback
 *
 * Fetches the reported history of one metric.
 */
void
ticker_provider_fetch_metric_async(
	TickerProvider      *self,
	const gchar         *symbol,
	const gchar         *metric,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL && metric != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_metric_async == NULL || iface->fetch_metric_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_metric_async, "metric histories",
			callback, user_data);
		return;
	}
	iface->fetch_metric_async(self, symbol, metric, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_metric_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the history
 */
TickerMetricSeries *
ticker_provider_fetch_metric_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_metric_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_metric_finish(self, result, error);
}

/**
 * ticker_provider_fetch_profile_async:
 * @self: a provider
 * @symbol: the symbol
 * @cancellable: (nullable): a cancellable
 * @callback: called when the profile is fetched
 * @user_data: data for @callback
 *
 * Fetches who issues @symbol.
 */
void
ticker_provider_fetch_profile_async(
	TickerProvider      *self,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(symbol != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->fetch_profile_async == NULL || iface->fetch_profile_finish == NULL) {
		report_unsupported(self, ticker_provider_fetch_profile_async, "profiles",
			callback, user_data);
		return;
	}
	iface->fetch_profile_async(self, symbol, cancellable, callback, user_data);
}

/**
 * ticker_provider_fetch_profile_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the profile
 */
TickerProfile *
ticker_provider_fetch_profile_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_fetch_profile_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->fetch_profile_finish(self, result, error);
}

/**
 * ticker_provider_search_async:
 * @self: a provider
 * @query: text to look for in symbols and names
 * @limit: the most hits wanted
 * @cancellable: (nullable): a cancellable
 * @callback: called when the search is done
 * @user_data: data for @callback
 *
 * Searches symbols and names.
 */
void
ticker_provider_search_async(
	TickerProvider      *self,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerProviderInterface *iface;

	g_return_if_fail(TICKER_IS_PROVIDER(self));
	g_return_if_fail(query != NULL);

	iface = TICKER_PROVIDER_GET_IFACE(self);
	if (iface->search_async == NULL || iface->search_finish == NULL) {
		report_unsupported(self, ticker_provider_search_async, "search", callback, user_data);
		return;
	}
	iface->search_async(self, query, limit, cancellable, callback, user_data);
}

/**
 * ticker_provider_search_finish:
 * @self: a provider
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerSearchHit) (nullable):
 *   the hits, best first
 */
GPtrArray *
ticker_provider_search_finish(
	TickerProvider  *self,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_PROVIDER(self), NULL);

	if (g_async_result_is_tagged(result, ticker_provider_search_async))
		return g_task_propagate_pointer(G_TASK(result), error);
	return TICKER_PROVIDER_GET_IFACE(self)->search_finish(self, result, error);
}
