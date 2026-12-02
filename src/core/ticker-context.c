/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-context.c - the composition root.
 *
 * The only code that knows every concrete implementation: it opens the
 * store, creates the providers (the demo market, the fixture files),
 * hands them to the market service and registers the built-in commands.
 */

#include "ticker.h"
#include "../command/ticker-commands-private.h"

G_DEFINE_ENUM_TYPE(TickerEventKind, ticker_event_kind,
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_MARKET_UPDATED, "market-updated"),
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_CONFIG_CHANGED, "config-changed"),
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_DATA_CHANGED, "data-changed"))

G_DEFINE_BOXED_TYPE(TickerEvent, ticker_event, ticker_event_ref, ticker_event_unref)

/**
 * ticker_event_new:
 * @kind: what happened
 * @symbol: (nullable): the symbol concerned
 * @detail: (nullable): more about it
 *
 * Returns: (transfer full): the event
 */
TickerEvent *
ticker_event_new(
	TickerEventKind kind,
	const gchar    *symbol,
	const gchar    *detail
){
	TickerEvent *self;

	self = g_new0(TickerEvent, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->kind = kind;
	self->symbol = g_strdup(symbol);
	self->detail = g_strdup(detail);
	return self;
}

/**
 * ticker_event_ref:
 * @self: an event
 *
 * Returns: (transfer full): @self
 */
TickerEvent *
ticker_event_ref(
	TickerEvent *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_event_unref:
 * @self: (transfer full) (nullable): an event
 *
 * Drops a reference.
 */
void
ticker_event_unref(
	TickerEvent *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->detail);
	g_free(self);
}

struct _TickerContext
{
	GObject parent_instance;

	TickerConfig          *config;
	TickerStore           *store;
	TickerMarketService   *market;
	TickerCommandRegistry *commands;
	gulong                 updated_handler;
};

G_DEFINE_FINAL_TYPE(TickerContext, ticker_context, G_TYPE_OBJECT)

enum
{
	SIGNAL_EVENT,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

static void
ticker_context_dispose(
	GObject *object
){
	TickerContext *self;

	self = TICKER_CONTEXT(object);
	if (self->market != NULL && self->updated_handler != 0)
		g_signal_handler_disconnect(self->market, self->updated_handler);
	self->updated_handler = 0;
	g_clear_object(&self->commands);
	g_clear_object(&self->market);
	g_clear_object(&self->store);
	g_clear_object(&self->config);

	G_OBJECT_CLASS(ticker_context_parent_class)->dispose(object);
}

static void
ticker_context_class_init(
	TickerContextClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_context_dispose;

	/**
	 * TickerContext::event:
	 * @self: the context
	 * @event: what changed
	 *
	 * Announces every change clients may want to reflect: fresh market
	 * data, a setting, stored records. Handlers run on the context's
	 * thread and must not block.
	 */
	signals[SIGNAL_EVENT] = g_signal_new("event", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
		0, NULL, NULL, NULL, G_TYPE_NONE, 1, TICKER_TYPE_EVENT | G_SIGNAL_TYPE_STATIC_SCOPE);
}

static void
ticker_context_init(
	TickerContext *self
){
	(void)self;
}

/* forwards the market service's ::updated as an event */
static void
on_market_updated(
	TickerMarketService      *market,
	TickerProviderCapability  capability,
	const gchar              *symbol,
	gpointer                  user_data
){
	g_autoptr(TickerEvent) event = NULL;

	(void)market;
	event = ticker_event_new(TICKER_EVENT_MARKET_UPDATED, symbol, NULL);
	event->capability = capability;
	ticker_context_emit_event(TICKER_CONTEXT(user_data), event);
}

/*
 * demo_anchor:
 * The demo market's last day: $LIBRETICKER_DEMO_ANCHOR (an ISO date) when
 * set, which makes demos and screenshots identical run to run; today
 * otherwise.
 */
static TickerDay
demo_anchor(
	void
){
	const gchar *env;
	TickerDay day;

	env = g_getenv("LIBRETICKER_DEMO_ANCHOR");
	if (env == NULL || *env == '\0')
		return TICKER_DAY_NONE;
	day = ticker_day_parse(env, NULL);
	if (day == TICKER_DAY_NONE)
		g_warning("ignoring LIBRETICKER_DEMO_ANCHOR='%s': not a date", env);
	return day;
}

/**
 * ticker_context_new:
 * @config: (nullable): a configuration; %NULL reads the default one
 * @error: return location for a %TICKER_ERROR error
 *
 * Opens the store named by the configuration and assembles the services,
 * providers and commands.
 *
 * Returns: (transfer full) (nullable): the context
 */
TickerContext *
ticker_context_new(
	TickerConfig  *config,
	GError       **error
){
	g_autoptr(TickerContext) self = NULL;
	g_autoptr(TickerDemoProvider) demo = NULL;
	g_autoptr(TickerFixtureProvider) fixture = NULL;

	self = g_object_new(TICKER_TYPE_CONTEXT, NULL);
	if (config != NULL)
		self->config = g_object_ref(config);
	else if ((self->config = ticker_config_load_default(error)) == NULL)
		return NULL;

	self->store = ticker_store_new(ticker_config_get_database(self->config), error);
	if (self->store == NULL)
		return NULL;

	self->market = ticker_market_service_new(self->store, self->config);
	demo = ticker_demo_provider_new(demo_anchor());
	fixture = ticker_fixture_provider_new(ticker_config_get_fixture_directory(self->config));
	ticker_market_service_add_provider(self->market, TICKER_PROVIDER(demo));
	ticker_market_service_add_provider(self->market, TICKER_PROVIDER(fixture));
	self->updated_handler = g_signal_connect(self->market, "updated",
		G_CALLBACK(on_market_updated), self);

	self->commands = ticker_command_registry_new();
	ticker_commands_register_builtin(self->commands);
	return g_steal_pointer(&self);
}

/**
 * ticker_context_get_config:
 * @self: a context
 *
 * Returns: (transfer none): the configuration
 */
TickerConfig *
ticker_context_get_config(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->config;
}

/**
 * ticker_context_get_store:
 * @self: a context
 *
 * Returns: (transfer none): the store
 */
TickerStore *
ticker_context_get_store(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->store;
}

/**
 * ticker_context_get_market:
 * @self: a context
 *
 * Returns: (transfer none): the market data service
 */
TickerMarketService *
ticker_context_get_market(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->market;
}

/**
 * ticker_context_get_commands:
 * @self: a context
 *
 * Returns: (transfer none): the command registry
 */
TickerCommandRegistry *
ticker_context_get_commands(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->commands;
}

/**
 * ticker_context_emit_event:
 * @self: a context
 * @event: the event
 *
 * Announces a change on #TickerContext::event.
 */
void
ticker_context_emit_event(
	TickerContext *self,
	TickerEvent   *event
){
	g_return_if_fail(TICKER_IS_CONTEXT(self));
	g_return_if_fail(event != NULL);

	g_signal_emit(self, signals[SIGNAL_EVENT], 0, event);
}

/**
 * ticker_context_invoke_async:
 * @self: a context
 * @request: what to run
 * @cancellable: (nullable): a cancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Runs a command through the registry.
 */
void
ticker_context_invoke_async(
	TickerContext        *self,
	TickerCommandRequest *request,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
){
	g_return_if_fail(TICKER_IS_CONTEXT(self));

	ticker_command_registry_invoke_async(self->commands, self, request, cancellable, callback,
		user_data);
}

/**
 * ticker_context_invoke_finish:
 * @self: a context
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the command's result
 */
TickerCommandResult *
ticker_context_invoke_finish(
	TickerContext  *self,
	GAsyncResult   *result,
	GError        **error
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return ticker_command_registry_invoke_finish(self->commands, result, error);
}

static void
sync_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	(void)source;
	*(GAsyncResult **)user_data = g_object_ref(result);
}

/**
 * ticker_context_invoke_sync:
 * @self: a context
 * @request: what to run
 * @cancellable: (nullable): a cancellable
 * @error: return location for an error
 *
 * Runs a command and waits for it, iterating a private main context so
 * nothing else on the caller's context runs meanwhile. For batch callers
 * (the CLI, scripts, tests); interactive clients use the async call.
 *
 * Returns: (transfer full) (nullable): the command's result
 */
TickerCommandResult *
ticker_context_invoke_sync(
	TickerContext         *self,
	TickerCommandRequest  *request,
	GCancellable          *cancellable,
	GError               **error
){
	g_autoptr(GMainContext) context = NULL;
	GAsyncResult *result;
	TickerCommandResult *answer;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	context = g_main_context_new();
	g_main_context_push_thread_default(context);
	result = NULL;
	ticker_context_invoke_async(self, request, cancellable, sync_done, &result);
	while (result == NULL)
		g_main_context_iteration(context, TRUE);
	answer = ticker_context_invoke_finish(self, result, error);
	g_object_unref(result);
	g_main_context_pop_thread_default(context);
	return answer;
}
