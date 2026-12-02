/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-config.c - libreticker's configuration.
 *
 *   database: ~/.local/share/libreticker/ticker.db
 *   base_currency: USD
 *   theme: catppuccin-mocha
 *   demo: true                  # serve the synthetic demo market first
 *   user_agent: "libreticker you@example.com"   # SEC EDGAR wants a contact
 *   providers:
 *     order: [yahoo, stooq]     # for every capability...
 *     dividends: [alphavantage, yahoo]          # ...unless overridden
 *     fixture_directory: ~/.config/libreticker/fixtures
 *   cache:                      # seconds before data is fetched again
 *     quote: 60
 *     history: 43200
 *   chat:                       # what a new chat session starts with
 *     provider: claude-code     # the CLI agent (libreticker chat providers)
 *     model: sonnet             # its model; the provider's default when absent
 *     effort: medium            # for agents that take one
 *     permission: read          # read, changes or all
 *   plugins:
 *     enabled: true             # load provider plugins at all
 *     directories: [~/src/my-plugins]   # searched before the defaults
 *     disabled: [stable-nav]    # plugins found but not loaded
 *     settings:                 # each plugin's own settings, by name
 *       stable-nav: { symbols: [SPAXX, FDRXX] }
 *
 * Unknown keys are an error naming the key, so a typo never silently
 * leaves a setting at its default.
 */

#include <string.h>

#include <glib/gstdio.h>

#include "ticker.h"
#include "ticker-yaml-private.h"

/* every capability, in flag order, with its default cache lifetime */
static const struct {
	TickerProviderCapability capability;
	gint64                   ttl_seconds;
} capability_defaults[] = {
	{ TICKER_PROVIDER_CAPABILITY_QUOTE, 60 },
	{ TICKER_PROVIDER_CAPABILITY_HISTORY, 12 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_DIVIDENDS, 24 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_SPLITS, 7 * 24 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_FUNDAMENTALS, 24 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_METRICS, 7 * 24 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_PROFILE, 7 * 24 * 3600 },
	{ TICKER_PROVIDER_CAPABILITY_SEARCH, 0 }
};

#define N_CAPABILITIES (G_N_ELEMENTS(capability_defaults))

struct _TickerConfig
{
	GObject parent_instance;

	gchar    *path;
	gchar    *database;
	gchar    *base_currency;
	gchar    *theme;
	gboolean  demo;
	gchar    *fixture_directory;
	gchar    *user_agent;
	GStrv     order;                      /* the default provider order */
	GStrv     orders[N_CAPABILITIES];     /* per-capability overrides, or NULL */
	gint64    ttl[N_CAPABILITIES];
	GHashTable *secrets;                  /* loaded on first use */
	gboolean    secrets_loaded;
	gboolean    plugins_enabled;
	GStrv       plugin_directories;
	GStrv       disabled_plugins;
	GHashTable *plugin_settings;          /* name -> YamlMapping */
	GPtrArray  *plugin_providers;         /* names, first in the default order */
	gchar      *chat_provider;
	gchar      *chat_model;
	gchar      *chat_effort;
	gchar      *chat_permission;
};

G_DEFINE_FINAL_TYPE(TickerConfig, ticker_config, G_TYPE_OBJECT)

/* the index of a single capability in capability_defaults, or -1 */
static gint
capability_index(
	TickerProviderCapability capability
){
	guint i;

	for (i = 0; i < N_CAPABILITIES; i++)
		if (capability_defaults[i].capability == capability)
			return (gint)i;
	return -1;
}

/* the YAML key of a capability: its nick */
static const gchar *
capability_key(
	TickerProviderCapability capability
){
	GFlagsClass *klass;
	GFlagsValue *value;
	const gchar *nick;

	klass = g_type_class_ref(TICKER_TYPE_PROVIDER_CAPABILITY);
	value = g_flags_get_first_value(klass, capability);
	nick = value != NULL ? value->value_nick : "none";
	g_type_class_unref(klass);
	return nick;
}

/* "~/x" -> "$HOME/x"; anything else unchanged */
static gchar *
expand_path(
	const gchar *path
){
	if (path == NULL)
		return NULL;
	if (path[0] == '~' && (path[1] == '/' || path[1] == '\0'))
		return g_build_filename(g_get_home_dir(), path + 1, NULL);
	return g_strdup(path);
}

static void
ticker_config_finalize(
	GObject *object
){
	TickerConfig *self;
	guint i;

	self = TICKER_CONFIG(object);
	g_free(self->path);
	g_free(self->database);
	g_free(self->base_currency);
	g_free(self->theme);
	g_free(self->fixture_directory);
	g_free(self->user_agent);
	g_strfreev(self->order);
	for (i = 0; i < N_CAPABILITIES; i++)
		g_strfreev(self->orders[i]);
	g_clear_pointer(&self->secrets, g_hash_table_unref);
	g_strfreev(self->plugin_directories);
	g_strfreev(self->disabled_plugins);
	g_clear_pointer(&self->plugin_settings, g_hash_table_unref);
	g_clear_pointer(&self->plugin_providers, g_ptr_array_unref);
	g_free(self->chat_provider);
	g_free(self->chat_model);
	g_free(self->chat_effort);
	g_free(self->chat_permission);

	G_OBJECT_CLASS(ticker_config_parent_class)->finalize(object);
}

static void
ticker_config_class_init(
	TickerConfigClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_config_finalize;
}

/* the defaults; see the file comment */
static void
ticker_config_init(
	TickerConfig *self
){
	g_autofree gchar *dir = NULL;
	guint i;

	dir = ticker_config_default_dir();
	self->path = g_build_filename(dir, "config.yaml", NULL);
	self->database = g_build_filename(g_get_user_data_dir(), "libreticker", "ticker.db", NULL);
	self->base_currency = g_strdup("USD");
	self->theme = g_strdup("catppuccin-mocha");
	/* real providers ship: the synthetic demo market is opt-in */
	self->demo = FALSE;
	self->fixture_directory = g_build_filename(dir, "fixtures", NULL);
	self->user_agent = g_strdup_printf("libreticker/%s", TICKER_VERSION_STRING);
	/* NULL: the default order (default_order()), worked out when asked */
	self->order = NULL;
	for (i = 0; i < N_CAPABILITIES; i++)
		self->ttl[i] = capability_defaults[i].ttl_seconds;
	self->plugins_enabled = TRUE;
	self->plugin_directories = g_new0(gchar *, 1);
	self->disabled_plugins = g_new0(gchar *, 1);
	self->plugin_settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)yaml_mapping_unref);
	self->plugin_providers = g_ptr_array_new_with_free_func(g_free);
	self->chat_provider = g_strdup("claude-code");
	self->chat_permission = g_strdup("read");
}

/**
 * ticker_config_default_dir:
 *
 * Returns: (transfer full): $XDG_CONFIG_HOME/libreticker
 */
gchar *
ticker_config_default_dir(
	void
){
	return g_build_filename(g_get_user_config_dir(), "libreticker", NULL);
}

/**
 * ticker_config_new:
 *
 * The default configuration, without reading any file.
 *
 * Returns: (transfer full): the configuration
 */
TickerConfig *
ticker_config_new(
	void
){
	return g_object_new(TICKER_TYPE_CONFIG, NULL);
}

/*
 * check_keys:
 * Fails on a key of @map that is not in @allowed.
 */
static gboolean
check_keys(
	YamlMapping          *map,
	const gchar * const  *allowed,
	const gchar          *section,
	const gchar          *origin,
	GError              **error
){
	guint i;

	for (i = 0; i < yaml_mapping_get_size(map); i++) {
		const gchar *key;

		key = yaml_mapping_get_key(map, i);
		if (!g_strv_contains(allowed, key)) {
			g_autofree gchar *list = g_strjoinv(", ", (gchar **)allowed);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
				"%s: unknown key '%s%s%s' (expected one of: %s)", origin,
				section != NULL ? section : "", section != NULL ? "." : "", key, list);
			return FALSE;
		}
	}
	return TRUE;
}

/*
 * read_string:
 * Replaces *@slot with the string at @key when present.
 */
static void
read_string(
	YamlMapping  *map,
	const gchar  *key,
	gchar       **slot,
	gboolean      path
){
	const gchar *value;

	value = ticker_yaml_string(map, key);
	if (value == NULL)
		return;
	g_free(*slot);
	*slot = path ? expand_path(value) : g_strdup(value);
}

/* restate a parse failure in the config domain */
static gboolean
config_error(
	GError **error,
	GError  *cause
){
	if (cause != NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_CONFIG, cause->message);
		g_error_free(cause);
	}
	return FALSE;
}

static gboolean
read_providers(
	TickerConfig  *self,
	YamlMapping   *providers,
	const gchar   *origin,
	GError       **error
){
	g_autoptr(GPtrArray) allowed = NULL;
	guint i;

	allowed = g_ptr_array_new();
	g_ptr_array_add(allowed, (gpointer)"order");
	g_ptr_array_add(allowed, (gpointer)"fixture_directory");
	for (i = 0; i < N_CAPABILITIES; i++)
		g_ptr_array_add(allowed, (gpointer)capability_key(capability_defaults[i].capability));
	g_ptr_array_add(allowed, NULL);
	if (!check_keys(providers, (const gchar * const *)allowed->pdata, "providers", origin, error))
		return FALSE;

	if (ticker_yaml_member(providers, "order") != NULL) {
		g_strfreev(self->order);
		self->order = ticker_yaml_strv(providers, "order");
	}
	read_string(providers, "fixture_directory", &self->fixture_directory, TRUE);
	for (i = 0; i < N_CAPABILITIES; i++) {
		const gchar *key;

		key = capability_key(capability_defaults[i].capability);
		if (ticker_yaml_member(providers, key) != NULL) {
			g_strfreev(self->orders[i]);
			self->orders[i] = ticker_yaml_strv(providers, key);
		}
	}
	return TRUE;
}

static gboolean
read_cache(
	TickerConfig  *self,
	YamlMapping   *cache,
	const gchar   *origin,
	GError       **error
){
	g_autoptr(GPtrArray) allowed = NULL;
	guint i;

	allowed = g_ptr_array_new();
	for (i = 0; i < N_CAPABILITIES; i++)
		g_ptr_array_add(allowed, (gpointer)capability_key(capability_defaults[i].capability));
	g_ptr_array_add(allowed, NULL);
	if (!check_keys(cache, (const gchar * const *)allowed->pdata, "cache", origin, error))
		return FALSE;

	for (i = 0; i < N_CAPABILITIES; i++) {
		GError *cause;
		gint64 seconds;

		cause = NULL;
		if (ticker_yaml_int(cache, capability_key(capability_defaults[i].capability), &seconds,
				origin, &cause)) {
			if (seconds < 0) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
					"%s: cache.%s cannot be negative", origin,
					capability_key(capability_defaults[i].capability));
				return FALSE;
			}
			self->ttl[i] = seconds;
		} else if (cause != NULL) {
			return config_error(error, cause);
		}
	}
	return TRUE;
}

static gboolean
read_plugins(
	TickerConfig  *self,
	YamlMapping   *plugins,
	const gchar   *origin,
	GError       **error
){
	static const gchar *keys[] = { "enabled", "directories", "disabled", "settings", NULL };
	YamlMapping *settings;
	GError *cause = NULL;
	guint i;

	if (!check_keys(plugins, keys, "plugins", origin, error))
		return FALSE;
	if (!ticker_yaml_boolean(plugins, "enabled", &self->plugins_enabled, origin, &cause) && cause != NULL)
		return config_error(error, cause);
	if (ticker_yaml_member(plugins, "directories") != NULL) {
		g_auto(GStrv) dirs = ticker_yaml_strv(plugins, "directories");

		g_strfreev(self->plugin_directories);
		self->plugin_directories = g_new0(gchar *, g_strv_length(dirs) + 1);
		for (i = 0; dirs[i] != NULL; i++)
			self->plugin_directories[i] = expand_path(dirs[i]);
	}
	if (ticker_yaml_member(plugins, "disabled") != NULL) {
		g_strfreev(self->disabled_plugins);
		self->disabled_plugins = ticker_yaml_strv(plugins, "disabled");
	}

	/* each plugin's settings: a mapping of its own, read by the plugin */
	settings = ticker_yaml_mapping(plugins, "settings");
	if (settings == NULL && ticker_yaml_member(plugins, "settings") != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: plugins.settings must be a mapping", origin);
		return FALSE;
	}
	for (i = 0; settings != NULL && i < yaml_mapping_get_size(settings); i++) {
		const gchar *name = yaml_mapping_get_key(settings, i);
		YamlMapping *own = ticker_yaml_mapping(settings, name);

		if (own == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: plugins.settings.%s must be a mapping",
				origin, name);
			return FALSE;
		}
		g_hash_table_replace(self->plugin_settings, g_strdup(name), yaml_mapping_ref(own));
	}
	return TRUE;
}

static gboolean
read_chat(
	TickerConfig  *self,
	YamlMapping   *chat,
	const gchar   *origin,
	GError       **error
){
	static const gchar *keys[] = { "provider", "model", "effort", "permission", NULL };
	static const gchar *permissions[] = { "read", "changes", "all", NULL };

	if (!check_keys(chat, keys, "chat", origin, error))
		return FALSE;
	read_string(chat, "provider", &self->chat_provider, FALSE);
	read_string(chat, "model", &self->chat_model, FALSE);
	read_string(chat, "effort", &self->chat_effort, FALSE);
	read_string(chat, "permission", &self->chat_permission, FALSE);
	if (!g_strv_contains(permissions, self->chat_permission)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: chat.permission is read, changes or all, "
			"not '%s'", origin, self->chat_permission);
		return FALSE;
	}
	return TRUE;
}

/**
 * ticker_config_load:
 * @path: a configuration file; it need not exist
 * @error: return location for a %TICKER_ERROR_CONFIG error
 *
 * Reads a configuration file over the defaults. A missing file is the
 * default configuration (remembering @path); a malformed one is an error.
 *
 * Returns: (transfer full) (nullable): the configuration
 */
TickerConfig *
ticker_config_load(
	const gchar  *path,
	GError      **error
){
	static const gchar *top_keys[] = {
		"database", "base_currency", "theme", "demo", "user_agent", "providers", "cache", "plugins", "chat", NULL
	};
	g_autoptr(TickerConfig) self = NULL;
	g_autoptr(YamlNode) root_node = NULL;
	g_autofree gchar *dir = NULL;
	YamlMapping *root;
	YamlMapping *section;
	GError *cause;

	g_return_val_if_fail(path != NULL, NULL);

	self = ticker_config_new();
	g_free(self->path);
	self->path = expand_path(path);
	dir = g_path_get_dirname(self->path);
	g_free(self->fixture_directory);
	self->fixture_directory = g_build_filename(dir, "fixtures", NULL);

	cause = NULL;
	root_node = ticker_yaml_load_file(self->path, &cause);
	if (root_node == NULL) {
		if (g_error_matches(cause, TICKER_ERROR, TICKER_ERROR_NOT_FOUND)) {
			g_error_free(cause);
			return g_steal_pointer(&self);
		}
		config_error(error, cause);
		return NULL;
	}
	/* an empty document (only comments) is all defaults */
	if (yaml_node_get_node_type(root_node) == YAML_NODE_NULL)
		return g_steal_pointer(&self);
	root = ticker_yaml_as_mapping(root_node, self->path, "the configuration", &cause);
	if (root == NULL) {
		config_error(error, cause);
		return NULL;
	}
	if (!check_keys(root, top_keys, NULL, self->path, error))
		return NULL;

	read_string(root, "database", &self->database, TRUE);
	read_string(root, "base_currency", &self->base_currency, FALSE);
	read_string(root, "theme", &self->theme, FALSE);
	read_string(root, "user_agent", &self->user_agent, FALSE);
	if (!ticker_currency_is_valid(self->base_currency)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
			"%s: base_currency '%s' is not a currency code", self->path, self->base_currency);
		return NULL;
	}
	if (!ticker_yaml_boolean(root, "demo", &self->demo, self->path, &cause) && cause != NULL) {
		config_error(error, cause);
		return NULL;
	}

	section = ticker_yaml_mapping(root, "providers");
	if (section == NULL && ticker_yaml_member(root, "providers") != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: providers must be a mapping",
			self->path);
		return NULL;
	}
	if (section != NULL && !read_providers(self, section, self->path, error))
		return NULL;

	section = ticker_yaml_mapping(root, "cache");
	if (section == NULL && ticker_yaml_member(root, "cache") != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: cache must be a mapping",
			self->path);
		return NULL;
	}
	if (section != NULL && !read_cache(self, section, self->path, error))
		return NULL;

	section = ticker_yaml_mapping(root, "chat");
	if (section == NULL && ticker_yaml_member(root, "chat") != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: chat must be a mapping", self->path);
		return NULL;
	}
	if (section != NULL && !read_chat(self, section, self->path, error))
		return NULL;

	section = ticker_yaml_mapping(root, "plugins");
	if (section == NULL && ticker_yaml_member(root, "plugins") != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: plugins must be a mapping", self->path);
		return NULL;
	}
	if (section != NULL && !read_plugins(self, section, self->path, error))
		return NULL;
	return g_steal_pointer(&self);
}

/**
 * ticker_config_load_default:
 * @error: return location for a %TICKER_ERROR_CONFIG error
 *
 * Reads $XDG_CONFIG_HOME/libreticker/config.yaml, or the file named by
 * $LIBRETICKER_CONFIG when set.
 *
 * Returns: (transfer full) (nullable): the configuration
 */
TickerConfig *
ticker_config_load_default(
	GError **error
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	const gchar *env;

	env = g_getenv("LIBRETICKER_CONFIG");
	if (env != NULL && *env != '\0')
		return ticker_config_load(env, error);
	dir = ticker_config_default_dir();
	path = g_build_filename(dir, "config.yaml", NULL);
	return ticker_config_load(path, error);
}

/**
 * ticker_config_get_path:
 * @self: a configuration
 *
 * Returns: (transfer none): the file it was (or would be) read from
 */
const gchar *
ticker_config_get_path(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->path;
}

/**
 * ticker_config_get_database:
 * @self: a configuration
 *
 * Returns: (transfer none): the database path
 */
const gchar *
ticker_config_get_database(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->database;
}

/**
 * ticker_config_set_database:
 * @self: a configuration
 * @path: the database path, or ":memory:"
 *
 * Overrides the database path (the CLI's --database).
 */
void
ticker_config_set_database(
	TickerConfig *self,
	const gchar  *path
){
	g_return_if_fail(TICKER_IS_CONFIG(self));
	g_return_if_fail(path != NULL);

	g_free(self->database);
	self->database = expand_path(path);
}

/**
 * ticker_config_get_base_currency:
 * @self: a configuration
 *
 * Returns: (transfer none): the currency totals are shown in
 */
const gchar *
ticker_config_get_base_currency(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->base_currency;
}

/**
 * ticker_config_get_theme:
 * @self: a configuration
 *
 * Returns: (transfer none): the theme name
 */
const gchar *
ticker_config_get_theme(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->theme;
}

/**
 * ticker_config_set_theme:
 * @self: a configuration
 * @theme: a theme name
 *
 * Selects a theme for this session.
 */
void
ticker_config_set_theme(
	TickerConfig *self,
	const gchar  *theme
){
	g_return_if_fail(TICKER_IS_CONFIG(self));
	g_return_if_fail(theme != NULL);

	g_free(self->theme);
	self->theme = g_strdup(theme);
}

/**
 * ticker_config_get_demo:
 * @self: a configuration
 *
 * Returns: whether the synthetic demo market is served first
 */
gboolean
ticker_config_get_demo(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), FALSE);

	return self->demo;
}

/**
 * ticker_config_set_demo:
 * @self: a configuration
 * @demo: whether to serve the demo market first
 *
 * Turns the demo market on or off for this session (the CLI's --demo).
 */
void
ticker_config_set_demo(
	TickerConfig *self,
	gboolean      demo
){
	g_return_if_fail(TICKER_IS_CONFIG(self));

	self->demo = demo;
}

/**
 * ticker_config_get_fixture_directory:
 * @self: a configuration
 *
 * Returns: (transfer none): where the fixture provider reads its files
 */
const gchar *
ticker_config_get_fixture_directory(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->fixture_directory;
}

/**
 * ticker_config_get_user_agent:
 * @self: a configuration
 *
 * Returns: (transfer none): the HTTP User-Agent providers send
 */
const gchar *
ticker_config_get_user_agent(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return self->user_agent;
}

/*
 * default_order:
 * The plugins' providers, then the keyless providers, then every keyed
 * one with a key, then the user's own fixture files. Yahoo leads: it serves the most capabilities
 * without a key, and its dividend history is the base the others
 * complete. Keyed providers come before SEC because they add dividend
 * dates and fundamentals the keyless ones lack. Stooq is not in it: it
 * now answers clients that are not browsers with a JavaScript check.
 */
static GStrv
default_order(
	TickerConfig *self
){
	static const gchar * const keyed[] = { "fmp", "alphavantage", "tiingo", "finnhub" };
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	guint i;

	/* a plugin's providers lead: installed on purpose, they answer for what
	 * they know and leave the rest to the others */
	for (i = 0; i < self->plugin_providers->len; i++)
		g_strv_builder_add(builder, g_ptr_array_index(self->plugin_providers, i));
	g_strv_builder_add(builder, "yahoo");
	for (i = 0; i < G_N_ELEMENTS(keyed); i++) {
		g_autofree gchar *key = ticker_config_dup_secret(self, keyed[i]);

		if (key != NULL && *key != '\0')
			g_strv_builder_add(builder, keyed[i]);
	}
	/* stooq is left out: it now turns away clients that are not browsers */
	g_strv_builder_add(builder, "sec");
	g_strv_builder_add(builder, "fixture");
	return g_strv_builder_end(builder);
}

/**
 * ticker_config_get_provider_order:
 * @self: a configuration
 * @capability: one capability
 *
 * The providers to ask for @capability, in order: the per-capability list
 * when configured, else the configured default order, else the built-in
 * one (yahoo, every keyed provider with a key, sec, fixture); with
 * demo on, "demo" first.
 *
 * Returns: (transfer full): the provider names
 */
GStrv
ticker_config_get_provider_order(
	TickerConfig             *self,
	TickerProviderCapability  capability
){
	g_autoptr(GStrvBuilder) builder = NULL;
	g_auto(GStrv) fallback = NULL;
	GStrv source;
	gint index;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	index = capability_index(capability);
	g_return_val_if_fail(index >= 0, NULL);

	source = self->orders[index] != NULL ? self->orders[index] : self->order;
	if (source == NULL)
		source = fallback = default_order(self);
	builder = g_strv_builder_new();
	if (self->demo && (source == NULL || !g_strv_contains((const gchar * const *)source, "demo")))
		g_strv_builder_add(builder, "demo");
	for (i = 0; source != NULL && source[i] != NULL; i++)
		g_strv_builder_add(builder, source[i]);
	return g_strv_builder_end(builder);
}

/**
 * ticker_config_set_provider_order:
 * @self: a configuration
 * @capability: one capability, or %TICKER_PROVIDER_CAPABILITY_NONE for
 *   the default order
 * @providers: (array zero-terminated=1) (nullable): provider names;
 *   %NULL removes a per-capability override
 *
 * Sets a provider order for this session.
 */
void
ticker_config_set_provider_order(
	TickerConfig             *self,
	TickerProviderCapability  capability,
	const gchar * const      *providers
){
	gint index;

	g_return_if_fail(TICKER_IS_CONFIG(self));

	if (capability == TICKER_PROVIDER_CAPABILITY_NONE) {
		g_strfreev(self->order);
		self->order = g_strdupv((gchar **)providers);
		return;
	}
	index = capability_index(capability);
	g_return_if_fail(index >= 0);
	g_strfreev(self->orders[index]);
	self->orders[index] = g_strdupv((gchar **)providers);
}

/**
 * ticker_config_get_cache_ttl:
 * @self: a configuration
 * @capability: one capability
 *
 * Returns: seconds cached @capability data stays fresh (0: always fetch)
 */
gint64
ticker_config_get_cache_ttl(
	TickerConfig             *self,
	TickerProviderCapability  capability
){
	gint index;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), 0);

	index = capability_index(capability);
	g_return_val_if_fail(index >= 0, 0);
	return self->ttl[index];
}

/*
 * load_secrets:
 * Reads secrets.yaml beside the configuration, once. A file readable by
 * group or others is refused (and reported once): keys are credentials.
 */
static void
load_secrets(
	TickerConfig *self
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(YamlNode) root_node = NULL;
	g_autoptr(GError) error = NULL;
	YamlMapping *root;
	GStatBuf info;
	guint i;

	self->secrets_loaded = TRUE;
	self->secrets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	dir = g_path_get_dirname(self->path);
	path = g_build_filename(dir, "secrets.yaml", NULL);
	if (g_stat(path, &info) != 0)
		return;
	if ((info.st_mode & 077) != 0) {
		g_warning("ignoring %s: it is readable by other users; run 'chmod 600 %s'", path, path);
		return;
	}
	root_node = ticker_yaml_load_file(path, &error);
	root = root_node != NULL ? ticker_yaml_as_mapping(root_node, path, "secrets", &error) : NULL;
	if (root == NULL) {
		g_warning("ignoring %s: %s", path, error->message);
		return;
	}
	for (i = 0; i < yaml_mapping_get_size(root); i++) {
		const gchar *key;
		const gchar *value;

		key = yaml_mapping_get_key(root, i);
		value = ticker_yaml_string(root, key);
		if (value != NULL && *value != '\0')
			g_hash_table_insert(self->secrets, g_strdup(key), g_strdup(value));
	}
}

/**
 * ticker_config_dup_secret:
 * @self: a configuration
 * @provider: a provider name ("alphavantage")
 *
 * The API key of @provider: $LIBRETICKER_<PROVIDER>_KEY when set (the
 * name upper-cased, '-' as '_'), else its entry in secrets.yaml.
 *
 * Returns: (transfer full) (nullable): the key, or %NULL
 */
gchar *
ticker_config_dup_secret(
	TickerConfig *self,
	const gchar  *provider
){
	g_autofree gchar *upper = NULL;
	g_autofree gchar *variable = NULL;
	const gchar *env;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);
	g_return_val_if_fail(provider != NULL, NULL);

	upper = g_strdelimit(g_ascii_strup(provider, -1), "-.", '_');
	variable = g_strdup_printf("LIBRETICKER_%s_KEY", upper);
	env = g_getenv(variable);
	if (env != NULL && *env != '\0')
		return g_strdup(env);
	if (!self->secrets_loaded)
		load_secrets(self);
	return g_strdup(g_hash_table_lookup(self->secrets, provider));
}

/* appends a YAML flow list */
static void
append_list(
	GString             *out,
	const gchar * const *items
){
	guint i;

	g_string_append_c(out, '[');
	for (i = 0; items != NULL && items[i] != NULL; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", items[i]);
	g_string_append(out, "]\n");
}

/* appends a YAML scalar, quoted */
static void
append_quoted(
	GString     *out,
	const gchar *text
){
	const gchar *p;

	g_string_append_c(out, '"');
	for (p = text; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(out, '\\');
		g_string_append_c(out, *p);
	}
	g_string_append(out, "\"\n");
}

/* plugin names, alphabetically */
static gint
compare_names(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	(void)user_data;
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/**
 * ticker_config_to_yaml:
 * @self: a configuration
 *
 * The effective configuration as YAML (no secrets), as
 * `libreticker config show` prints it.
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_config_to_yaml(
	TickerConfig *self
){
	GString *out;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	out = g_string_new("# effective configuration (defaults included)\n");
	g_string_append_printf(out, "# read from %s\n", self->path);
	g_string_append(out, "database: ");
	append_quoted(out, self->database);
	g_string_append_printf(out, "base_currency: %s\n", self->base_currency);
	g_string_append(out, "theme: ");
	append_quoted(out, self->theme);
	g_string_append_printf(out, "demo: %s\n", self->demo ? "true" : "false");
	g_string_append(out, "user_agent: ");
	append_quoted(out, self->user_agent);
	g_string_append(out, "providers:\n  order: ");
	{
		g_auto(GStrv) fallback = self->order == NULL ? default_order(self) : NULL;

		append_list(out, (const gchar * const *)(self->order != NULL ? self->order : fallback));
	}
	g_string_append(out, "  fixture_directory: ");
	append_quoted(out, self->fixture_directory);
	for (i = 0; i < N_CAPABILITIES; i++) {
		if (self->orders[i] == NULL)
			continue;
		g_string_append_printf(out, "  %s: ", capability_key(capability_defaults[i].capability));
		append_list(out, (const gchar * const *)self->orders[i]);
	}
	g_string_append(out, "cache:\n");
	for (i = 0; i < N_CAPABILITIES; i++)
		g_string_append_printf(out, "  %s: %" G_GINT64_FORMAT "\n",
			capability_key(capability_defaults[i].capability), self->ttl[i]);

	/* what a new chat starts with */
	g_string_append(out, "chat:\n  provider: ");
	append_quoted(out, self->chat_provider);
	if (self->chat_model != NULL) {
		g_string_append(out, "  model: ");
		append_quoted(out, self->chat_model);
	}
	if (self->chat_effort != NULL) {
		g_string_append(out, "  effort: ");
		append_quoted(out, self->chat_effort);
	}
	g_string_append_printf(out, "  permission: %s\n", self->chat_permission);

	/* plugins, each plugin's settings as scalars or lists of them */
	g_string_append_printf(out, "plugins:\n  enabled: %s\n  directories: ", self->plugins_enabled ? "true" : "false");
	append_list(out, (const gchar * const *)self->plugin_directories);
	g_string_append(out, "  disabled: ");
	append_list(out, (const gchar * const *)self->disabled_plugins);
	if (g_hash_table_size(self->plugin_settings) > 0) {
		g_autofree const gchar **names = (const gchar **)g_hash_table_get_keys_as_array(self->plugin_settings, NULL);
		guint n;

		g_qsort_with_data(names, (gint)g_strv_length((gchar **)names), sizeof(gchar *), compare_names, NULL);
		g_string_append(out, "  settings:\n");
		for (n = 0; names[n] != NULL; n++) {
			YamlMapping *settings = g_hash_table_lookup(self->plugin_settings, names[n]);

			g_string_append_printf(out, "    %s:\n", names[n]);
			for (i = 0; i < yaml_mapping_get_size(settings); i++) {
				const gchar *key = yaml_mapping_get_key(settings, i);
				g_auto(GStrv) values = ticker_yaml_strv(settings, key);

				g_string_append_printf(out, "      %s: ", key);
				if (ticker_yaml_sequence(settings, key) != NULL)
					append_list(out, (const gchar * const *)values);
				else
					append_quoted(out, values != NULL && values[0] != NULL ? values[0] : "");
			}
		}
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_config_get_plugins_enabled:
 * @self: a configuration
 *
 * Returns: whether provider plugins are loaded (plugins.enabled)
 */
gboolean
ticker_config_get_plugins_enabled(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), FALSE);

	return self->plugins_enabled;
}

/**
 * ticker_config_set_plugins_enabled:
 * @self: a configuration
 * @enabled: whether provider plugins are loaded
 *
 * Sets plugins.enabled.
 */
void
ticker_config_set_plugins_enabled(
	TickerConfig *self,
	gboolean      enabled
){
	g_return_if_fail(TICKER_IS_CONFIG(self));

	self->plugins_enabled = enabled != FALSE;
}

/**
 * ticker_config_get_plugin_directories:
 * @self: a configuration
 *
 * Returns: (transfer none): the directories plugins.directories adds,
 *   searched before the default ones
 */
const gchar * const *
ticker_config_get_plugin_directories(
	TickerConfig *self
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	return (const gchar * const *)self->plugin_directories;
}

/**
 * ticker_config_set_plugin_directories:
 * @self: a configuration
 * @directories: (array zero-terminated=1) (nullable): the directories
 *
 * Sets plugins.directories.
 */
void
ticker_config_set_plugin_directories(
	TickerConfig        *self,
	const gchar * const *directories
){
	g_return_if_fail(TICKER_IS_CONFIG(self));

	g_strfreev(self->plugin_directories);
	self->plugin_directories = directories != NULL ? g_strdupv((gchar **)directories) : g_new0(gchar *, 1);
}

/**
 * ticker_config_plugin_is_disabled:
 * @self: a configuration
 * @name: a plugin's name
 *
 * Returns: whether plugins.disabled names it
 */
gboolean
ticker_config_plugin_is_disabled(
	TickerConfig *self,
	const gchar  *name
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), FALSE);

	return name != NULL && g_strv_contains((const gchar * const *)self->disabled_plugins, name);
}

/**
 * ticker_config_dup_plugin_setting:
 * @self: a configuration
 * @plugin: a plugin's name
 * @key: a key of its settings
 *
 * A scalar of plugins.settings.PLUGIN.
 *
 * Returns: (transfer full) (nullable): the value as text, or %NULL
 */
gchar *
ticker_config_dup_plugin_setting(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key
){
	YamlMapping *settings;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);
	g_return_val_if_fail(plugin != NULL && key != NULL, NULL);

	settings = g_hash_table_lookup(self->plugin_settings, plugin);
	return settings != NULL ? g_strdup(ticker_yaml_string(settings, key)) : NULL;
}

/**
 * ticker_config_dup_plugin_setting_strv:
 * @self: a configuration
 * @plugin: a plugin's name
 * @key: a key of its settings
 *
 * A list of plugins.settings.PLUGIN (a single scalar is a list of one).
 *
 * Returns: (transfer full) (nullable) (array zero-terminated=1): the
 *   values, or %NULL when the key is absent
 */
GStrv
ticker_config_dup_plugin_setting_strv(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key
){
	YamlMapping *settings;

	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);
	g_return_val_if_fail(plugin != NULL && key != NULL, NULL);

	settings = g_hash_table_lookup(self->plugin_settings, plugin);
	if (settings == NULL || ticker_yaml_member(settings, key) == NULL)
		return NULL;
	return ticker_yaml_strv(settings, key);
}

/**
 * ticker_config_set_plugin_setting:
 * @self: a configuration
 * @plugin: a plugin's name
 * @key: a key of its settings
 * @value: (nullable): the value; %NULL removes it
 *
 * Sets one scalar of plugins.settings.PLUGIN.
 */
void
ticker_config_set_plugin_setting(
	TickerConfig *self,
	const gchar  *plugin,
	const gchar  *key,
	const gchar  *value
){
	YamlMapping *settings;

	g_return_if_fail(TICKER_IS_CONFIG(self));
	g_return_if_fail(plugin != NULL && key != NULL);

	settings = g_hash_table_lookup(self->plugin_settings, plugin);
	if (settings == NULL) {
		settings = yaml_mapping_new();
		g_hash_table_replace(self->plugin_settings, g_strdup(plugin), settings);
	}
	if (value == NULL)
		yaml_mapping_remove_member(settings, key);
	else
		yaml_mapping_set_string_member(settings, key, value);
}

/**
 * ticker_config_add_plugin_provider:
 * @self: a configuration
 * @name: a provider a plugin added
 *
 * Puts @name first in the built-in default order (after those added
 * before it). A configured providers.order is left as written: it names
 * plugin providers where they should go.
 */
void
ticker_config_add_plugin_provider(
	TickerConfig *self,
	const gchar  *name
){
	guint i;

	g_return_if_fail(TICKER_IS_CONFIG(self));
	g_return_if_fail(name != NULL);

	for (i = 0; i < self->plugin_providers->len; i++)
		if (g_strcmp0(g_ptr_array_index(self->plugin_providers, i), name) == 0)
			return;
	g_ptr_array_add(self->plugin_providers, g_strdup(name));
}

/**
 * ticker_config_get_chat_default:
 * @self: a configuration
 * @key: "provider", "model", "effort" or "permission"
 *
 * What a new chat session starts with (the chat section).
 *
 * Returns: (transfer none) (nullable): the value, %NULL when unset
 */
const gchar *
ticker_config_get_chat_default(
	TickerConfig *self,
	const gchar  *key
){
	g_return_val_if_fail(TICKER_IS_CONFIG(self), NULL);

	if (g_strcmp0(key, "provider") == 0)
		return self->chat_provider;
	if (g_strcmp0(key, "model") == 0)
		return self->chat_model;
	if (g_strcmp0(key, "effort") == 0)
		return self->chat_effort;
	if (g_strcmp0(key, "permission") == 0)
		return self->chat_permission;
	return NULL;
}
