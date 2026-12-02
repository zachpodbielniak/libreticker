/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-strategy.c - the strategy type, its YAML and the catalogue.
 *
 * A strategy file:
 *
 *   name: 30-30-30-10
 *   label: "..."
 *   rebalance: annual          # never, monthly, quarterly, annual, band
 *   band: 5                    # percent points, for rebalance: band
 *   drip: true                 # dividends buy more shares
 *   initial: 100000            # what goes in at the start
 *   monthly: 1000              # every month (negative: a withdrawal)
 *   cash_yield: 4              # percent a year (or 0.04)
 *   sleeves:
 *     - { name: Funds, weight: 30, selector: "tag:etf", holds: [SCHD, VIG] }
 *
 * Weights are percentages (30) or fractions (0.3) and add up to 100%.
 * "holds" says what a backtest buys for a sleeve; without it, the symbols
 * its selector names (those tagged, or those listed).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <glib/gstdio.h>

#include "ticker.h"
#include "../config/ticker-catalog-private.h"
#include "ticker-strategy-private.h"

G_DEFINE_ENUM_TYPE(TickerRebalance, ticker_rebalance,
	G_DEFINE_ENUM_VALUE(TICKER_REBALANCE_NEVER, "never"),
	G_DEFINE_ENUM_VALUE(TICKER_REBALANCE_MONTHLY, "monthly"),
	G_DEFINE_ENUM_VALUE(TICKER_REBALANCE_QUARTERLY, "quarterly"),
	G_DEFINE_ENUM_VALUE(TICKER_REBALANCE_ANNUAL, "annual"),
	G_DEFINE_ENUM_VALUE(TICKER_REBALANCE_BAND, "band"))

G_DEFINE_BOXED_TYPE(TickerStrategy, ticker_strategy, ticker_strategy_ref, ticker_strategy_unref)

static void
target_free(
	gpointer data
){
	TickerTarget *target = data;

	g_free(target->sleeve);
	g_free(target->selector);
	g_free(target);
}

/**
 * ticker_strategy_new:
 * @name: its name
 *
 * A strategy without sleeves: annual rebalancing, dividends reinvested,
 * 100,000 at the start, nothing monthly, cash at 4% a year.
 *
 * Returns: (transfer full): the strategy
 */
TickerStrategy *
ticker_strategy_new(
	const gchar *name
){
	TickerStrategy *self;

	g_return_val_if_fail(name != NULL, NULL);

	self = g_new0(TickerStrategy, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->name = g_strdup(name);
	self->targets = g_ptr_array_new_with_free_func(target_free);
	self->holds = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
	self->rebalance = TICKER_REBALANCE_ANNUAL;
	self->band = 5;
	self->drip = TRUE;
	self->initial = 100000;
	self->monthly = 0;
	self->cash_yield = 0.04;
	self->origin = g_strdup("(new)");
	return self;
}

/**
 * ticker_strategy_ref:
 * @self: a strategy
 *
 * Returns: (transfer full): @self
 */
TickerStrategy *
ticker_strategy_ref(
	TickerStrategy *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_strategy_unref:
 * @self: a strategy
 *
 * Drops a reference.
 */
void
ticker_strategy_unref(
	TickerStrategy *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->label);
	g_ptr_array_unref(self->targets);
	g_ptr_array_unref(self->holds);
	g_free(self->origin);
	g_free(self);
}

/**
 * ticker_strategy_add_sleeve:
 * @self: a strategy
 * @sleeve: the sleeve's name
 * @weight: its share, a fraction
 * @selector: which securities belong to it
 * @holds: (nullable) (array zero-terminated=1): what a backtest buys for it
 *
 * Appends a sleeve.
 */
void
ticker_strategy_add_sleeve(
	TickerStrategy      *self,
	const gchar         *sleeve,
	gdouble              weight,
	const gchar         *selector,
	const gchar * const *holds
){
	TickerTarget *target;
	GStrvBuilder *builder;
	guint i;

	g_return_if_fail(self != NULL && sleeve != NULL && selector != NULL);

	target = g_new0(TickerTarget, 1);
	target->sleeve = g_strdup(sleeve);
	target->weight = weight;
	target->selector = g_strdup(selector);
	g_ptr_array_add(self->targets, target);
	builder = g_strv_builder_new();
	for (i = 0; holds != NULL && holds[i] != NULL; i++) {
		g_autofree gchar *symbol = g_strstrip(g_ascii_strup(holds[i], -1));

		if (*symbol != '\0')
			g_strv_builder_add(builder, symbol);
	}
	g_ptr_array_add(self->holds, g_strv_builder_end(builder));
	g_strv_builder_unref(builder);
}

/* a weight or yield: percent above 1, else a fraction */
static gdouble
fraction(
	gdouble value
){
	return value > 1 ? value / 100 : value;
}

/* checks the sleeves: names, selectors, weights adding up to 100% */
static gboolean
check(
	const TickerStrategy  *self,
	GError               **error
){
	gdouble total = 0;
	guint rest = 0;
	guint i;
	guint j;

	if (self->targets->len == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "strategy %s has no sleeves", self->name);
		return FALSE;
	}
	for (i = 0; i < self->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(self->targets, i);

		if (!ticker_selector_is_valid(target->selector, error)) {
			g_prefix_error(error, "strategy %s, sleeve %s: ", self->name, target->sleeve);
			return FALSE;
		}
		if (!(target->weight >= 0 && target->weight <= 1)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
				"strategy %s, sleeve %s: a weight is between 0 and 100%%", self->name, target->sleeve);
			return FALSE;
		}
		for (j = 0; j < i; j++)
			if (g_ascii_strcasecmp(((TickerTarget *)g_ptr_array_index(self->targets, j))->sleeve,
					target->sleeve) == 0) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "strategy %s has two sleeves named %s",
					self->name, target->sleeve);
				return FALSE;
			}
		if (g_strcmp0(target->selector, "rest") == 0)
			rest++;
		total += target->weight;
	}
	if (rest > 1) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "strategy %s has two rest sleeves", self->name);
		return FALSE;
	}
	if (fabs(total - 1) > 0.0001) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
			"strategy %s: the sleeves' weights add up to %.4g%%, not 100%%", self->name, total * 100);
		return FALSE;
	}
	if (self->rebalance == TICKER_REBALANCE_BAND && !(self->band > 0)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "strategy %s: a band rebalance needs a band above 0",
			self->name);
		return FALSE;
	}
	if (!(self->initial >= 0) || !isfinite(self->monthly) || !(self->cash_yield > -1 && self->cash_yield < 1)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
			"strategy %s: initial must be 0 or more, cash_yield a rate under 100%%", self->name);
		return FALSE;
	}
	return TRUE;
}

static TickerStrategy *
from_mapping(
	YamlMapping  *map,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	g_autoptr(TickerStrategy) self = NULL;
	const gchar *name = ticker_yaml_string(map, "name");
	YamlSequence *sleeves = ticker_yaml_sequence(map, "sleeves");
	gint rebalance;
	gdouble number;
	gboolean flag;
	guint i;

	if (name == NULL || *name == '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: a strategy needs a name", origin);
		return NULL;
	}
	self = ticker_strategy_new(name);
	g_free(self->origin);
	self->origin = g_strdup(origin);
	self->builtin = builtin;
	self->label = g_strdup(ticker_yaml_string(map, "label"));

	rebalance = self->rebalance;
	if (!ticker_yaml_enum(map, "rebalance", TICKER_TYPE_REBALANCE, &rebalance, origin, error) &&
	    error != NULL && *error != NULL)
		return NULL;
	self->rebalance = rebalance;
	if (ticker_yaml_double(map, "band", &number, origin, NULL))
		self->band = number;
	if (ticker_yaml_boolean(map, "drip", &flag, origin, NULL))
		self->drip = flag;
	if (ticker_yaml_double(map, "initial", &number, origin, NULL))
		self->initial = number;
	if (ticker_yaml_double(map, "monthly", &number, origin, NULL))
		self->monthly = number;
	if (ticker_yaml_double(map, "cash_yield", &number, origin, NULL))
		self->cash_yield = fraction(number);

	for (i = 0; sleeves != NULL && i < yaml_sequence_get_length(sleeves); i++) {
		YamlMapping *sleeve = yaml_sequence_get_mapping_element(sleeves, i);
		const gchar *sleeve_name = sleeve != NULL ? ticker_yaml_string(sleeve, "name") : NULL;
		const gchar *selector = sleeve != NULL ? ticker_yaml_string(sleeve, "selector") : NULL;
		g_auto(GStrv) holds = sleeve != NULL ? ticker_yaml_strv(sleeve, "holds") : NULL;
		gdouble weight = -1;

		if (sleeve != NULL && !ticker_yaml_double(sleeve, "weight", &weight, origin, NULL))
			weight = -1;
		if (sleeve_name == NULL || selector == NULL || weight < 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
				"%s: sleeve %u needs a name, a weight and a selector", origin, i + 1);
			return NULL;
		}
		/* a weight above 1 is percent; 1 or less a fraction (1% is 0.01) */
		ticker_strategy_add_sleeve(self, sleeve_name, fraction(weight), selector, (const gchar * const *)holds);
	}
	if (!check(self, error)) {
		g_prefix_error(error, "%s: ", origin);
		return NULL;
	}
	return g_steal_pointer(&self);
}

/**
 * ticker_strategy_new_from_yaml:
 * @yaml: a strategy in YAML
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_CONFIG error
 *
 * Returns: (transfer full) (nullable): the strategy
 */
TickerStrategy *
ticker_strategy_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlNode) root = NULL;
	YamlMapping *map;

	g_return_val_if_fail(yaml != NULL && origin != NULL, NULL);

	root = ticker_yaml_load_data(yaml, -1, origin, error);
	if (root == NULL)
		return NULL;
	map = ticker_yaml_as_mapping(root, origin, "a strategy", error);
	return map != NULL ? from_mapping(map, origin, FALSE, error) : NULL;
}

static gpointer
load_one(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	return from_mapping(root, origin, builtin, error);
}

static const gchar *
name_of(
	gpointer item
){
	return ((TickerStrategy *)item)->name;
}

GPtrArray *
ticker_strategies_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("strategies", user_dir, load_one, name_of, (GDestroyNotify)ticker_strategy_unref,
		problems);
}

/**
 * ticker_strategy_resolve:
 * @self: a strategy
 * @collections: the collections (for tag selectors)
 * @issues: (element-type utf8) (nullable): where what cannot be bought is noted
 *
 * What a backtest buys for each sleeve: its "holds", else the symbols its
 * selector names (those with its tags, or those listed). A cash sleeve
 * buys nothing (it is cash); a sleeve that names nothing is held as cash,
 * with an issue.
 *
 * Returns: (transfer full) (element-type GStrv): per sleeve, its symbols
 */
GPtrArray *
ticker_strategy_resolve(
	const TickerStrategy *self,
	TickerCollections    *collections,
	GPtrArray            *issues
){
	GPtrArray *sleeves;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	sleeves = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
	for (i = 0; i < self->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(self->targets, i);
		GStrv holds = g_ptr_array_index(self->holds, i);
		g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
		g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		GStrv symbols;
		guint j;

		if (holds != NULL && holds[0] != NULL) {
			g_ptr_array_add(sleeves, g_strdupv(holds));
			continue;
		}
		if (g_str_has_prefix(target->selector, "symbols:")) {
			g_auto(GStrv) listed = g_strsplit(target->selector + 8, ",", -1);

			for (j = 0; listed[j] != NULL; j++) {
				gchar *symbol = g_strstrip(g_ascii_strup(listed[j], -1));

				if (*symbol != '\0' && g_hash_table_add(seen, symbol))
					g_strv_builder_add(builder, symbol);
				else if (*symbol == '\0')
					g_free(symbol);
			}
		} else if (g_str_has_prefix(target->selector, "tag:") && collections != NULL) {
			g_auto(GStrv) tags = g_strsplit(target->selector + 4, ",", -1);

			for (j = 0; tags[j] != NULL; j++) {
				g_auto(GStrv) tagged = ticker_collections_symbols_tagged(collections, g_strstrip(tags[j]));
				guint k;

				for (k = 0; tagged[k] != NULL; k++)
					if (g_hash_table_add(seen, g_strdup(tagged[k])))
						g_strv_builder_add(builder, tagged[k]);
			}
		}
		symbols = g_strv_builder_end(builder);
		if (symbols[0] == NULL && g_strcmp0(target->selector, "cash") != 0 && issues != NULL)
			g_ptr_array_add(issues, g_strdup_printf("sleeve %s names no security (%s): it is held as cash; give it "
				"holds, or tag some securities", target->sleeve, target->selector));
		g_ptr_array_add(sleeves, symbols);
	}
	return sleeves;
}

/* ---------------------------------------------------------------------------
 * Strategies of one's own
 * ------------------------------------------------------------------------- */

static void
append_string(
	GString     *out,
	const gchar *text
){
	g_autoptr(LqlValue) value = lql_value_new_string(text);
	g_autofree gchar *json = lql_value_to_json(value);

	g_string_append(out, json);
}

/**
 * ticker_strategy_to_yaml:
 * @self: a strategy
 *
 * Returns: (transfer full): the strategy as a YAML file
 */
gchar *
ticker_strategy_to_yaml(
	const TickerStrategy *self
){
	GString *out;
	gchar number[G_ASCII_DTOSTR_BUF_SIZE];
	guint i;
	guint j;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new("# SPDX-License-Identifier: AGPL-3.0-or-later\nname: ");
	append_string(out, self->name);
	g_string_append_c(out, '\n');
	if (self->label != NULL) {
		g_string_append(out, "label: ");
		append_string(out, self->label);
		g_string_append_c(out, '\n');
	}
	g_string_append_printf(out, "rebalance: %s\n", ticker_enum_to_nick(TICKER_TYPE_REBALANCE, self->rebalance));
	g_string_append_printf(out, "band: %s\n", g_ascii_formatd(number, sizeof(number), "%.10g", self->band));
	g_string_append_printf(out, "drip: %s\n", self->drip ? "true" : "false");
	g_string_append_printf(out, "initial: %s\n", g_ascii_formatd(number, sizeof(number), "%.10g", self->initial));
	g_string_append_printf(out, "monthly: %s\n", g_ascii_formatd(number, sizeof(number), "%.10g", self->monthly));
	/* always as a fraction: a percent of 1 or less would read as one */
	g_string_append_printf(out, "cash_yield: %s\n", g_ascii_formatd(number, sizeof(number), "%.10g", self->cash_yield));
	g_string_append(out, "sleeves:\n");
	for (i = 0; i < self->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(self->targets, i);
		GStrv holds = g_ptr_array_index(self->holds, i);

		g_string_append(out, "  - name: ");
		append_string(out, target->sleeve);
		/* the weight as a fraction: written in percent, a 1% sleeve ("1")
		 * would read back as the whole */
		g_string_append_printf(out, "\n    weight: %s\n    selector: ",
			g_ascii_formatd(number, sizeof(number), "%.10g", target->weight));
		append_string(out, target->selector);
		g_string_append_c(out, '\n');
		if (holds != NULL && holds[0] != NULL) {
			g_string_append(out, "    holds: [");
			for (j = 0; holds[j] != NULL; j++)
				g_string_append_printf(out, "%s%s", j > 0 ? ", " : "", holds[j]);
			g_string_append(out, "]\n");
		}
	}
	return g_string_free(out, FALSE);
}

/* the person's strategies directory, made when missing */
static gchar *
own_dir(
	TickerContext  *context,
	GError        **error
){
	g_autofree gchar *config_dir = g_path_get_dirname(ticker_config_get_path(ticker_context_get_config(context)));
	gchar *dir = g_build_filename(config_dir, "strategies", NULL);

	if (g_mkdir_with_parents(dir, 0700) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		g_free(dir);
		return NULL;
	}
	return dir;
}

/* a file name for @name: its letters, digits, '-', '_' and '.', others '_' */
static gchar *
file_name(
	const gchar *name
){
	GString *file = g_string_new(NULL);
	const gchar *p;

	for (p = name; *p != '\0'; p++)
		g_string_append_c(file, g_ascii_isalnum(*p) || *p == '-' || *p == '_' || *p == '.' ? *p : '_');
	g_string_append(file, ".yaml");
	return g_string_free(file, FALSE);
}

/**
 * ticker_context_save_strategy:
 * @context: a context
 * @strategy: the strategy
 * @replace: whether a strategy of its name may be replaced (a built-in one
 *   is then hidden by the person's)
 * @error: return location for an error
 *
 * Checks a strategy and saves it in ~/.config/libreticker/strategies.
 *
 * Returns: (transfer full) (nullable): the file written
 */
gchar *
ticker_context_save_strategy(
	TickerContext         *context,
	const TickerStrategy  *strategy,
	gboolean               replace,
	GError               **error
){
	g_autoptr(TickerStrategy) existing = NULL;
	g_autoptr(TickerStrategy) again = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *file = NULL;
	gchar *path;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);
	g_return_val_if_fail(strategy != NULL, NULL);

	/* what is written must be valid and read back */
	if (!check(strategy, error))
		return NULL;
	yaml = ticker_strategy_to_yaml(strategy);
	again = ticker_strategy_new_from_yaml(yaml, "the strategy", error);
	if (again == NULL)
		return NULL;
	existing = ticker_context_find_strategy(context, strategy->name, NULL);
	if (existing != NULL && !replace && (existing->builtin || g_strcmp0(existing->origin, strategy->origin) != 0)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "a strategy '%s' exists already%s", strategy->name,
			existing->builtin ? " (built in: replacing it uses yours instead)" : "");
		return NULL;
	}
	dir = own_dir(context, error);
	if (dir == NULL)
		return NULL;
	file = file_name(strategy->name);
	path = g_build_filename(dir, file, NULL);
	if (!g_file_set_contents(path, yaml, -1, error)) {
		g_free(path);
		return NULL;
	}
	ticker_context_reload_catalogs(context);
	return path;
}

/**
 * ticker_context_delete_strategy:
 * @context: a context
 * @name: one of the person's strategies
 * @error: return location for an error
 *
 * Sets the strategy's file aside (renamed to .yaml.deleted). Built-in
 * strategies cannot be deleted.
 *
 * Returns: whether it was set aside
 */
gboolean
ticker_context_delete_strategy(
	TickerContext  *context,
	const gchar    *name,
	GError        **error
){
	g_autoptr(TickerStrategy) strategy = NULL;
	g_autofree gchar *aside = NULL;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), FALSE);
	g_return_val_if_fail(name != NULL, FALSE);

	strategy = ticker_context_find_strategy(context, name, error);
	if (strategy == NULL)
		return FALSE;
	if (strategy->builtin) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' ships with libreticker and cannot be deleted", strategy->name);
		return FALSE;
	}
	aside = g_strconcat(strategy->origin, ".deleted", NULL);
	if (g_rename(strategy->origin, aside) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "cannot set %s aside: %s", strategy->origin,
			g_strerror(errno));
		return FALSE;
	}
	ticker_context_reload_catalogs(context);
	return TRUE;
}
