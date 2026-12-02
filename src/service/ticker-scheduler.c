/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-scheduler.c - periodic refresh and alert checks (see
 * ticker-scheduler.h).
 *
 * Two timers on the main context that was thread-default when the schedule
 * started: one refreshes the quotes of every followed symbol, the other
 * checks the alerts through ticker_context_check_alerts_async() (which
 * announces and notifies). A run that is still going when its timer fires
 * again is not doubled; the tick is skipped. Stopping cancels whatever is
 * in flight.
 */

#include "ticker.h"
#include "../store/ticker-store-private.h"

#define DEFAULT_REFRESH_INTERVAL (15 * 60)
#define DEFAULT_ALERT_INTERVAL   (5 * 60)

struct _TickerScheduler
{
	GObject parent_instance;

	TickerContext *context;
	guint          refresh_interval;
	guint          alert_interval;
	gboolean       notify;

	GMainContext  *main_context;   /* where the timers run, while started */
	GSource       *refresh_source;
	GSource       *alert_source;
	GCancellable  *cancellable;    /* the runs in flight */
	gboolean       refreshing;
	gboolean       checking;
};

G_DEFINE_FINAL_TYPE(TickerScheduler, ticker_scheduler, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_CONTEXT,
	PROP_REFRESH_INTERVAL,
	PROP_ALERT_INTERVAL,
	PROP_NOTIFY,
	N_PROPS
};

static GParamSpec *properties[N_PROPS];

static void restart_timers(TickerScheduler *self);

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_scheduler_dispose(
	GObject *object
){
	TickerScheduler *self = TICKER_SCHEDULER(object);

	ticker_scheduler_stop(self);
	g_clear_object(&self->context);

	G_OBJECT_CLASS(ticker_scheduler_parent_class)->dispose(object);
}

static void
ticker_scheduler_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	TickerScheduler *self = TICKER_SCHEDULER(object);

	switch (prop_id) {
	case PROP_CONTEXT:
		g_value_set_object(value, self->context);
		break;
	case PROP_REFRESH_INTERVAL:
		g_value_set_uint(value, self->refresh_interval);
		break;
	case PROP_ALERT_INTERVAL:
		g_value_set_uint(value, self->alert_interval);
		break;
	case PROP_NOTIFY:
		g_value_set_boolean(value, self->notify);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
ticker_scheduler_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	TickerScheduler *self = TICKER_SCHEDULER(object);

	switch (prop_id) {
	case PROP_CONTEXT:
		self->context = g_value_dup_object(value);
		break;
	case PROP_REFRESH_INTERVAL:
		ticker_scheduler_set_refresh_interval(self, g_value_get_uint(value));
		break;
	case PROP_ALERT_INTERVAL:
		ticker_scheduler_set_alert_interval(self, g_value_get_uint(value));
		break;
	case PROP_NOTIFY:
		ticker_scheduler_set_notify(self, g_value_get_boolean(value));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
ticker_scheduler_class_init(
	TickerSchedulerClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = ticker_scheduler_dispose;
	object_class->get_property = ticker_scheduler_get_property;
	object_class->set_property = ticker_scheduler_set_property;

	/**
	 * TickerScheduler:context:
	 *
	 * The context it refreshes and checks.
	 */
	properties[PROP_CONTEXT] = g_param_spec_object("context", NULL, NULL, TICKER_TYPE_CONTEXT,
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerScheduler:refresh-interval:
	 *
	 * Seconds between refreshes of the followed quotes; 0 never refreshes.
	 */
	properties[PROP_REFRESH_INTERVAL] = g_param_spec_uint("refresh-interval", NULL, NULL, 0, G_MAXUINT,
		DEFAULT_REFRESH_INTERVAL, G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerScheduler:alert-interval:
	 *
	 * Seconds between alert checks; 0 never checks.
	 */
	properties[PROP_ALERT_INTERVAL] = g_param_spec_uint("alert-interval", NULL, NULL, 0, G_MAXUINT,
		DEFAULT_ALERT_INTERVAL, G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerScheduler:notify:
	 *
	 * Whether the notify commands of alerts that fire are run.
	 */
	properties[PROP_NOTIFY] = g_param_spec_boolean("notify", NULL, NULL, TRUE,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	g_object_class_install_properties(object_class, N_PROPS, properties);
}

static void
ticker_scheduler_init(
	TickerScheduler *self
){
	self->refresh_interval = DEFAULT_REFRESH_INTERVAL;
	self->alert_interval = DEFAULT_ALERT_INTERVAL;
	self->notify = TRUE;
}

/**
 * ticker_scheduler_new:
 * @context: the context
 *
 * A schedule for @context, not started: 15 minutes between refreshes, 5
 * between alert checks, notify commands run.
 *
 * Returns: (transfer full): the scheduler
 */
TickerScheduler *
ticker_scheduler_new(
	TickerContext *context
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	return g_object_new(TICKER_TYPE_SCHEDULER, "context", context, NULL);
}

/**
 * ticker_scheduler_get_context:
 * @self: a scheduler
 *
 * Returns: (transfer none): its context
 */
TickerContext *
ticker_scheduler_get_context(
	TickerScheduler *self
){
	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), NULL);

	return self->context;
}

/**
 * ticker_scheduler_get_refresh_interval:
 * @self: a scheduler
 *
 * Returns: seconds between refreshes, 0 for never
 */
guint
ticker_scheduler_get_refresh_interval(
	TickerScheduler *self
){
	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), 0);

	return self->refresh_interval;
}

/**
 * ticker_scheduler_set_refresh_interval:
 * @self: a scheduler
 * @seconds: seconds between refreshes, 0 for never
 *
 * Takes effect at once when started.
 */
void
ticker_scheduler_set_refresh_interval(
	TickerScheduler *self,
	guint            seconds
){
	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	if (self->refresh_interval == seconds)
		return;
	self->refresh_interval = seconds;
	restart_timers(self);
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_REFRESH_INTERVAL]);
}

/**
 * ticker_scheduler_get_alert_interval:
 * @self: a scheduler
 *
 * Returns: seconds between alert checks, 0 for never
 */
guint
ticker_scheduler_get_alert_interval(
	TickerScheduler *self
){
	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), 0);

	return self->alert_interval;
}

/**
 * ticker_scheduler_set_alert_interval:
 * @self: a scheduler
 * @seconds: seconds between alert checks, 0 for never
 *
 * Takes effect at once when started.
 */
void
ticker_scheduler_set_alert_interval(
	TickerScheduler *self,
	guint            seconds
){
	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	if (self->alert_interval == seconds)
		return;
	self->alert_interval = seconds;
	restart_timers(self);
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_ALERT_INTERVAL]);
}

/**
 * ticker_scheduler_get_notify:
 * @self: a scheduler
 *
 * Returns: whether notify commands are run
 */
gboolean
ticker_scheduler_get_notify(
	TickerScheduler *self
){
	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), FALSE);

	return self->notify;
}

/**
 * ticker_scheduler_set_notify:
 * @self: a scheduler
 * @notify: whether notify commands are run
 *
 * Sets whether the notify commands of alerts that fire are run.
 */
void
ticker_scheduler_set_notify(
	TickerScheduler *self,
	gboolean         notify
){
	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	notify = notify != FALSE;
	if (self->notify == notify)
		return;
	self->notify = notify;
	g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_NOTIFY]);
}

/* ---------------------------------------------------------------------------
 * What is followed
 * ------------------------------------------------------------------------- */

static gint
compare_keys(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	(void)user_data;
	return g_strcmp0(a, b);
}

static gboolean
add_key(
	gpointer key,
	gpointer value,
	gpointer user_data
){
	(void)value;
	g_strv_builder_add(user_data, key);
	return FALSE;
}

/**
 * ticker_scheduler_dup_followed:
 * @self: a scheduler
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * The symbols a refresh fetches: those on any watchlist, any held or
 * traded in an account, and any an alert watches; each once, sorted.
 *
 * Returns: (transfer full) (nullable): the symbols
 */
GStrv
ticker_scheduler_dup_followed(
	TickerScheduler  *self,
	GError          **error
){
	g_autoptr(GTree) seen = NULL;
	g_autoptr(GPtrArray) watchlists = NULL;
	g_autoptr(GPtrArray) rules = NULL;
	g_autoptr(OrmResult) traded = NULL;
	GStrvBuilder *builder;
	GStrv symbols;
	guint i;
	guint j;

	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), NULL);

	seen = g_tree_new_full(compare_keys, NULL, g_free, NULL);

	/* the watchlists */
	watchlists = ticker_collections_list_watchlists(ticker_context_get_collections(self->context), error);
	if (watchlists == NULL)
		return NULL;
	for (i = 0; i < watchlists->len; i++) {
		TickerWatchlist *watchlist = g_ptr_array_index(watchlists, i);

		for (j = 0; j < watchlist->items->len; j++)
			g_tree_insert(seen, g_strdup(((TickerWatchlistItem *)g_ptr_array_index(watchlist->items, j))->symbol),
				NULL);
	}

	/* every security an account has traded */
	traded = ticker_store_query(ticker_context_get_store(self->context), error,
		"SELECT DISTINCT symbol FROM transactions WHERE symbol IS NOT NULL AND symbol != ''", NULL);
	if (traded == NULL)
		return NULL;
	while (orm_result_next(traded))
		g_tree_insert(seen, g_strdup(ticker_store_row_string(orm_result_get_row(traded), 0)), NULL);

	/* the alerts' symbols */
	rules = ticker_alerts_list(ticker_context_get_alerts(self->context), error);
	if (rules == NULL)
		return NULL;
	for (i = 0; i < rules->len; i++) {
		TickerAlertRule *rule = g_ptr_array_index(rules, i);

		if (rule->symbol != NULL)
			g_tree_insert(seen, g_strdup(rule->symbol), NULL);
	}

	builder = g_strv_builder_new();
	g_tree_foreach(seen, add_key, builder);
	symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return symbols;
}

/* ---------------------------------------------------------------------------
 * Refreshing
 * ------------------------------------------------------------------------- */

static void
quotes_refreshed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) failures = NULL;
	GError *error = NULL;
	guint i;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (quotes == NULL) {
		g_task_return_error(task, error);
		return;
	}
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		g_message("refresh: %s", failures[i]);
	g_task_return_int(task, (gssize)quotes->len);
}

/**
 * ticker_scheduler_refresh_async:
 * @self: a scheduler
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Fetches fresh quotes for every followed symbol
 * (ticker_scheduler_dup_followed()), skipping the cache; the market
 * service announces each with a %TICKER_EVENT_MARKET_UPDATED event.
 */
void
ticker_scheduler_refresh_async(
	TickerScheduler     *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_auto(GStrv) symbols = NULL;
	GTask *task;
	GError *error = NULL;

	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_scheduler_refresh_async);
	symbols = ticker_scheduler_dup_followed(self, &error);
	if (symbols == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	if (symbols[0] == NULL) {
		g_task_return_int(task, 0);
		g_object_unref(task);
		return;
	}
	ticker_market_service_quotes_async(ticker_context_get_market(self->context), (const gchar * const *)symbols,
		TICKER_FETCH_REFRESH, cancellable, quotes_refreshed, task);
}

/**
 * ticker_scheduler_refresh_finish:
 * @self: a scheduler
 * @result: the result
 * @error: return location for an error
 *
 * Returns: how many quotes were refreshed, or -1 on error
 */
gint
ticker_scheduler_refresh_finish(
	TickerScheduler  *self,
	GAsyncResult     *result,
	GError          **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), -1);

	return (gint)g_task_propagate_int(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Once: refresh, then check
 * ------------------------------------------------------------------------- */

static void
once_checked(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	GPtrArray *fired;
	GError *error = NULL;

	fired = ticker_context_check_alerts_finish(TICKER_CONTEXT(source), result, NULL, &error);
	if (fired == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, fired, (GDestroyNotify)g_ptr_array_unref);
}

static void
once_refreshed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	TickerScheduler *self = TICKER_SCHEDULER(source);
	g_autoptr(GError) error = NULL;

	/* a refresh that fails (offline) still lets the alerts check what is cached */
	if (ticker_scheduler_refresh_finish(self, result, &error) < 0) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_task_return_error(task, g_steal_pointer(&error));
			g_object_unref(task);
			return;
		}
		g_message("refresh: %s", error->message);
	}
	ticker_context_check_alerts_async(self->context, TICKER_DAY_NONE, FALSE, self->notify,
		g_task_get_cancellable(task), once_checked, task);
}

/**
 * ticker_scheduler_run_once_async:
 * @self: a scheduler
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * One round, as a timer-driven daemon would do it: refresh the followed
 * quotes, then check the alerts (running notify commands if the scheduler
 * does). For a cron job or a systemd timer instead of a resident daemon.
 */
void
ticker_scheduler_run_once_async(
	TickerScheduler     *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;

	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_scheduler_run_once_async);
	ticker_scheduler_refresh_async(self, cancellable, once_refreshed, task);
}

/**
 * ticker_scheduler_run_once_finish:
 * @self: a scheduler
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type TickerAlert) (nullable): the
 *   alerts that fired
 */
GPtrArray *
ticker_scheduler_run_once_finish(
	TickerScheduler  *self,
	GAsyncResult     *result,
	GError          **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* ---------------------------------------------------------------------------
 * Timers
 * ------------------------------------------------------------------------- */

static void
tick_refreshed(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	TickerScheduler *self = TICKER_SCHEDULER(source);
	g_autoptr(GError) error = NULL;
	gint count;

	(void)user_data;
	self->refreshing = FALSE;
	count = ticker_scheduler_refresh_finish(self, result, &error);
	if (count < 0 && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_message("refresh: %s", error->message);
	else if (count >= 0)
		g_debug("refreshed %d quotes", count);
}

static gboolean
on_refresh_tick(
	gpointer user_data
){
	TickerScheduler *self = user_data;

	if (!self->refreshing) {
		self->refreshing = TRUE;
		ticker_scheduler_refresh_async(self, self->cancellable, tick_refreshed, NULL);
	}
	return G_SOURCE_CONTINUE;
}

static void
tick_checked(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	TickerScheduler *self = user_data;
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GError) error = NULL;

	self->checking = FALSE;
	fired = ticker_context_check_alerts_finish(TICKER_CONTEXT(source), result, NULL, &error);
	if (fired == NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_message("alerts: %s", error->message);
	g_object_unref(self);
}

static gboolean
on_alert_tick(
	gpointer user_data
){
	TickerScheduler *self = user_data;

	if (!self->checking) {
		self->checking = TRUE;
		ticker_context_check_alerts_async(self->context, TICKER_DAY_NONE, FALSE, self->notify, self->cancellable,
			tick_checked, g_object_ref(self));
	}
	return G_SOURCE_CONTINUE;
}

static GSource *
timer_new(
	TickerScheduler *self,
	guint            seconds,
	GSourceFunc      func,
	const gchar     *name
){
	GSource *source;

	if (seconds == 0)
		return NULL;
	source = g_timeout_source_new_seconds(seconds);
	g_source_set_callback(source, func, self, NULL);
	g_source_set_static_name(source, name);
	g_source_attach(source, self->main_context);
	return source;
}

static void
clear_source(
	GSource **source
){
	if (*source == NULL)
		return;
	g_source_destroy(*source);
	g_clear_pointer(source, g_source_unref);
}

/* the timers again, at the current intervals, if started */
static void
restart_timers(
	TickerScheduler *self
){
	if (self->main_context == NULL)
		return;
	clear_source(&self->refresh_source);
	clear_source(&self->alert_source);
	self->refresh_source = timer_new(self, self->refresh_interval, on_refresh_tick, "ticker-scheduler-refresh");
	self->alert_source = timer_new(self, self->alert_interval, on_alert_tick, "ticker-scheduler-alerts");
}

static void
first_round_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	TickerScheduler *self = TICKER_SCHEDULER(source);
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GError) error = NULL;

	(void)user_data;
	self->refreshing = FALSE;
	self->checking = FALSE;
	fired = ticker_scheduler_run_once_finish(self, result, &error);
	if (fired == NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_message("first round: %s", error->message);
}

/**
 * ticker_scheduler_start:
 * @self: a scheduler
 *
 * Starts the schedule on the thread-default main context: a first round
 * (refresh, then alerts) at once, then each on its interval. Does nothing
 * if already started.
 */
void
ticker_scheduler_start(
	TickerScheduler *self
){
	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	if (self->main_context != NULL)
		return;
	self->main_context = g_main_context_ref_thread_default();
	self->cancellable = g_cancellable_new();
	restart_timers(self);
	self->refreshing = TRUE;
	self->checking = TRUE;
	ticker_scheduler_run_once_async(self, self->cancellable, first_round_done, NULL);
}

/**
 * ticker_scheduler_stop:
 * @self: a scheduler
 *
 * Stops the timers and cancels what is in flight.
 */
void
ticker_scheduler_stop(
	TickerScheduler *self
){
	g_return_if_fail(TICKER_IS_SCHEDULER(self));

	clear_source(&self->refresh_source);
	clear_source(&self->alert_source);
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	g_clear_object(&self->cancellable);
	g_clear_pointer(&self->main_context, g_main_context_unref);
}

/**
 * ticker_scheduler_is_running:
 * @self: a scheduler
 *
 * Returns: whether it was started and not stopped
 */
gboolean
ticker_scheduler_is_running(
	TickerScheduler *self
){
	g_return_val_if_fail(TICKER_IS_SCHEDULER(self), FALSE);

	return self->main_context != NULL;
}
