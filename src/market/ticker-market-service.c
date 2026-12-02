/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market-service.c - routing, caching and fallback for market data.
 *
 * One engine serves every single-symbol request. A Job carries the
 * request; a CapabilityOps table says, per capability, how to start and
 * finish a provider fetch, how to save the result and how to load the
 * answer from the store. The engine:
 *
 *   1. answers from the store when the fetch log says the cached data is
 *      within its time-to-live (or the policy is OFFLINE);
 *   2. otherwise asks each configured provider in turn, moving on when one
 *      cannot help (unsupported, not found, rate limited, unreachable,
 *      refused credentials) and stopping on cancellation or anything else;
 *   3. saves the first success, notes the fetch, emits ::updated and
 *      answers from the store, so every answer has the same shape whether
 *      it came from the cache or a provider;
 *   4. when every provider failed, answers from older cached data if any,
 *      and otherwise reports what each provider said.
 *
 * Price history is fetched incrementally: with bars cached, only the last
 * week before the newest cached bar onward is requested.
 *
 * Dividends are merged rather than taken from the first provider: the
 * first real provider's history is completed by every later one able to
 * serve dividends (the dates it lacks, payments it misses), and where two
 * disagree on an amount by more than 0.5% the merge keeps the first and
 * notes the disagreement (ticker_market_service_get_dividend_notes()). A
 * synthetic provider (the demo market) is never merged with real data:
 * when it answers first, its history stands alone.
 *
 * Fundamentals no provider supplies (the keyless ones have none) and none
 * cached are worked out from the quote, a year of prices, reported EPS
 * and shares, and the dividend record (ticker-derived-fundamentals.c);
 * they are cached as from the provider "derived".
 */

#include <string.h>

#include "ticker.h"
#include "ticker-derived-private.h"

G_DEFINE_ENUM_TYPE(TickerFetchPolicy, ticker_fetch_policy,
	G_DEFINE_ENUM_VALUE(TICKER_FETCH_CACHED, "cached"),
	G_DEFINE_ENUM_VALUE(TICKER_FETCH_REFRESH, "refresh"),
	G_DEFINE_ENUM_VALUE(TICKER_FETCH_OFFLINE, "offline"))

struct _TickerMarketService
{
	GObject parent_instance;

	TickerStore  *store;
	TickerConfig *config;
	GPtrArray    *providers;   /* TickerProvider, in registration order */
	GHashTable   *inflight;    /* "capability:log_key" -> GPtrArray of waiting GTasks */
};

G_DEFINE_FINAL_TYPE(TickerMarketService, ticker_market_service, G_TYPE_OBJECT)

enum
{
	SIGNAL_UPDATED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* ---------------------------------------------------------------------------
 * Jobs and capability operations
 * ------------------------------------------------------------------------- */

typedef struct _Job Job;
typedef struct _CapabilityOps CapabilityOps;

struct _CapabilityOps
{
	TickerProviderCapability capability;
	const gchar             *what;

	void
	(*start)(
		TickerProvider      *provider,
		Job                 *job,
		GCancellable        *cancellable,
		GAsyncReadyCallback  callback,
		gpointer             user_data
	);

	gpointer
	(*finish)(
		TickerProvider  *provider,
		GAsyncResult    *result,
		GError         **error
	);

	gboolean
	(*save)(
		TickerStore  *store,
		Job          *job,
		gpointer      data,
		GError      **error
	);

	gpointer
	(*load)(
		TickerStore  *store,
		Job          *job,
		GError      **error
	);

	GDestroyNotify free;
};

struct _Job
{
	TickerMarketService *self;
	const CapabilityOps *ops;
	gchar               *symbol;
	gchar               *metric;
	gchar               *log_key;      /* the fetch-log key: symbol, or symbol#metric */
	TickerDay            from;
	TickerDay            to;
	TickerDay            fetch_from;   /* history: where an incremental fetch starts */
	TickerFetchPolicy    policy;
	GStrv                order;
	guint                next;
	GString             *failures;
	gint                 failure_code;
	TickerProvider      *current;
	GPtrArray           *merged;       /* dividends: the history being merged */
	GPtrArray           *notes;        /* dividends: the disagreements found */
	GString             *merged_from;  /* dividends: "yahoo+fmp" */
	gboolean             derived;      /* fundamentals: derivation tried */
};

static void
job_free(
	gpointer data
){
	Job *job;

	job = data;
	g_object_unref(job->self);
	g_free(job->symbol);
	g_free(job->metric);
	g_free(job->log_key);
	g_strfreev(job->order);
	g_string_free(job->failures, TRUE);
	g_clear_object(&job->current);
	g_clear_pointer(&job->merged, g_ptr_array_unref);
	g_clear_pointer(&job->notes, g_ptr_array_unref);
	if (job->merged_from != NULL)
		g_string_free(job->merged_from, TRUE);
	g_free(job);
}

/* --- quote --- */

static void
quote_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	const gchar *symbols[2];

	symbols[0] = job->symbol;
	symbols[1] = NULL;
	ticker_provider_fetch_quotes_async(provider, symbols, cancellable, callback, user_data);
}

static gpointer
quote_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	g_autoptr(GPtrArray) quotes = NULL;

	quotes = ticker_provider_fetch_quotes_finish(provider, result, error);
	if (quotes == NULL)
		return NULL;
	if (quotes->len == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s does not know the symbol",
			ticker_provider_get_name(provider));
		return NULL;
	}
	return ticker_quote_ref(g_ptr_array_index(quotes, 0));
}

static gboolean
quote_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_quote(store, data, error);
}

static gpointer
quote_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_quote(store, job->symbol, error);
}

/* --- history --- */

static void
history_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_provider_fetch_history_async(provider, job->symbol, job->fetch_from, TICKER_DAY_NONE,
		cancellable, callback, user_data);
}

static gpointer
history_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_history_finish(provider, result, error);
}

static gboolean
history_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_bars(store, data, error);
}

static gpointer
history_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_bars(store, job->symbol, job->from, job->to, error);
}

/* --- dividends --- */

static void
dividends_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	/* the whole history: a provider may restate an old payment */
	ticker_provider_fetch_dividends_async(provider, job->symbol, TICKER_DAY_NONE, TICKER_DAY_NONE,
		cancellable, callback, user_data);
}

static gpointer
dividends_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_dividends_finish(provider, result, error);
}

static gboolean
dividends_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	/* a provider sends the whole history: it replaces what was stored,
	 * with spin-offs and other outliers it calls regular marked special */
	ticker_dividends_mark_specials(data);
	return ticker_store_replace_dividends(store, job->symbol, data, error);
}

static gpointer
dividends_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	g_autoptr(GPtrArray) all = NULL;
	GPtrArray *window;
	guint i;

	/* the whole history, so a payment is judged against its neighbours
	 * even at the window's edge (and a history cached before the marking
	 * existed is marked too), then the window asked for */
	all = ticker_store_get_dividends(store, job->symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, error);
	if (all == NULL)
		return NULL;
	ticker_dividends_mark_specials(all);
	window = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; i < all->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(all, i);

		if ((job->from == TICKER_DAY_NONE || dividend->ex_day >= job->from) &&
		    (job->to == TICKER_DAY_NONE || dividend->ex_day <= job->to))
			g_ptr_array_add(window, ticker_dividend_ref(dividend));
	}
	return window;
}

/* --- splits --- */

static void
splits_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_provider_fetch_splits_async(provider, job->symbol, TICKER_DAY_NONE, TICKER_DAY_NONE,
		cancellable, callback, user_data);
}

static gpointer
splits_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_splits_finish(provider, result, error);
}

static gboolean
splits_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_splits(store, data, error);
}

static gpointer
splits_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_splits(store, job->symbol, error);
}

/* --- fundamentals --- */

static void
fundamentals_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_provider_fetch_fundamentals_async(provider, job->symbol, cancellable, callback, user_data);
}

static gpointer
fundamentals_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_fundamentals_finish(provider, result, error);
}

static gboolean
fundamentals_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_fundamentals(store, data, error);
}

static gpointer
fundamentals_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_fundamentals(store, job->symbol, error);
}

/* --- metric histories --- */

static void
metric_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_provider_fetch_metric_async(provider, job->symbol, job->metric, cancellable,
		callback, user_data);
}

static gpointer
metric_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_metric_finish(provider, result, error);
}

static gboolean
metric_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_metric_series(store, data, error);
}

static gpointer
metric_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_metric_series(store, job->symbol, job->metric, error);
}

/* --- profiles --- */

static void
profile_start(
	TickerProvider      *provider,
	Job                 *job,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	ticker_provider_fetch_profile_async(provider, job->symbol, cancellable, callback, user_data);
}

static gpointer
profile_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return ticker_provider_fetch_profile_finish(provider, result, error);
}

static gboolean
profile_save(
	TickerStore  *store,
	Job          *job,
	gpointer      data,
	GError      **error
){
	(void)job;
	return ticker_store_put_profile(store, data, error);
}

static gpointer
profile_load(
	TickerStore  *store,
	Job          *job,
	GError      **error
){
	return ticker_store_get_profile(store, job->symbol, error);
}

static const CapabilityOps quote_ops = {
	TICKER_PROVIDER_CAPABILITY_QUOTE, "a quote",
	quote_start, quote_finish, quote_save, quote_load, (GDestroyNotify)ticker_quote_unref
};
static const CapabilityOps history_ops = {
	TICKER_PROVIDER_CAPABILITY_HISTORY, "price history",
	history_start, history_finish, history_save, history_load, (GDestroyNotify)ticker_bar_series_unref
};
static const CapabilityOps dividends_ops = {
	TICKER_PROVIDER_CAPABILITY_DIVIDENDS, "dividends",
	dividends_start, dividends_finish, dividends_save, dividends_load, (GDestroyNotify)g_ptr_array_unref
};
static const CapabilityOps splits_ops = {
	TICKER_PROVIDER_CAPABILITY_SPLITS, "splits",
	splits_start, splits_finish, splits_save, splits_load, (GDestroyNotify)g_ptr_array_unref
};
static const CapabilityOps fundamentals_ops = {
	TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS, "fundamentals",
	fundamentals_start, fundamentals_finish, fundamentals_save, fundamentals_load,
	(GDestroyNotify)ticker_fundamentals_unref
};
static const CapabilityOps metric_ops = {
	TICKER_PROVIDER_CAPABILITY_METRICS, "a metric history",
	metric_start, metric_finish, metric_save, metric_load, (GDestroyNotify)ticker_metric_series_unref
};
static const CapabilityOps profile_ops = {
	TICKER_PROVIDER_CAPABILITY_PROFILE, "a profile",
	profile_start, profile_finish, profile_save, profile_load, (GDestroyNotify)ticker_profile_unref
};

/* ---------------------------------------------------------------------------
 * The engine
 * ------------------------------------------------------------------------- */

static void try_next_provider(GTask *task);

/* whether the next provider may succeed where this one failed */
static gboolean
should_fall_through(
	const GError *error
){
	if (error->domain != TICKER_ERROR)
		return ticker_error_is_retryable(error);
	switch (error->code) {
	case TICKER_ERROR_UNSUPPORTED:
	case TICKER_ERROR_NOT_FOUND:
	case TICKER_ERROR_RATE_LIMITED:
	case TICKER_ERROR_NETWORK:
	case TICKER_ERROR_AUTH:
	case TICKER_ERROR_PARSE:
		return TRUE;
	default:
		return FALSE;
	}
}

/* records why a provider could not help; the most serious code wins */
static void
note_failure(
	Job          *job,
	const gchar  *provider,
	const GError *error
){
	if (job->failures->len > 0)
		g_string_append(job->failures, "; ");
	g_string_append_printf(job->failures, "%s: %s", provider, error->message);
	if (error->domain == TICKER_ERROR && error->code != TICKER_ERROR_NOT_FOUND &&
	    error->code != TICKER_ERROR_UNSUPPORTED)
		job->failure_code = error->code;
}

/* answers from the store and completes the task */
static void
return_from_store(
	GTask *task
){
	Job *job;
	GError *error;
	gpointer data;

	job = g_task_get_task_data(task);
	error = NULL;
	data = job->ops->load(job->self->store, job, &error);
	if (data == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, data, job->ops->free);
	g_object_unref(task);
}

static void return_exhausted(GTask *task);

/* fundamentals worked out from other data: cached like a provider's */
static void
derived_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	g_autoptr(TickerFundamentals) fundamentals = NULL;
	GError *error = NULL;
	Job *job;

	job = g_task_get_task_data(task);
	job->derived = TRUE;
	fundamentals = ticker_derived_fundamentals_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (fundamentals == NULL) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_task_return_error(task, error);
			g_object_unref(task);
			return;
		}
		note_failure(job, "derived", error);
		g_error_free(error);
		return_exhausted(task);
		return;
	}
	if (!ticker_store_put_fundamentals(job->self->store, fundamentals, &error) ||
	    !ticker_store_note_fetch(job->self->store, job->log_key, job->ops->capability, "derived", &error)) {
		g_warning("cannot cache fundamentals for %s: %s", job->symbol, error->message);
		g_clear_error(&error);
		g_task_return_pointer(task, g_steal_pointer(&fundamentals), (GDestroyNotify)ticker_fundamentals_unref);
		g_object_unref(task);
		return;
	}
	g_signal_emit(job->self, signals[SIGNAL_UPDATED], 0, job->ops->capability, job->symbol);
	return_from_store(task);
}

/* every provider failed: older cached data, derived fundamentals, or the
 * collected failures */
static void
return_exhausted(
	GTask *task
){
	Job *job;

	job = g_task_get_task_data(task);
	if (ticker_store_get_fetch_time(job->self->store, job->log_key, job->ops->capability, NULL) > 0) {
		g_debug("serving cached %s for %s: %s", job->ops->what, job->symbol, job->failures->str);
		return_from_store(task);
		return;
	}
	if (job->ops == &fundamentals_ops && !job->derived) {
		ticker_derived_fundamentals_async(job->self, job->symbol, job->policy, g_task_get_cancellable(task),
			derived_done, task);
		return;
	}
	g_task_return_new_error(task, TICKER_ERROR, job->failure_code,
		"no provider could supply %s for %s (%s)", job->ops->what, job->symbol,
		job->failures->len > 0 ? job->failures->str : "no provider is configured for it");
	g_object_unref(task);
}

/* every provider has been asked: save the merged dividends and answer */
static void
finish_merge(
	GTask *task
){
	Job *job;
	GError *error;

	job = g_task_get_task_data(task);
	error = NULL;
	ticker_dividends_mark_specials(job->merged);
	if (!ticker_store_replace_dividends(job->self->store, job->symbol, job->merged, &error) ||
	    !ticker_store_put_dividend_notes(job->self->store, job->symbol, job->notes, &error) ||
	    !ticker_store_note_fetch(job->self->store, job->log_key, job->ops->capability, job->merged_from->str,
		    &error)) {
		/* the merged history is good even if the cache is not */
		g_warning("cannot cache dividends for %s: %s", job->symbol, error->message);
		g_clear_error(&error);
		g_task_return_pointer(task, g_ptr_array_ref(job->merged), (GDestroyNotify)g_ptr_array_unref);
		g_object_unref(task);
		return;
	}
	g_signal_emit(job->self, signals[SIGNAL_UPDATED], 0, job->ops->capability, job->symbol);
	return_from_store(task);
}

static void
provider_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task;
	Job *job;
	GError *error;
	gpointer data;

	task = user_data;
	job = g_task_get_task_data(task);
	error = NULL;
	data = job->ops->finish(TICKER_PROVIDER(source), result, &error);
	/* merging dividends: a later provider that fails only adds nothing */
	if (data == NULL && job->merged != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		note_failure(job, ticker_provider_get_name(TICKER_PROVIDER(source)), error);
		g_error_free(error);
		try_next_provider(task);
		return;
	}
	if (data != NULL && job->ops == &dividends_ops && !ticker_provider_is_synthetic(TICKER_PROVIDER(source))) {
		const gchar *name = ticker_provider_get_name(TICKER_PROVIDER(source));

		if (job->merged == NULL) {
			job->merged = data;
			job->notes = g_ptr_array_new_with_free_func(g_free);
			job->merged_from = g_string_new(name);
		} else {
			if (ticker_dividends_merge(job->merged, data, name, job->notes) > 0 || ((GPtrArray *)data)->len > 0)
				g_string_append_printf(job->merged_from, "+%s", name);
			g_ptr_array_unref(data);
		}
		try_next_provider(task);
		return;
	}
	if (data == NULL) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) || !should_fall_through(error)) {
			g_task_return_error(task, error);
			g_object_unref(task);
			return;
		}
		note_failure(job, ticker_provider_get_name(TICKER_PROVIDER(source)), error);
		g_error_free(error);
		try_next_provider(task);
		return;
	}

	/* save, note, announce, then answer from the store */
	if (!job->ops->save(job->self->store, job, data, &error) ||
	    !ticker_store_note_fetch(job->self->store, job->log_key, job->ops->capability,
		    ticker_provider_get_name(TICKER_PROVIDER(source)), &error)) {
		/* the data is good even if the cache is not: hand it over */
		g_warning("cannot cache %s for %s: %s", job->ops->what, job->symbol, error->message);
		g_clear_error(&error);
		if (job->ops == &quote_ops || job->ops == &profile_ops || job->ops == &fundamentals_ops ||
		    job->ops == &metric_ops) {
			g_task_return_pointer(task, data, job->ops->free);
			g_object_unref(task);
			return;
		}
	}
	job->ops->free(data);
	g_signal_emit(job->self, signals[SIGNAL_UPDATED], 0, job->ops->capability, job->symbol);
	return_from_store(task);
}

/*
 * try_next_provider:
 * Starts the next configured provider able to serve the capability.
 */
static void
try_next_provider(
	GTask *task
){
	Job *job;

	job = g_task_get_task_data(task);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	while (job->order[job->next] != NULL) {
		const gchar *name;
		TickerProvider *provider;

		name = job->order[job->next++];
		provider = ticker_market_service_get_provider(job->self, name);
		if (provider == NULL) {
			if (job->failures->len > 0)
				g_string_append(job->failures, "; ");
			g_string_append_printf(job->failures, "%s: not available", name);
			continue;
		}
		if (!ticker_provider_has_capability(provider, job->ops->capability))
			continue;
		if (job->merged != NULL && ticker_provider_is_synthetic(provider))
			continue;
		g_set_object(&job->current, provider);
		job->ops->start(provider, job, g_task_get_cancellable(task), provider_done, task);
		return;
	}
	if (job->merged != NULL) {
		finish_merge(task);
		return;
	}
	return_exhausted(task);
}

/* ---------------------------------------------------------------------------
 * One fetch at a time per piece of data
 *
 * A dashboard asks for the same data many times at once: every card of the
 * Instrument dashboard wants the symbol's quote, history or dividends. The
 * first request for a (capability, symbol[#metric]) goes to the providers;
 * the same request arriving while it runs waits for it and is answered from
 * the store, so a provider's rate limit is spent once, not once per card.
 * ------------------------------------------------------------------------- */

static void start_fetch(GTask *task);

static gchar *
inflight_key(
	Job *job
){
	return g_strdup_printf("%d:%s", (gint)job->ops->capability, job->log_key);
}

/* a waiting request, once the fetch it waited on is over */
static void
answer_waiter(
	GTask       *waiter,
	gboolean     succeeded,
	gboolean     cancelled,
	gint         failure_code,
	const gchar *failures
){
	Job *job;

	if (g_task_return_error_if_cancelled(waiter)) {
		g_object_unref(waiter);
		return;
	}
	job = g_task_get_task_data(waiter);
	/* the fetch was called off (its card moved on): this one fetches itself */
	if (cancelled) {
		start_fetch(waiter);
		return;
	}
	/* fresh data, or (the providers failing) whatever is cached */
	if (succeeded || ticker_store_get_fetch_time(job->self->store, job->log_key, job->ops->capability, NULL) > 0) {
		return_from_store(waiter);
		return;
	}
	g_task_return_new_error(waiter, TICKER_ERROR, failure_code,
		"no provider could supply %s for %s (%s)", job->ops->what, job->symbol,
		failures != NULL && *failures != '\0' ? failures : "no provider is configured for it");
	g_object_unref(waiter);
}

/* the fetch a key led is over: its waiters are answered */
static void
on_leader_completed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	GTask *leader = G_TASK(object);
	const gchar *key = user_data;
	Job *job = g_task_get_task_data(leader);
	g_autoptr(GPtrArray) waiters = NULL;
	g_autofree gchar *failures = NULL;
	gpointer stolen_key = NULL;
	gpointer stolen = NULL;
	gboolean succeeded;
	gboolean cancelled;
	gint failure_code;
	guint i;

	(void)pspec;
	if (!g_task_get_completed(leader) || job->self->inflight == NULL ||
	    !g_hash_table_steal_extended(job->self->inflight, key, &stolen_key, &stolen))
		return;
	g_free(stolen_key);
	waiters = stolen;
	succeeded = !g_task_had_error(leader);
	cancelled = g_task_get_cancellable(leader) != NULL && g_cancellable_is_cancelled(g_task_get_cancellable(leader));
	failure_code = job->failure_code;
	failures = g_strdup(job->failures->str);
	/* each waiter owns its own reference: answering it drops that */
	for (i = 0; i < waiters->len; i++)
		answer_waiter(g_ptr_array_index(waiters, i), succeeded, cancelled, failure_code, failures);
}

/* goes to the providers, or waits for the same fetch already under way */
static void
start_fetch(
	GTask *task
){
	Job *job = g_task_get_task_data(task);
	g_autofree gchar *key = inflight_key(job);
	GPtrArray *waiters;

	waiters = g_hash_table_lookup(job->self->inflight, key);
	if (waiters != NULL) {
		g_debug("waiting for the %s of %s already being fetched", job->ops->what, job->log_key);
		g_ptr_array_add(waiters, task);
		return;
	}
	g_hash_table_insert(job->self->inflight, g_strdup(key), g_ptr_array_new());
	g_signal_connect_data(task, "notify::completed", G_CALLBACK(on_leader_completed), g_steal_pointer(&key),
		(GClosureNotify)(void (*)(void))g_free, 0);
	try_next_provider(task);
}

/*
 * run_job:
 * The entry point of the engine for one request.
 */
static void
run_job(
	TickerMarketService *self,
	Job                 *job,
	gpointer             source_tag,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	gint64 fetched;
	gint64 ttl;

	job->self = g_object_ref(self);
	job->failures = g_string_new(NULL);
	job->failure_code = TICKER_ERROR_NOT_FOUND;
	if (job->log_key == NULL)
		job->log_key = g_strdup(job->symbol);
	job->order = ticker_config_get_provider_order(self->config, job->ops->capability);

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, source_tag);
	g_task_set_task_data(task, job, job_free);

	if (!ticker_symbol_is_valid(job->symbol)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a valid symbol", job->symbol != NULL ? job->symbol : "");
		g_object_unref(task);
		return;
	}

	fetched = ticker_store_get_fetch_time(self->store, job->log_key, job->ops->capability, NULL);
	ttl = ticker_config_get_cache_ttl(self->config, job->ops->capability);
	if (job->policy == TICKER_FETCH_OFFLINE) {
		if (fetched > 0) {
			return_from_store(task);
		} else {
			g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
				"nothing cached: %s for %s has never been fetched", job->ops->what, job->symbol);
			g_object_unref(task);
		}
		return;
	}
	if (job->policy == TICKER_FETCH_CACHED && fetched > 0 &&
	    g_get_real_time() - fetched < ttl * G_USEC_PER_SEC) {
		return_from_store(task);
		return;
	}

	/* history is fetched incrementally once some is cached */
	job->fetch_from = TICKER_DAY_NONE;
	if (job->ops == &history_ops && fetched > 0) {
		g_autoptr(TickerBarSeries) cached = NULL;
		guint n;

		cached = ticker_store_get_bars(self->store, job->symbol, TICKER_DAY_NONE, TICKER_DAY_NONE, NULL);
		n = cached != NULL ? ticker_bar_series_get_n_bars(cached) : 0;
		if (n > 0)
			job->fetch_from = ticker_bar_series_get_bar(cached, n - 1)->day - 7;
	}
	start_fetch(task);
}

/* a job for one symbol; the symbol is normalised */
static Job *
job_new(
	const CapabilityOps *ops,
	const gchar         *symbol,
	TickerFetchPolicy    policy
){
	Job *job;

	job = g_new0(Job, 1);
	job->ops = ops;
	job->symbol = ticker_symbol_normalize(symbol);
	job->policy = policy;
	job->from = TICKER_DAY_NONE;
	job->to = TICKER_DAY_NONE;
	return job;
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_market_service_dispose(
	GObject *object
){
	TickerMarketService *self;

	self = TICKER_MARKET_SERVICE(object);
	g_clear_object(&self->store);
	g_clear_object(&self->config);
	g_clear_pointer(&self->providers, g_ptr_array_unref);
	g_clear_pointer(&self->inflight, g_hash_table_unref);

	G_OBJECT_CLASS(ticker_market_service_parent_class)->dispose(object);
}

static void
ticker_market_service_class_init(
	TickerMarketServiceClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_market_service_dispose;

	/**
	 * TickerMarketService::updated:
	 * @self: the service
	 * @capability: what was fetched
	 * @symbol: for which symbol
	 *
	 * Emitted after fresh data from a provider was saved: views showing
	 * @symbol can refresh. Not emitted for answers from the cache.
	 */
	signals[SIGNAL_UPDATED] = g_signal_new("updated", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 2,
		TICKER_TYPE_PROVIDER_CAPABILITY, G_TYPE_STRING);
}

static void
ticker_market_service_init(
	TickerMarketService *self
){
	self->providers = g_ptr_array_new_with_free_func(g_object_unref);
	self->inflight = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
}

/**
 * ticker_market_service_new:
 * @store: the cache
 * @config: provider order and cache lifetimes
 *
 * A service with no providers; add them with
 * ticker_market_service_add_provider().
 *
 * Returns: (transfer full): the service
 */
TickerMarketService *
ticker_market_service_new(
	TickerStore  *store,
	TickerConfig *config
){
	TickerMarketService *self;

	g_return_val_if_fail(TICKER_IS_STORE(store), NULL);
	g_return_val_if_fail(TICKER_IS_CONFIG(config), NULL);

	self = g_object_new(TICKER_TYPE_MARKET_SERVICE, NULL);
	self->store = g_object_ref(store);
	self->config = g_object_ref(config);
	return self;
}

/**
 * ticker_market_service_add_provider:
 * @self: a service
 * @provider: a provider; one with the same name replaces it
 *
 * Makes a provider available. Whether it is asked, and when, is the
 * configured provider order.
 */
void
ticker_market_service_add_provider(
	TickerMarketService *self,
	TickerProvider      *provider
){
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));
	g_return_if_fail(TICKER_IS_PROVIDER(provider));

	for (i = 0; i < self->providers->len; i++) {
		if (g_strcmp0(ticker_provider_get_name(g_ptr_array_index(self->providers, i)),
				ticker_provider_get_name(provider)) == 0) {
			g_ptr_array_remove_index(self->providers, i);
			break;
		}
	}
	g_ptr_array_add(self->providers, g_object_ref(provider));
}

/**
 * ticker_market_service_get_provider:
 * @self: a service
 * @name: a provider name
 *
 * Returns: (transfer none) (nullable): the provider
 */
TickerProvider *
ticker_market_service_get_provider(
	TickerMarketService *self,
	const gchar         *name
){
	guint i;

	g_return_val_if_fail(TICKER_IS_MARKET_SERVICE(self), NULL);

	for (i = 0; i < self->providers->len; i++)
		if (g_strcmp0(ticker_provider_get_name(g_ptr_array_index(self->providers, i)), name) == 0)
			return g_ptr_array_index(self->providers, i);
	return NULL;
}

/**
 * ticker_market_service_list_providers:
 * @self: a service
 *
 * Returns: (transfer container) (element-type TickerProvider): the providers
 */
GPtrArray *
ticker_market_service_list_providers(
	TickerMarketService *self
){
	GPtrArray *copy;
	guint i;

	g_return_val_if_fail(TICKER_IS_MARKET_SERVICE(self), NULL);

	copy = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < self->providers->len; i++)
		g_ptr_array_add(copy, g_object_ref(g_ptr_array_index(self->providers, i)));
	return copy;
}

/**
 * ticker_market_service_get_store:
 * @self: a service
 *
 * Returns: (transfer none): the cache
 */
TickerStore *
ticker_market_service_get_store(
	TickerMarketService *self
){
	g_return_val_if_fail(TICKER_IS_MARKET_SERVICE(self), NULL);

	return self->store;
}

/* ---------------------------------------------------------------------------
 * Quotes: one engine job per symbol, gathered
 * ------------------------------------------------------------------------- */

typedef struct
{
	GPtrArray  *quotes;     /* one slot per requested symbol, NULL until known */
	GPtrArray  *failures;   /* messages */
	guint       pending;
} QuotesGather;

static void
quotes_gather_free(
	gpointer data
){
	QuotesGather *gather;

	gather = data;
	g_ptr_array_unref(gather->quotes);
	g_ptr_array_unref(gather->failures);
	g_free(gather);
}

typedef struct
{
	GTask *gather_task;
	guint  index;
} QuoteSlot;

static void
quotes_complete(
	GTask *task
){
	QuotesGather *gather;
	GPtrArray *quotes;
	guint i;

	gather = g_task_get_task_data(task);
	quotes = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_quote_unref);
	for (i = 0; i < gather->quotes->len; i++)
		if (g_ptr_array_index(gather->quotes, i) != NULL)
			g_ptr_array_add(quotes, ticker_quote_ref(g_ptr_array_index(gather->quotes, i)));
	g_task_return_pointer(task, quotes, (GDestroyNotify)g_ptr_array_unref);
}

static void
quote_slot_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	QuoteSlot *slot;
	QuotesGather *gather;
	GError *error;
	TickerQuote *quote;

	slot = user_data;
	gather = g_task_get_task_data(slot->gather_task);
	error = NULL;
	quote = g_task_propagate_pointer(G_TASK(result), &error);
	(void)source;
	if (quote != NULL)
		g_ptr_array_index(gather->quotes, slot->index) = quote;
	else {
		g_ptr_array_add(gather->failures, g_strdup(error->message));
		g_error_free(error);
	}
	if (--gather->pending == 0)
		quotes_complete(slot->gather_task);
	g_object_unref(slot->gather_task);
	g_free(slot);
}

/**
 * ticker_market_service_quotes_async:
 * @self: a service
 * @symbols: (array zero-terminated=1): the symbols
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when every quote is resolved
 * @user_data: data for @callback
 *
 * Gets the latest quote of each symbol. One symbol's failure does not fail
 * the others: it is left out and reported in the finish call's failures.
 */
void
ticker_market_service_quotes_async(
	TickerMarketService  *self,
	const gchar * const  *symbols,
	TickerFetchPolicy     policy,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
){
	QuotesGather *gather;
	GTask *task;
	guint n;
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));
	g_return_if_fail(symbols != NULL);

	n = g_strv_length((gchar **)symbols);
	gather = g_new0(QuotesGather, 1);
	gather->quotes = g_ptr_array_new_full(n, (GDestroyNotify)ticker_quote_unref);
	g_ptr_array_set_size(gather->quotes, n);
	gather->failures = g_ptr_array_new_with_free_func(g_free);
	gather->pending = n;

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_market_service_quotes_async);
	g_task_set_task_data(task, gather, quotes_gather_free);
	if (n == 0) {
		quotes_complete(task);
		g_object_unref(task);
		return;
	}
	for (i = 0; i < n; i++) {
		QuoteSlot *slot;

		slot = g_new0(QuoteSlot, 1);
		slot->gather_task = g_object_ref(task);
		slot->index = i;
		run_job(self, job_new(&quote_ops, symbols[i], policy), ticker_market_service_quotes_async,
			cancellable, quote_slot_done, slot);
	}
	g_object_unref(task);
}

/**
 * ticker_market_service_quotes_finish:
 * @self: a service
 * @result: the result
 * @failures: (out) (optional) (transfer full) (nullable): why some symbols
 *   have no quote, one message each; %NULL when every symbol has one
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerQuote) (nullable): the
 *   quotes found, in request order
 */
GPtrArray *
ticker_market_service_quotes_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
){
	QuotesGather *gather;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	gather = g_task_get_task_data(G_TASK(result));
	if (failures != NULL) {
		*failures = NULL;
		if (gather->failures->len > 0) {
			GStrvBuilder *builder;
			guint i;

			builder = g_strv_builder_new();
			for (i = 0; i < gather->failures->len; i++)
				g_strv_builder_add(builder, g_ptr_array_index(gather->failures, i));
			*failures = g_strv_builder_end(builder);
			g_strv_builder_unref(builder);
		}
	}
	return g_task_propagate_pointer(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Single-symbol requests
 * ------------------------------------------------------------------------- */

/**
 * ticker_market_service_history_async:
 * @self: a service
 * @symbol: a symbol
 * @from: the first day wanted, or %TICKER_DAY_NONE
 * @to: the last day wanted, or %TICKER_DAY_NONE
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the history is ready
 * @user_data: data for @callback
 *
 * Gets daily price history.
 */
void
ticker_market_service_history_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	Job *job;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));

	job = job_new(&history_ops, symbol, policy);
	job->from = from;
	job->to = to;
	run_job(self, job, ticker_market_service_history_async, cancellable, callback, user_data);
}

/**
 * ticker_market_service_history_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the bars
 */
TickerBarSeries *
ticker_market_service_history_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_market_service_dividends_async:
 * @self: a service
 * @symbol: a symbol
 * @from: the first ex-day wanted, or %TICKER_DAY_NONE
 * @to: the last ex-day wanted, or %TICKER_DAY_NONE
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the dividends are ready
 * @user_data: data for @callback
 *
 * Gets the dividend payment history.
 */
void
ticker_market_service_dividends_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	Job *job;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));

	job = job_new(&dividends_ops, symbol, policy);
	job->from = from;
	job->to = to;
	run_job(self, job, ticker_market_service_dividends_async, cancellable, callback, user_data);
}

/**
 * ticker_market_service_dividends_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerDividend) (nullable):
 *   the dividends in ex-day order
 */
GPtrArray *
ticker_market_service_dividends_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_market_service_splits_async:
 * @self: a service
 * @symbol: a symbol
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the splits are ready
 * @user_data: data for @callback
 *
 * Gets the split history.
 */
void
ticker_market_service_splits_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));

	run_job(self, job_new(&splits_ops, symbol, policy), ticker_market_service_splits_async,
		cancellable, callback, user_data);
}

/**
 * ticker_market_service_splits_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerSplit) (nullable): the splits
 */
GPtrArray *
ticker_market_service_splits_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_market_service_fundamentals_async:
 * @self: a service
 * @symbol: a symbol
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the snapshot is ready
 * @user_data: data for @callback
 *
 * Gets a fundamentals snapshot.
 */
void
ticker_market_service_fundamentals_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));

	run_job(self, job_new(&fundamentals_ops, symbol, policy),
		ticker_market_service_fundamentals_async, cancellable, callback, user_data);
}

/**
 * ticker_market_service_fundamentals_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the snapshot
 */
TickerFundamentals *
ticker_market_service_fundamentals_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_market_service_metric_async:
 * @self: a service
 * @symbol: a symbol
 * @metric: a metric name ("eps_diluted", "revenue", "dividends_per_share")
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the history is ready
 * @user_data: data for @callback
 *
 * Gets the reported history of one metric.
 */
void
ticker_market_service_metric_async(
	TickerMarketService *self,
	const gchar         *symbol,
	const gchar         *metric,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	Job *job;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));
	g_return_if_fail(metric != NULL);

	job = job_new(&metric_ops, symbol, policy);
	job->metric = g_strdup(metric);
	job->log_key = g_strdup_printf("%s#%s", job->symbol, metric);
	run_job(self, job, ticker_market_service_metric_async, cancellable, callback, user_data);
}

/**
 * ticker_market_service_metric_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the history
 */
TickerMetricSeries *
ticker_market_service_metric_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * ticker_market_service_profile_async:
 * @self: a service
 * @symbol: a symbol
 * @policy: where the data may come from
 * @cancellable: (nullable): a cancellable
 * @callback: called when the profile is ready
 * @user_data: data for @callback
 *
 * Gets who issues a symbol.
 */
void
ticker_market_service_profile_async(
	TickerMarketService *self,
	const gchar         *symbol,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));

	run_job(self, job_new(&profile_ops, symbol, policy), ticker_market_service_profile_async,
		cancellable, callback, user_data);
}

/**
 * ticker_market_service_profile_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the profile
 */
TickerProfile *
ticker_market_service_profile_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Search: every searching provider, merged
 * ------------------------------------------------------------------------- */

typedef struct
{
	GHashTable *best;     /* symbol -> TickerSearchHit with the best score */
	guint       pending;
	guint       limit;
	GString    *failures;
	guint       answered;
} SearchGather;

static void
search_gather_free(
	gpointer data
){
	SearchGather *gather;

	gather = data;
	g_hash_table_unref(gather->best);
	g_string_free(gather->failures, TRUE);
	g_free(gather);
}

static gint
compare_hits(
	gconstpointer a,
	gconstpointer b
){
	const TickerSearchHit *x;
	const TickerSearchHit *y;

	x = *(TickerSearchHit * const *)a;
	y = *(TickerSearchHit * const *)b;
	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;
	return g_strcmp0(x->symbol, y->symbol);
}

static void
search_complete(
	GTask *task
){
	SearchGather *gather;
	GPtrArray *hits;
	GHashTableIter iter;
	gpointer value;

	gather = g_task_get_task_data(task);
	if (gather->answered == 0 && gather->failures->len > 0) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NETWORK, "search failed (%s)",
			gather->failures->str);
		return;
	}
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	g_hash_table_iter_init(&iter, gather->best);
	while (g_hash_table_iter_next(&iter, NULL, &value))
		g_ptr_array_add(hits, ticker_search_hit_ref(value));
	g_ptr_array_sort(hits, compare_hits);
	if (gather->limit > 0 && hits->len > gather->limit)
		g_ptr_array_set_size(hits, gather->limit);
	g_task_return_pointer(task, hits, (GDestroyNotify)g_ptr_array_unref);
}

static void
search_one_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GPtrArray) hits = NULL;
	GTask *task;
	SearchGather *gather;
	GError *error;
	guint i;

	task = user_data;
	gather = g_task_get_task_data(task);
	error = NULL;
	hits = ticker_provider_search_finish(TICKER_PROVIDER(source), result, &error);
	if (hits == NULL) {
		g_string_append_printf(gather->failures, "%s%s: %s", gather->failures->len > 0 ? "; " : "",
			ticker_provider_get_name(TICKER_PROVIDER(source)), error->message);
		g_error_free(error);
	} else {
		gather->answered++;
		for (i = 0; i < hits->len; i++) {
			TickerSearchHit *hit;
			TickerSearchHit *seen;

			hit = g_ptr_array_index(hits, i);
			seen = g_hash_table_lookup(gather->best, hit->symbol);
			if (seen == NULL || seen->score < hit->score)
				g_hash_table_insert(gather->best, g_strdup(hit->symbol), ticker_search_hit_ref(hit));
		}
	}
	if (--gather->pending == 0)
		search_complete(task);
	g_object_unref(task);
}

/**
 * ticker_market_service_search_async:
 * @self: a service
 * @query: text to search for
 * @limit: the most hits wanted, 0 for all
 * @cancellable: (nullable): a cancellable
 * @callback: called when every searching provider answered
 * @user_data: data for @callback
 *
 * Searches every configured provider that can search and merges the hits
 * (a symbol found twice keeps its best score). Searches are never cached.
 */
void
ticker_market_service_search_async(
	TickerMarketService *self,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_auto(GStrv) order = NULL;
	g_autofree gchar *trimmed = NULL;
	SearchGather *gather;
	GTask *task;
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(self));
	g_return_if_fail(query != NULL);

	trimmed = g_strstrip(g_strdup(query));

	gather = g_new0(SearchGather, 1);
	gather->best = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)ticker_search_hit_unref);
	gather->limit = limit;
	gather->failures = g_string_new(NULL);
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_market_service_search_async);
	g_task_set_task_data(task, gather, search_gather_free);

	/* a blank query matches nothing rather than everything */
	order = ticker_config_get_provider_order(self->config, TICKER_PROVIDER_CAPABILITY_SEARCH);
	gather->pending = 1;
	for (i = 0; *trimmed != '\0' && order[i] != NULL; i++) {
		TickerProvider *provider;

		provider = ticker_market_service_get_provider(self, order[i]);
		if (provider == NULL || !ticker_provider_has_capability(provider, TICKER_PROVIDER_CAPABILITY_SEARCH))
			continue;
		gather->pending++;
		ticker_provider_search_async(provider, trimmed, limit, cancellable, search_one_done,
			g_object_ref(task));
	}
	/* the extra count keeps completion after every start */
	if (--gather->pending == 0)
		search_complete(task);
	g_object_unref(task);
}

/**
 * ticker_market_service_search_finish:
 * @self: a service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer container) (element-type TickerSearchHit) (nullable):
 *   the hits, best first
 */
GPtrArray *
ticker_market_service_search_finish(
	TickerMarketService  *self,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
