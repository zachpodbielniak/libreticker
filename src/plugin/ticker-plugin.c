/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-plugin.c - finding, loading and registering provider plugins (see
 * ticker-plugin.h).
 *
 * Loading a plugin is: open the module, find ticker_plugin_info, check its
 * API version and name, skip it if disabled, then call its register
 * function. A plugin that registered stays loaded for the life of the
 * process (its GTypes cannot be unregistered); one that failed or is
 * disabled is closed again. Every outcome is kept as a TickerPlugin with a
 * state and a message, so "plugin list" can say why a plugin is not in use.
 */

#include <string.h>

#include "ticker.h"

#ifndef TICKER_PLUGIN_DIR
#define TICKER_PLUGIN_DIR "/usr/local/lib64/libreticker/plugins"
#endif

G_DEFINE_ENUM_TYPE(TickerPluginState, ticker_plugin_state,
	G_DEFINE_ENUM_VALUE(TICKER_PLUGIN_LOADED, "loaded"),
	G_DEFINE_ENUM_VALUE(TICKER_PLUGIN_DISABLED, "disabled"),
	G_DEFINE_ENUM_VALUE(TICKER_PLUGIN_FAILED, "failed"),
	G_DEFINE_ENUM_VALUE(TICKER_PLUGIN_SHADOWED, "shadowed"))

struct _TickerPlugin
{
	GObject parent_instance;

	gchar             *name;
	gchar             *description;
	gchar             *version;
	gchar             *path;
	TickerPluginState  state;
	gchar             *message;
	TickerConfig      *config;
	GPtrArray         *providers;   /* TickerProvider */
};

G_DEFINE_FINAL_TYPE(TickerPlugin, ticker_plugin, G_TYPE_OBJECT)

static void
ticker_plugin_dispose(
	GObject *object
){
	TickerPlugin *self = TICKER_PLUGIN(object);

	g_clear_object(&self->config);
	g_ptr_array_set_size(self->providers, 0);

	G_OBJECT_CLASS(ticker_plugin_parent_class)->dispose(object);
}

static void
ticker_plugin_finalize(
	GObject *object
){
	TickerPlugin *self = TICKER_PLUGIN(object);

	g_free(self->name);
	g_free(self->description);
	g_free(self->version);
	g_free(self->path);
	g_free(self->message);
	g_ptr_array_unref(self->providers);

	G_OBJECT_CLASS(ticker_plugin_parent_class)->finalize(object);
}

static void
ticker_plugin_class_init(
	TickerPluginClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_plugin_dispose;
	G_OBJECT_CLASS(klass)->finalize = ticker_plugin_finalize;
}

static void
ticker_plugin_init(
	TickerPlugin *self
){
	self->providers = g_ptr_array_new_with_free_func(g_object_unref);
	self->state = TICKER_PLUGIN_FAILED;
}

/* a plugin name: lower case letters, digits and '-', starting with a letter */
static gboolean
name_is_valid(
	const gchar *name
){
	const gchar *p;

	if (name == NULL || !g_ascii_islower(*name))
		return FALSE;
	for (p = name; *p != '\0'; p++)
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '-')
			return FALSE;
	return p - name <= 64;
}

/* a failed plugin, named after its file until its info is read */
static TickerPlugin *
failed(
	TickerPlugin *self,
	gchar        *message
){
	self->state = TICKER_PLUGIN_FAILED;
	g_free(self->message);
	self->message = message;
	g_ptr_array_set_size(self->providers, 0);
	return self;
}

/**
 * ticker_plugin_load:
 * @path: a plugin's shared object
 * @config: the configuration (plugins.disabled, its settings)
 *
 * Loads and registers one plugin. Never fails outright: what went wrong is
 * the plugin's state (%TICKER_PLUGIN_FAILED, %TICKER_PLUGIN_DISABLED) and
 * message.
 *
 * Returns: (transfer full): the plugin
 */
TickerPlugin *
ticker_plugin_load(
	const gchar  *path,
	TickerConfig *config
){
	TickerPlugin *self;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *base = NULL;
	const TickerPluginInfo *info = NULL;
	GModule *module;

	g_return_val_if_fail(path != NULL, NULL);
	g_return_val_if_fail(TICKER_IS_CONFIG(config), NULL);

	self = g_object_new(TICKER_TYPE_PLUGIN, NULL);
	self->path = g_strdup(path);
	self->config = g_object_ref(config);
	base = g_path_get_basename(path);
	self->name = g_strdup(base);

	/* the module and its info */
	module = g_module_open_full(path, G_MODULE_BIND_LOCAL, &error);
	if (module == NULL)
		return failed(self, g_strdup(error->message));
	if (!g_module_symbol(module, "ticker_plugin_info", (gpointer *)&info) || info == NULL) {
		g_module_close(module);
		return failed(self, g_strdup("not a libreticker plugin: it exports no ticker_plugin_info"));
	}
	if (info->api_version != TICKER_PLUGIN_API_VERSION) {
		g_autofree gchar *message = g_strdup_printf("built for plugin API %u, this is %u: rebuild it",
			info->api_version, TICKER_PLUGIN_API_VERSION);

		g_module_close(module);
		return failed(self, g_steal_pointer(&message));
	}
	if (!name_is_valid(info->name) || info->register_plugin == NULL) {
		g_module_close(module);
		return failed(self, g_strdup("its info is incomplete: a name of lower case letters, digits and '-', "
			"and a register function"));
	}
	g_free(self->name);
	self->name = g_strdup(info->name);
	self->description = g_strdup(info->description);
	self->version = g_strdup(info->version);

	/* disabled: known, not registered */
	if (ticker_config_plugin_is_disabled(config, self->name)) {
		g_module_close(module);
		self->state = TICKER_PLUGIN_DISABLED;
		self->message = g_strdup("disabled by plugins.disabled");
		return self;
	}

	/* registered: it stays for good, its types with it */
	if (!info->register_plugin(self, &error)) {
		g_autofree gchar *message = g_strdup_printf("did not register: %s",
			error != NULL ? error->message : "no reason given");

		g_module_close(module);
		return failed(self, g_steal_pointer(&message));
	}
	if (self->providers->len == 0) {
		g_module_close(module);
		return failed(self, g_strdup("registered no provider"));
	}
	g_module_make_resident(module);
	self->state = TICKER_PLUGIN_LOADED;
	self->message = g_strdup_printf("%u provider%s", self->providers->len, self->providers->len == 1 ? "" : "s");
	return self;
}

/**
 * ticker_plugin_dup_search_path:
 * @config: the configuration
 *
 * The directories plugins are looked for in, in order:
 * $LIBRETICKER_PLUGIN_PATH, plugins.directories,
 * $XDG_DATA_HOME/libreticker/plugins, and the system directory.
 *
 * Returns: (transfer full): the directories
 */
GStrv
ticker_plugin_dup_search_path(
	TickerConfig *config
){
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	const gchar *env = g_getenv("LIBRETICKER_PLUGIN_PATH");
	const gchar *system = g_getenv("LIBRETICKER_PLUGIN_SYSTEM_DIR");

	g_return_val_if_fail(TICKER_IS_CONFIG(config), NULL);

	if (env != NULL && *env != '\0') {
		g_auto(GStrv) parts = g_strsplit(env, G_SEARCHPATH_SEPARATOR_S, -1);
		guint i;

		for (i = 0; parts[i] != NULL; i++)
			if (*parts[i] != '\0')
				g_strv_builder_add(builder, parts[i]);
	}
	g_strv_builder_addv(builder, (const gchar **)ticker_config_get_plugin_directories(config));
	g_strv_builder_take(builder, g_build_filename(g_get_user_data_dir(), "libreticker", "plugins", NULL));
	g_strv_builder_add(builder, system != NULL ? system : TICKER_PLUGIN_DIR);
	return g_strv_builder_end(builder);
}

/* the shared objects of a directory, by name; none if it does not exist */
static GPtrArray *
plugin_files(
	const gchar *directory
){
	GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GDir) dir = g_dir_open(directory, 0, NULL);
	const gchar *name;

	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		if (g_str_has_suffix(name, "." G_MODULE_SUFFIX))
			g_ptr_array_add(files, g_build_filename(directory, name, NULL));
	g_ptr_array_sort_values(files, (GCompareFunc)g_strcmp0);
	return files;
}

/**
 * ticker_plugin_discover:
 * @config: the configuration
 *
 * Loads every plugin on the search path (ticker_plugin_dup_search_path()),
 * unless plugins.enabled is off. A plugin whose name an earlier one already
 * took is %TICKER_PLUGIN_SHADOWED and its register function is not called.
 *
 * Returns: (transfer full) (element-type TickerPlugin): every plugin
 *   found, whatever became of it
 */
GPtrArray *
ticker_plugin_discover(
	TickerConfig *config
){
	GPtrArray *plugins = g_ptr_array_new_with_free_func(g_object_unref);
	g_autoptr(GHashTable) files_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GHashTable) names_taken = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_auto(GStrv) path = NULL;
	guint i;
	guint j;

	g_return_val_if_fail(TICKER_IS_CONFIG(config), plugins);

	if (!g_module_supported() || !ticker_config_get_plugins_enabled(config))
		return plugins;
	path = ticker_plugin_dup_search_path(config);
	for (i = 0; path[i] != NULL; i++) {
		g_autoptr(GPtrArray) files = plugin_files(path[i]);

		for (j = 0; j < files->len; j++) {
			const gchar *file = g_ptr_array_index(files, j);
			g_autofree gchar *base = g_path_get_basename(file);
			TickerPlugin *plugin;

			/* the same file name in a later directory is not even opened:
			 * a user's build overrides the installed one */
			if (!g_hash_table_add(files_seen, g_strdup(base))) {
				plugin = g_object_new(TICKER_TYPE_PLUGIN, NULL);
				plugin->name = g_strdup(base);
				plugin->path = g_strdup(file);
				plugin->config = g_object_ref(config);
				plugin->state = TICKER_PLUGIN_SHADOWED;
				plugin->message = g_strdup("an earlier directory has a plugin file of this name");
				g_ptr_array_add(plugins, plugin);
				continue;
			}

			plugin = ticker_plugin_load(file, config);
			if (plugin->state == TICKER_PLUGIN_FAILED) {
				g_warning("plugin %s: %s", file, plugin->message);
			} else if (!g_hash_table_add(names_taken, g_strdup(plugin->name))) {
				/* registered under a name already taken: its providers are dropped */
				g_ptr_array_set_size(plugin->providers, 0);
				plugin->state = TICKER_PLUGIN_SHADOWED;
				g_free(plugin->message);
				plugin->message = g_strdup("an earlier plugin has this name");
			}
			g_ptr_array_add(plugins, plugin);
		}
	}
	return plugins;
}

/**
 * ticker_plugin_get_name:
 * @self: a plugin
 *
 * Returns: (transfer none): its name (its file name if it could not be read)
 */
const gchar *
ticker_plugin_get_name(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->name;
}

/**
 * ticker_plugin_get_description:
 * @self: a plugin
 *
 * Returns: (transfer none) (nullable): what it provides
 */
const gchar *
ticker_plugin_get_description(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->description;
}

/**
 * ticker_plugin_get_version:
 * @self: a plugin
 *
 * Returns: (transfer none) (nullable): its own version
 */
const gchar *
ticker_plugin_get_version(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->version;
}

/**
 * ticker_plugin_get_path:
 * @self: a plugin
 *
 * Returns: (transfer none): the file it was loaded from
 */
const gchar *
ticker_plugin_get_path(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->path;
}

/**
 * ticker_plugin_get_state:
 * @self: a plugin
 *
 * Returns: what became of it
 */
TickerPluginState
ticker_plugin_get_state(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), TICKER_PLUGIN_FAILED);

	return self->state;
}

/**
 * ticker_plugin_get_message:
 * @self: a plugin
 *
 * Returns: (transfer none) (nullable): why it is in its state, or what it
 *   registered
 */
const gchar *
ticker_plugin_get_message(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->message;
}

/**
 * ticker_plugin_get_config:
 * @self: a plugin
 *
 * For a register function: the configuration, e.g. for secrets
 * (ticker_config_dup_secret()) or the user agent.
 *
 * Returns: (transfer none): the configuration
 */
TickerConfig *
ticker_plugin_get_config(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->config;
}

/**
 * ticker_plugin_add_provider:
 * @self: a plugin, in its register function
 * @provider: a provider; its name must be unique among all providers
 *
 * Offers a provider. It goes first in the default provider order; an
 * explicit providers.order names it where it should go.
 */
void
ticker_plugin_add_provider(
	TickerPlugin   *self,
	TickerProvider *provider
){
	g_return_if_fail(TICKER_IS_PLUGIN(self));
	g_return_if_fail(TICKER_IS_PROVIDER(provider));

	g_ptr_array_add(self->providers, g_object_ref(provider));
}

/**
 * ticker_plugin_get_providers:
 * @self: a plugin
 *
 * Returns: (transfer none) (element-type TickerProvider): the providers it
 *   added
 */
GPtrArray *
ticker_plugin_get_providers(
	TickerPlugin *self
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return self->providers;
}

/**
 * ticker_plugin_dup_setting:
 * @self: a plugin
 * @key: a key of its settings
 *
 * A scalar of plugins.settings.NAME in the configuration.
 *
 * Returns: (transfer full) (nullable): the value, or %NULL
 */
gchar *
ticker_plugin_dup_setting(
	TickerPlugin *self,
	const gchar  *key
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return ticker_config_dup_plugin_setting(self->config, self->name, key);
}

/**
 * ticker_plugin_dup_setting_strv:
 * @self: a plugin
 * @key: a key of its settings
 *
 * A list of plugins.settings.NAME in the configuration.
 *
 * Returns: (transfer full) (nullable) (array zero-terminated=1): the
 *   values, or %NULL when absent
 */
GStrv
ticker_plugin_dup_setting_strv(
	TickerPlugin *self,
	const gchar  *key
){
	g_return_val_if_fail(TICKER_IS_PLUGIN(self), NULL);

	return ticker_config_dup_plugin_setting_strv(self->config, self->name, key);
}
