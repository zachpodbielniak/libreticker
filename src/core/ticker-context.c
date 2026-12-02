/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-context.c - the composition root.
 *
 * The only code that knows every concrete implementation: it opens the
 * store, creates the providers (the demo market, the fixture files),
 * hands them to the market service and registers the built-in commands.
 */

#include "ticker.h"
#include "../import/ticker-import-private.h"
#include "../portfolio/ticker-classifier-private.h"
#include "../strategy/ticker-strategy-private.h"
#include "../command/ticker-commands-private.h"
#include "../theme/ticker-theme-private.h"
#include "../dashboard/ticker-widget-private.h"

G_DEFINE_ENUM_TYPE(TickerEventKind, ticker_event_kind,
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_MARKET_UPDATED, "market-updated"),
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_CONFIG_CHANGED, "config-changed"),
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_DATA_CHANGED, "data-changed"),
	G_DEFINE_ENUM_VALUE(TICKER_EVENT_ALERT_FIRED, "alert-fired"))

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
	LqlEnvironment        *lql;
	GPtrArray             *themes;          /* loaded on first use */
	GPtrArray             *widgets;
	GPtrArray             *dashboards;
	GPtrArray             *problems;        /* catalogue files that failed */
	gulong                 updated_handler;
	TickerLedger          *ledger;
	gulong                 ledger_handler;
	TickerCollections     *collections;
	gulong                 collections_handler;
	TickerAlerts          *alerts;
	gulong                 alerts_handler;
	GPtrArray             *plugins;
	TickerChatStore       *chat_store;
	gulong                 chat_store_handler;
	TickerChatAgent       *chat_agent;
	gulong                 chat_agent_handler;
	GPtrArray             *importers;       /* loaded on first use */
	GPtrArray             *classifiers;     /* loaded on first use */
	GPtrArray             *screens;         /* the screen catalogue, loaded on first use */
	GPtrArray             *strategies;      /* the strategies catalogue, loaded on first use */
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
	if (self->ledger != NULL && self->ledger_handler != 0)
		g_signal_handler_disconnect(self->ledger, self->ledger_handler);
	self->ledger_handler = 0;
	g_clear_object(&self->ledger);
	if (self->collections != NULL && self->collections_handler != 0)
		g_signal_handler_disconnect(self->collections, self->collections_handler);
	self->collections_handler = 0;
	g_clear_object(&self->collections);
	g_clear_pointer(&self->plugins, g_ptr_array_unref);
	/* turns still running end now: their agents must not outlive the program */
	if (self->chat_agent != NULL)
		ticker_chat_agent_stop_all(self->chat_agent);
	if (self->chat_agent != NULL && self->chat_agent_handler != 0)
		g_signal_handler_disconnect(self->chat_agent, self->chat_agent_handler);
	self->chat_agent_handler = 0;
	g_clear_object(&self->chat_agent);
	if (self->chat_store != NULL && self->chat_store_handler != 0)
		g_signal_handler_disconnect(self->chat_store, self->chat_store_handler);
	self->chat_store_handler = 0;
	g_clear_object(&self->chat_store);
	if (self->alerts != NULL && self->alerts_handler != 0)
		g_signal_handler_disconnect(self->alerts, self->alerts_handler);
	self->alerts_handler = 0;
	g_clear_object(&self->alerts);
	g_clear_pointer(&self->importers, g_ptr_array_unref);
	g_clear_pointer(&self->classifiers, g_ptr_array_unref);
	g_clear_pointer(&self->screens, g_ptr_array_unref);
	g_clear_pointer(&self->strategies, g_ptr_array_unref);
	g_clear_object(&self->commands);
	g_clear_pointer(&self->lql, g_object_unref);
	g_clear_pointer(&self->themes, g_ptr_array_unref);
	g_clear_pointer(&self->widgets, g_ptr_array_unref);
	g_clear_pointer(&self->dashboards, g_ptr_array_unref);
	g_clear_pointer(&self->problems, g_ptr_array_unref);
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
	self->problems = g_ptr_array_new_with_free_func(g_free);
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

/*
 * add_http_provider:
 * Registers a web API provider with what the configuration says about
 * it: its key (secrets.yaml or LIBRETICKER_<NAME>_KEY) and the
 * User-Agent (SEC EDGAR needs a contact in it). Yahoo keeps its own
 * User-Agent: it turns away ones that do not look like a browser's.
 */
static void
add_http_provider(
	TickerContext *self,
	gpointer       provider     /* (transfer full) */
){
	g_autofree gchar *key = NULL;

	key = ticker_config_dup_secret(self->config, ticker_provider_get_name(provider));
	if (key != NULL)
		ticker_http_provider_set_api_key(provider, key);
	if (!TICKER_IS_YAHOO_PROVIDER(provider))
		ticker_http_provider_set_user_agent(provider, ticker_config_get_user_agent(self->config));
	ticker_market_service_add_provider(self->market, provider);
	g_object_unref(provider);
}

/* a chat changed: a DATA_CHANGED event, detail "chat" */
static void
on_chat_changed(
	TickerChatStore *store,
	gint64           session_id,
	gpointer         user_data
){
	g_autoptr(TickerEvent) event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, "chat");

	(void)store;
	(void)session_id;
	ticker_context_emit_event(user_data, event);
}

/* a chat turn ended: its agent may have changed anything through
 * libreticker-mcp, another process, so everything is read again */
static void
on_chat_turn_finished(
	TickerChatAgent *agent,
	TickerChatTurn  *turn,
	gpointer         user_data
){
	g_autoptr(TickerEvent) event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, "external");

	(void)agent;
	(void)turn;
	ticker_context_emit_event(user_data, event);
}

/* alert rules changed: a DATA_CHANGED event, detail "alerts" */
static void
on_alerts_changed(
	TickerAlerts *alerts,
	gpointer      user_data
){
	g_autoptr(TickerEvent) event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, "alerts");

	(void)alerts;
	ticker_context_emit_event(user_data, event);
}

/* watchlists, portfolios, tags or screens changed: a DATA_CHANGED event
 * whose detail says which */
static void
on_collections_changed(
	TickerCollections *collections,
	const gchar       *what,
	gpointer           user_data
){
	TickerContext *self = user_data;
	g_autoptr(TickerEvent) event = NULL;

	(void)collections;
	event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, what);
	ticker_context_emit_event(self, event);
}

/* accounts or transactions changed: a DATA_CHANGED event, detail "ledger" */
static void
on_ledger_changed(
	TickerLedger *ledger,
	const gchar  *what,
	gpointer      user_data
){
	g_autoptr(TickerEvent) event = NULL;

	(void)ledger;
	event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, "ledger");
	(void)what;
	ticker_context_emit_event(user_data, event);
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
/*
 * add_plugins:
 * Loads the provider plugins and adds what they offer, each provider first
 * in the default order. A provider whose name is taken is left out, with a
 * warning: a plugin cannot replace a built-in provider.
 */
static void
add_plugins(
	TickerContext *self
){
	guint i;
	guint j;

	self->plugins = ticker_plugin_discover(self->config);
	for (i = 0; i < self->plugins->len; i++) {
		TickerPlugin *plugin = g_ptr_array_index(self->plugins, i);
		GPtrArray *providers = ticker_plugin_get_providers(plugin);

		for (j = 0; j < providers->len; j++) {
			TickerProvider *provider = g_ptr_array_index(providers, j);
			const gchar *name = ticker_provider_get_name(provider);

			if (ticker_market_service_get_provider(self->market, name) != NULL) {
				g_warning("plugin %s: a provider named '%s' already exists; left out",
					ticker_plugin_get_name(plugin), name);
				continue;
			}
			ticker_market_service_add_provider(self->market, provider);
			ticker_config_add_plugin_provider(self->config, name);
		}
	}
}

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

	/* demo mode off: the demo market's synthetic data, cached by an earlier
	 * run with it on, must not pass for real -- forget it, and the
	 * fundamentals derived meanwhile (they may rest on it); what it covered
	 * is fetched from the real providers on the next request */
	if (!ticker_config_get_demo(self->config)) {
		g_autoptr(GError) cause = NULL;
		gint forgotten = ticker_store_forget_provider(self->store, "demo", &cause);

		if (forgotten > 0) {
			g_message("forgot %d cached fetches from the demo market (demo mode is off)", forgotten);
			if (ticker_store_forget_provider(self->store, "derived", &cause) < 0)
				g_warning("cannot forget derived fundamentals: %s", cause->message);
		} else if (forgotten < 0) {
			g_warning("cannot forget the demo market's cached data: %s", cause->message);
		}
	}

	self->market = ticker_market_service_new(self->store, self->config);
	demo = ticker_demo_provider_new(demo_anchor());
	fixture = ticker_fixture_provider_new(ticker_config_get_fixture_directory(self->config));
	ticker_market_service_add_provider(self->market, TICKER_PROVIDER(demo));
	ticker_market_service_add_provider(self->market, TICKER_PROVIDER(fixture));
	add_http_provider(self, ticker_yahoo_provider_new());
	add_http_provider(self, ticker_stooq_provider_new());
	add_http_provider(self, ticker_sec_provider_new());
	add_http_provider(self, ticker_fmp_provider_new());
	add_http_provider(self, ticker_alpha_vantage_provider_new());
	add_http_provider(self, ticker_tiingo_provider_new());
	add_http_provider(self, ticker_finnhub_provider_new());
	add_plugins(self);
	self->updated_handler = g_signal_connect(self->market, "updated",
		G_CALLBACK(on_market_updated), self);

	self->ledger = ticker_ledger_new(self->store);
	self->ledger_handler = g_signal_connect(self->ledger, "changed", G_CALLBACK(on_ledger_changed), self);
	self->collections = ticker_collections_new(self->store);
	self->collections_handler = g_signal_connect(self->collections, "changed", G_CALLBACK(on_collections_changed),
		self);
	self->alerts = ticker_alerts_new(self->store);
	self->alerts_handler = g_signal_connect(self->alerts, "changed", G_CALLBACK(on_alerts_changed), self);
	self->chat_store = ticker_chat_store_new(self->store, NULL);
	self->chat_store_handler = g_signal_connect(self->chat_store, "changed", G_CALLBACK(on_chat_changed), self);
	self->chat_agent = ticker_chat_agent_new(self->chat_store, self->config);
	self->chat_agent_handler = g_signal_connect(self->chat_agent, "turn-finished",
		G_CALLBACK(on_chat_turn_finished), self);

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

/* the registry's answer, handed on as the context's own */
static void
invoke_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	TickerCommandResult *answer;
	GError *error = NULL;

	answer = ticker_command_registry_invoke_finish(TICKER_COMMAND_REGISTRY(source), result, &error);
	if (answer == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, answer, (GDestroyNotify)ticker_command_result_unref);
	g_object_unref(task);
}

/**
 * ticker_context_invoke_async:
 * @self: a context
 * @request: what to run
 * @cancellable: (nullable): a cancellable
 * @callback: called with the result; its source object is @self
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
	GTask *task;

	g_return_if_fail(TICKER_IS_CONTEXT(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_context_invoke_async);
	ticker_command_registry_invoke_async(self->commands, self, request, cancellable, invoke_done, task);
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
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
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

/**
 * ticker_context_get_lql:
 * @context: a context
 *
 * The context's LQL environment: every LQL built-in plus libreticker's
 * sources (see ticker_lql_register()), created on first use. Queries
 * are limited to five million rows and two minutes.
 *
 * Returns: (transfer none): the environment
 */
LqlEnvironment *
ticker_context_get_lql(
	TickerContext *context
){
	g_autoptr(GError) error = NULL;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	if (context->lql == NULL) {
		context->lql = lql_environment_new();
		lql_environment_set_limit(context->lql, LQL_LIMIT_MAX_ROWS, 5000000);
		lql_environment_set_limit(context->lql, LQL_LIMIT_TIMEOUT_MS, 120000);
		if (!ticker_lql_register(context, context->lql, &error))
			g_critical("cannot register libreticker's LQL sources: %s", error->message);
	}
	return context->lql;
}

/* $XDG_CONFIG_HOME/libreticker/<kind>, beside the configuration file */
static gchar *
user_catalog_dir(
	TickerContext *self,
	const gchar   *kind
){
	g_autofree gchar *dir = g_path_get_dirname(ticker_config_get_path(self->config));

	return g_build_filename(dir, kind, NULL);
}

/* the theme catalogue, loaded once */
static GPtrArray *
themes(
	TickerContext *self
){
	if (self->themes == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "themes");

		self->themes = ticker_themes_load(dir, self->problems);
	}
	return self->themes;
}

/**
 * ticker_context_list_themes:
 * @context: a context
 *
 * Returns: (transfer container) (element-type TickerTheme): every theme,
 *   built-in ones first
 */
GPtrArray *
ticker_context_list_themes(
	TickerContext *context
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_theme_unref);
	for (i = 0; i < themes(context)->len; i++)
		g_ptr_array_add(list, ticker_theme_ref(g_ptr_array_index(themes(context), i)));
	return list;
}

/**
 * ticker_context_lookup_theme:
 * @context: a context
 * @name: a theme name
 *
 * Returns: (transfer full) (nullable): the theme, or %NULL
 */
TickerTheme *
ticker_context_lookup_theme(
	TickerContext *context,
	const gchar   *name
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	for (i = 0; i < themes(context)->len; i++) {
		TickerTheme *theme = g_ptr_array_index(themes(context), i);

		if (g_strcmp0(theme->name, name) == 0)
			return ticker_theme_ref(theme);
	}
	return NULL;
}

/**
 * ticker_context_get_theme:
 * @context: a context
 *
 * The configured theme; an unknown name falls back to catppuccin-mocha,
 * and that to the first theme there is.
 *
 * Returns: (transfer full): the theme
 */
TickerTheme *
ticker_context_get_theme(
	TickerContext *context
){
	TickerTheme *theme;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	theme = ticker_context_lookup_theme(context, ticker_config_get_theme(context->config));
	if (theme == NULL)
		theme = ticker_context_lookup_theme(context, "catppuccin-mocha");
	if (theme == NULL && themes(context)->len > 0)
		theme = ticker_theme_ref(g_ptr_array_index(themes(context), 0));
	return theme;
}

/**
 * ticker_context_get_catalog_problems:
 * @self: a context
 *
 * Why theme, widget or dashboard files could not be loaded, one message
 * each, for clients to show. Only the catalogues loaded so far are
 * covered: they load on first use.
 *
 * Returns: (transfer none) (element-type utf8): the messages
 */
GPtrArray *
ticker_context_get_catalog_problems(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->problems;
}

/**
 * ticker_context_get_chat_store:
 * @self: a context
 *
 * Returns: (transfer none): the chat sessions and their messages
 */
TickerChatStore *
ticker_context_get_chat_store(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->chat_store;
}

/**
 * ticker_context_get_chat_agent:
 * @self: a context
 *
 * Returns: (transfer none): what runs chat turns; every client shares it,
 *   so each sees the others' running turns
 */
TickerChatAgent *
ticker_context_get_chat_agent(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->chat_agent;
}

/**
 * ticker_context_list_plugins:
 * @self: a context
 *
 * Returns: (transfer none) (element-type TickerPlugin): every plugin
 *   found when the context was made, whatever became of it
 */
GPtrArray *
ticker_context_list_plugins(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->plugins;
}

/**
 * ticker_context_get_alerts:
 * @self: a context
 *
 * Returns: (transfer none): the alert rules
 */
TickerAlerts *
ticker_context_get_alerts(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->alerts;
}

typedef struct
{
	gboolean  notify;
	GStrv     failures;
} AlertCheck;

static void
alert_check_free(
	gpointer data
){
	AlertCheck *check = data;

	g_strfreev(check->failures);
	g_free(check);
}

/* each alert fired: an event, and its notify command when asked */
static void
alerts_checked(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	TickerContext *self = g_task_get_source_object(task);
	AlertCheck *check = g_task_get_task_data(task);
	g_autoptr(GPtrArray) fired = NULL;
	g_autoptr(GStrvBuilder) failures = g_strv_builder_new();
	GError *error = NULL;
	guint i;

	fired = ticker_alerts_check_finish(TICKER_ALERTS(source), result, &error);
	if (fired == NULL) {
		g_task_return_error(task, error);
		return;
	}
	for (i = 0; i < fired->len; i++) {
		TickerAlert *alert = g_ptr_array_index(fired, i);
		g_autoptr(TickerEvent) event = ticker_event_new(TICKER_EVENT_ALERT_FIRED, alert->rule->symbol,
			alert->message);
		g_autoptr(GError) failed = NULL;

		g_message("alert %s: %s", alert->rule->name, alert->message);
		ticker_context_emit_event(self, event);
		if (check->notify && !ticker_alert_notify(alert, &failed)) {
			g_warning("%s", failed->message);
			g_strv_builder_add(failures, failed->message);
		}
	}
	check->failures = g_strv_builder_end(failures);
	g_task_return_pointer(task, g_steal_pointer(&fired), (GDestroyNotify)g_ptr_array_unref);
}

/**
 * ticker_context_check_alerts_async:
 * @self: a context
 * @today: the day checked; %TICKER_DAY_NONE for today
 * @force: whether alerts that fired today are checked again
 * @notify: whether the notify commands of those that fire are run
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Checks the alerts (ticker_alerts_check_async()) and announces each that
 * fires with a %TICKER_EVENT_ALERT_FIRED event and a log message, running
 * its notify command when @notify is set. The alert.check command and the
 * daemon's schedule both come through here.
 */
void
ticker_context_check_alerts_async(
	TickerContext       *self,
	TickerDay            today,
	gboolean             force,
	gboolean             notify,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	AlertCheck *check;

	g_return_if_fail(TICKER_IS_CONTEXT(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_context_check_alerts_async);
	check = g_new0(AlertCheck, 1);
	check->notify = notify;
	g_task_set_task_data(task, check, alert_check_free);
	ticker_alerts_check_async(self->alerts, self->market, self->collections, self->ledger, today, force, cancellable,
		alerts_checked, task);
}

/**
 * ticker_context_check_alerts_finish:
 * @self: a context
 * @result: the result
 * @failures: (out) (optional) (transfer full): the notify commands that
 *   could not be run, as messages
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type TickerAlert) (nullable): the
 *   alerts that fired
 */
GPtrArray *
ticker_context_check_alerts_finish(
	TickerContext  *self,
	GAsyncResult   *result,
	GStrv          *failures,
	GError        **error
){
	GPtrArray *fired;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	fired = g_task_propagate_pointer(G_TASK(result), error);
	if (failures != NULL) {
		AlertCheck *check = g_task_get_task_data(G_TASK(result));

		*failures = fired != NULL ? g_steal_pointer(&check->failures) : NULL;
	}
	return fired;
}

/**
 * ticker_context_get_collections:
 * @self: a context
 *
 * Returns: (transfer none): the watchlists, portfolios, tags and screens
 */
TickerCollections *
ticker_context_get_collections(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->collections;
}

/**
 * ticker_context_get_ledger:
 * @self: a context
 *
 * Returns: (transfer none): the ledger of accounts and transactions
 */
TickerLedger *
ticker_context_get_ledger(
	TickerContext *self
){
	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	return self->ledger;
}

/* the classifiers: dividends, profiles, then the tag lists */
static GPtrArray *
classifiers(
	TickerContext *self
){
	if (self->classifiers == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "tags");

		self->classifiers = ticker_classifiers_load(dir, self->problems);
	}
	return self->classifiers;
}

/**
 * ticker_context_list_classifiers:
 * @self: a context
 *
 * Returns: (transfer container) (element-type TickerClassifier): every
 *   classifier: dividends, profiles, then the tag lists
 */
GPtrArray *
ticker_context_list_classifiers(
	TickerContext *self
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	list = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < classifiers(self)->len; i++)
		g_ptr_array_add(list, g_object_ref(g_ptr_array_index(classifiers(self), i)));
	return list;
}

/* the strategies catalogue, loaded once */
static GPtrArray *
strategies(
	TickerContext *self
){
	if (self->strategies == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "strategies");

		self->strategies = ticker_strategies_load(dir, self->problems);
	}
	return self->strategies;
}

/**
 * ticker_context_list_strategies:
 * @self: a context
 *
 * Returns: (transfer container) (element-type TickerStrategy): every
 *   strategy: data/strategies, then the person's own
 */
GPtrArray *
ticker_context_list_strategies(
	TickerContext *self
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_strategy_unref);
	for (i = 0; i < strategies(self)->len; i++)
		g_ptr_array_add(list, ticker_strategy_ref(g_ptr_array_index(strategies(self), i)));
	return list;
}

/**
 * ticker_context_find_strategy:
 * @self: a context
 * @name: a strategy's name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the strategy
 */
TickerStrategy *
ticker_context_find_strategy(
	TickerContext  *self,
	const gchar    *name,
	GError        **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	for (i = 0; i < strategies(self)->len; i++) {
		TickerStrategy *strategy = g_ptr_array_index(strategies(self), i);

		if (g_ascii_strcasecmp(strategy->name, name) == 0)
			return ticker_strategy_ref(strategy);
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
		"there is no strategy named '%s' (see libreticker strategy list)", name);
	return NULL;
}

/**
 * ticker_context_list_presets:
 * @self: a context
 *
 * The strategies as target presets: portfolios with only targets, named by
 * the strategy, its label as their @description.
 *
 * Returns: (transfer container) (element-type TickerPortfolio): the presets
 */
GPtrArray *
ticker_context_list_presets(
	TickerContext *self
){
	GPtrArray *list;
	guint i;
	guint j;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_portfolio_unref);
	for (i = 0; i < strategies(self)->len; i++) {
		TickerStrategy *strategy = g_ptr_array_index(strategies(self), i);
		TickerPortfolio *preset = ticker_portfolio_new(strategy->name);

		preset->description = g_strdup(strategy->label);
		for (j = 0; j < strategy->targets->len; j++) {
			TickerTarget *target = g_ptr_array_index(strategy->targets, j);

			ticker_portfolio_add_target(preset, target->sleeve, target->weight, target->selector);
		}
		g_ptr_array_add(list, preset);
	}
	return list;
}

/* the screen catalogue: data/screens, then the user's YAML screens */
static GPtrArray *
catalog_screens(
	TickerContext *self
){
	if (self->screens == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "screens");

		self->screens = ticker_screens_load(dir, self->problems);
	}
	return self->screens;
}

/**
 * ticker_context_list_screens:
 * @self: a context
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * The screens of the catalogue (built-in, then YAML files) and those saved
 * in the store; a saved screen replaces a catalogued one of the same name
 * (ignoring case).
 *
 * Returns: (transfer full) (element-type TickerScreen) (nullable): every
 *   screen, by name
 */
GPtrArray *
ticker_context_list_screens(
	TickerContext  *self,
	GError        **error
){
	g_autoptr(GPtrArray) saved = NULL;
	GPtrArray *screens;
	GPtrArray *catalog;
	guint i;
	guint j;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	saved = ticker_collections_list_screens(self->collections, error);
	if (saved == NULL)
		return NULL;
	screens = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_screen_unref);
	catalog = catalog_screens(self);
	for (i = 0; i < catalog->len; i++) {
		TickerScreen *screen = g_ptr_array_index(catalog, i);
		gboolean replaced = FALSE;

		for (j = 0; j < saved->len && !replaced; j++)
			replaced = g_ascii_strcasecmp(((TickerScreen *)g_ptr_array_index(saved, j))->name, screen->name) == 0;
		if (!replaced)
			g_ptr_array_add(screens, ticker_screen_ref(screen));
	}
	for (j = 0; j < saved->len; j++)
		g_ptr_array_add(screens, ticker_screen_ref(g_ptr_array_index(saved, j)));
	g_ptr_array_sort_values(screens, (GCompareFunc)ticker_screen_compare_names);
	return screens;
}

/**
 * ticker_context_find_screen:
 * @self: a context
 * @name: a screen's name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the screen: the saved one, else the
 *   catalogued one
 */
TickerScreen *
ticker_context_find_screen(
	TickerContext  *self,
	const gchar    *name,
	GError        **error
){
	g_autoptr(GPtrArray) screens = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	screens = ticker_context_list_screens(self, error);
	if (screens == NULL)
		return NULL;
	for (i = 0; i < screens->len; i++)
		if (g_ascii_strcasecmp(((TickerScreen *)g_ptr_array_index(screens, i))->name, name) == 0)
			return ticker_screen_ref(g_ptr_array_index(screens, i));
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no screen named '%s'", name);
	return NULL;
}

/* the importers: the built-in ones, then those described in YAML */
static GPtrArray *
importers(
	TickerContext *self
){
	if (self->importers == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "importers");
		g_autoptr(GPtrArray) mapped = NULL;
		guint i;

		self->importers = g_ptr_array_new_with_free_func(g_object_unref);
		g_ptr_array_add(self->importers, ticker_fidelity_history_importer_new());
		g_ptr_array_add(self->importers, ticker_fidelity_positions_importer_new());
		mapped = ticker_mapped_importers_load(dir, self->problems);
		for (i = 0; i < mapped->len; i++)
			g_ptr_array_add(self->importers, g_object_ref(g_ptr_array_index(mapped, i)));
	}
	return self->importers;
}

/**
 * ticker_context_list_importers:
 * @self: a context
 *
 * Returns: (transfer container) (element-type TickerImporter): every
 *   importer: Fidelity's, then those described in YAML
 */
GPtrArray *
ticker_context_list_importers(
	TickerContext *self
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	list = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < importers(self)->len; i++)
		g_ptr_array_add(list, g_object_ref(g_ptr_array_index(importers(self), i)));
	return list;
}

/**
 * ticker_context_find_importer:
 * @self: a context
 * @name: an importer's name ("fidelity-history")
 *
 * Returns: (transfer full) (nullable): the importer
 */
TickerImporter *
ticker_context_find_importer(
	TickerContext *self,
	const gchar   *name
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(self), NULL);

	for (i = 0; i < importers(self)->len; i++)
		if (g_strcmp0(ticker_importer_get_name(g_ptr_array_index(importers(self), i)), name) == 0)
			return g_object_ref(g_ptr_array_index(importers(self), i));
	return NULL;
}

/* the widget catalogue, loaded once */
static GPtrArray *
widgets(
	TickerContext *self
){
	if (self->widgets == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "widgets");

		self->widgets = ticker_widgets_load(dir, self->problems);
	}
	return self->widgets;
}

/* the dashboard catalogue, loaded once */
static GPtrArray *
dashboards(
	TickerContext *self
){
	if (self->dashboards == NULL) {
		g_autofree gchar *dir = user_catalog_dir(self, "dashboards");

		self->dashboards = ticker_dashboards_load(dir, self->problems);
	}
	return self->dashboards;
}

/**
 * ticker_context_list_widgets:
 * @context: a context
 *
 * Returns: (transfer container) (element-type TickerWidget): every widget,
 *   built-in ones first
 */
GPtrArray *
ticker_context_list_widgets(
	TickerContext *context
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_widget_unref);
	for (i = 0; i < widgets(context)->len; i++)
		g_ptr_array_add(list, ticker_widget_ref(g_ptr_array_index(widgets(context), i)));
	return list;
}

/**
 * ticker_context_lookup_widget:
 * @context: a context
 * @id: a widget id
 *
 * Returns: (transfer full) (nullable): the widget
 */
TickerWidget *
ticker_context_lookup_widget(
	TickerContext *context,
	const gchar   *id
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	for (i = 0; i < widgets(context)->len; i++) {
		TickerWidget *widget = g_ptr_array_index(widgets(context), i);

		if (g_strcmp0(widget->id, id) == 0)
			return ticker_widget_ref(widget);
	}
	return NULL;
}

/**
 * ticker_context_list_dashboards:
 * @context: a context
 *
 * Returns: (transfer container) (element-type TickerDashboard): every
 *   dashboard, built-in ones first
 */
GPtrArray *
ticker_context_list_dashboards(
	TickerContext *context
){
	GPtrArray *list;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dashboard_unref);
	for (i = 0; i < dashboards(context)->len; i++)
		g_ptr_array_add(list, ticker_dashboard_ref(g_ptr_array_index(dashboards(context), i)));
	return list;
}

/**
 * ticker_context_lookup_dashboard:
 * @context: a context
 * @id: a dashboard id
 *
 * Returns: (transfer full) (nullable): the dashboard
 */
TickerDashboard *
ticker_context_lookup_dashboard(
	TickerContext *context,
	const gchar   *id
){
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	for (i = 0; i < dashboards(context)->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards(context), i);

		if (g_strcmp0(dashboard->id, id) == 0)
			return ticker_dashboard_ref(dashboard);
	}
	return NULL;
}

/**
 * ticker_context_reload_catalogs:
 * @context: a context
 *
 * Forgets the loaded themes, widgets and dashboards so they are read
 * again (after the person saved a new one), and announces it with a
 * %TICKER_EVENT_DATA_CHANGED event whose detail is "catalogs".
 */
void
ticker_context_reload_catalogs(
	TickerContext *context
){
	g_autoptr(TickerEvent) event = NULL;

	g_return_if_fail(TICKER_IS_CONTEXT(context));

	g_clear_pointer(&context->themes, g_ptr_array_unref);
	g_clear_pointer(&context->widgets, g_ptr_array_unref);
	g_clear_pointer(&context->dashboards, g_ptr_array_unref);
	g_clear_pointer(&context->importers, g_ptr_array_unref);
	g_clear_pointer(&context->classifiers, g_ptr_array_unref);
	g_clear_pointer(&context->screens, g_ptr_array_unref);
	g_clear_pointer(&context->strategies, g_ptr_array_unref);
	g_ptr_array_set_size(context->problems, 0);
	event = ticker_event_new(TICKER_EVENT_DATA_CHANGED, NULL, "catalogs");
	ticker_context_emit_event(context, event);
}
