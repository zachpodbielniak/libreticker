/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-classifier.c - the classifier interface, the three built-in
 * classifiers and running them over symbols.
 */

#include <string.h>

#include "ticker.h"
#include "../config/ticker-catalog-private.h"
#include "ticker-classifier-private.h"

G_DEFINE_INTERFACE(TickerClassifier, ticker_classifier, G_TYPE_OBJECT)

static void
ticker_classifier_default_init(
	TickerClassifierInterface *iface
){
	(void)iface;
}

/**
 * ticker_classifier_get_name:
 * @self: a classifier
 *
 * Returns: (transfer none): its name
 */
const gchar *
ticker_classifier_get_name(
	TickerClassifier *self
){
	TickerClassifierInterface *iface;

	g_return_val_if_fail(TICKER_IS_CLASSIFIER(self), NULL);

	iface = TICKER_CLASSIFIER_GET_IFACE(self);
	return iface->get_name != NULL ? iface->get_name(self) : G_OBJECT_TYPE_NAME(self);
}

/**
 * ticker_classifier_classify:
 * @self: a classifier
 * @symbol: the symbol
 * @profile: (nullable): what is known of its issuer
 * @stats: (nullable): its dividend record
 * @tags: (element-type utf8): where the tags it earns are added
 *
 * Adds the tags @symbol earns. A classifier without the data it needs adds
 * nothing.
 */
void
ticker_classifier_classify(
	TickerClassifier          *self,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats,
	GPtrArray                 *tags
){
	TickerClassifierInterface *iface;

	g_return_if_fail(TICKER_IS_CLASSIFIER(self));
	g_return_if_fail(symbol != NULL && tags != NULL);

	iface = TICKER_CLASSIFIER_GET_IFACE(self);
	if (iface->classify != NULL)
		iface->classify(self, symbol, profile, stats, tags);
}

/* adds @tag to @tags once */
static void
add_tag(
	GPtrArray   *tags,
	const gchar *tag
){
	guint i;

	for (i = 0; i < tags->len; i++)
		if (g_strcmp0(g_ptr_array_index(tags, i), tag) == 0)
			return;
	g_ptr_array_add(tags, g_strdup(tag));
}

/* ---------------------------------------------------------------------------
 * Dividends
 * ------------------------------------------------------------------------- */

struct _TickerDividendClassifier
{
	GObject parent_instance;

	TickerDay today;
};

static void ticker_dividend_classifier_iface_init(TickerClassifierInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerDividendClassifier, ticker_dividend_classifier, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_CLASSIFIER, ticker_dividend_classifier_iface_init))

static void
ticker_dividend_classifier_class_init(
	TickerDividendClassifierClass *klass
){
	(void)klass;
}

static void
ticker_dividend_classifier_init(
	TickerDividendClassifier *self
){
	self->today = TICKER_DAY_NONE;
}

static const gchar *
dividend_get_name(
	TickerClassifier *self
){
	(void)self;
	return "dividends";
}

/* the streak tags (the longest earned implies the shorter ones) and a
 * recent cut, for companies only; payer and monthly for anything */
static void
dividend_classify(
	TickerClassifier          *classifier,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats,
	GPtrArray                 *tags
){
	TickerDividendClassifier *self = TICKER_DIVIDEND_CLASSIFIER(classifier);
	TickerDay today;
	gboolean company;
	gint year;

	(void)symbol;
	year = 0;
	(void)profile;
	if (stats == NULL || stats->payments == 0)
		return;
	today = self->today != TICKER_DAY_NONE ? self->today : ticker_day_today();
	ticker_day_get_ymd(today, &year, NULL, NULL);

	/* streaks and cuts are a company's record: a fund's payments follow its
	 * holdings, a money market's the rates */
	company = profile == NULL || (profile->kind != TICKER_INSTRUMENT_KIND_FUND &&
	                              profile->kind != TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT);
	if (company) {
		if (stats->years_of_increases >= 50)
			add_tag(tags, "dividend_king");
		if (stats->years_of_increases >= 25)
			add_tag(tags, "dividend_aristocrat");
		if (stats->years_of_increases >= 10)
			add_tag(tags, "dividend_achiever");
		if (stats->years_of_increases >= 5)
			add_tag(tags, "dividend_grower");
	}
	/* a payer pays still: something in the last year and a half */
	if (stats->last_ex_day != TICKER_DAY_NONE && today - stats->last_ex_day <= 548) {
		add_tag(tags, "dividend_payer");
		if (stats->frequency == TICKER_DIVIDEND_FREQUENCY_MONTHLY)
			add_tag(tags, "monthly_dividend");
	}
	if (company && stats->last_cut_year > 0 && stats->last_cut_year >= year - 5)
		add_tag(tags, "dividend_cut");
}

static void
ticker_dividend_classifier_iface_init(
	TickerClassifierInterface *iface
){
	iface->get_name = dividend_get_name;
	iface->classify = dividend_classify;
}

/**
 * ticker_dividend_classifier_new:
 * @today: the day "recent" is measured from; %TICKER_DAY_NONE for today
 *
 * Returns: (transfer full): the classifier of dividend records
 */
TickerDividendClassifier *
ticker_dividend_classifier_new(
	TickerDay today
){
	TickerDividendClassifier *self = g_object_new(TICKER_TYPE_DIVIDEND_CLASSIFIER, NULL);

	self->today = today;
	return self;
}

/* ---------------------------------------------------------------------------
 * Profiles
 * ------------------------------------------------------------------------- */

struct _TickerProfileClassifier
{
	GObject parent_instance;
};

static void ticker_profile_classifier_iface_init(TickerClassifierInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerProfileClassifier, ticker_profile_classifier, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_CLASSIFIER, ticker_profile_classifier_iface_init))

static void
ticker_profile_classifier_class_init(
	TickerProfileClassifierClass *klass
){
	(void)klass;
}

static void
ticker_profile_classifier_init(
	TickerProfileClassifier *self
){
	(void)self;
}

static const gchar *
profile_get_name(
	TickerClassifier *self
){
	(void)self;
	return "profile";
}

/* whether @haystack holds @needle, ignoring ASCII case */
static gboolean
contains_nocase(
	const gchar *haystack,
	const gchar *needle
){
	g_autofree gchar *h = NULL;
	g_autofree gchar *n = NULL;

	if (haystack == NULL)
		return FALSE;
	h = g_ascii_strdown(haystack, -1);
	n = g_ascii_strdown(needle, -1);
	return strstr(h, n) != NULL;
}

/* whether @name ends like a partnership's ("... L.P.", "... LP") */
static gboolean
is_partnership_name(
	const gchar *name
){
	g_autofree gchar *upper = NULL;

	if (name == NULL)
		return FALSE;
	upper = g_strstrip(g_ascii_strup(name, -1));
	return g_str_has_suffix(upper, " L.P.") || g_str_has_suffix(upper, " L.P") || g_str_has_suffix(upper, " LP") ||
	       g_str_has_suffix(upper, " UNITS") || strstr(upper, " PARTNERS L") != NULL;
}

/* sector_<the sector in lower case, words joined by '_'> */
static gchar *
sector_tag(
	const gchar *sector
){
	GString *tag = g_string_new("sector_");
	gboolean gap = FALSE;
	const gchar *p;

	for (p = sector; *p != '\0'; p++) {
		if (g_ascii_isalnum(*p)) {
			if (gap && tag->len > 7)
				g_string_append_c(tag, '_');
			g_string_append_c(tag, g_ascii_tolower(*p));
			gap = FALSE;
		} else
			gap = TRUE;
	}
	if (tag->len == 7) {
		g_string_free(tag, TRUE);
		return NULL;
	}
	return g_string_free(tag, FALSE);
}

static void
profile_classify(
	TickerClassifier          *classifier,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats,
	GPtrArray                 *tags
){
	(void)classifier;
	(void)symbol;
	(void)stats;
	if (profile == NULL)
		return;

	/* structure */
	if (profile->kind == TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT || contains_nocase(profile->name, "money market"))
		add_tag(tags, "money_market");
	else if (profile->kind == TICKER_INSTRUMENT_KIND_FUND) {
		switch (profile->fund_kind) {
		case TICKER_FUND_KIND_ETF:
			add_tag(tags, "etf");
			break;
		case TICKER_FUND_KIND_MUTUAL_FUND:
			add_tag(tags, "mutual_fund");
			break;
		case TICKER_FUND_KIND_CLOSED_END:
			add_tag(tags, "closed_end_fund");
			break;
		case TICKER_FUND_KIND_OTHER:
			break;
		}
	} else if (profile->kind == TICKER_INSTRUMENT_KIND_EQUITY) {
		if (contains_nocase(profile->industry, "REIT") ||
		    contains_nocase(profile->name, "real estate investment trust"))
			add_tag(tags, "reit");
		if (contains_nocase(profile->description, "business development compan"))
			add_tag(tags, "bdc");
		if (is_partnership_name(profile->name) &&
		    (contains_nocase(profile->industry, "midstream") || contains_nocase(profile->sector, "energy") ||
		     contains_nocase(profile->description, "master limited partnership")))
			add_tag(tags, "mlp");
	}

	/* the sector, as a tag: a company's (a fund's "sector" names its kind) */
	if (profile->kind == TICKER_INSTRUMENT_KIND_EQUITY && profile->sector != NULL && *profile->sector != '\0') {
		g_autofree gchar *tag = sector_tag(profile->sector);

		if (tag != NULL)
			add_tag(tags, tag);
	}
}

static void
ticker_profile_classifier_iface_init(
	TickerClassifierInterface *iface
){
	iface->get_name = profile_get_name;
	iface->classify = profile_classify;
}

/**
 * ticker_profile_classifier_new:
 *
 * Returns: (transfer full): the classifier of profiles
 */
TickerProfileClassifier *
ticker_profile_classifier_new(
	void
){
	return g_object_new(TICKER_TYPE_PROFILE_CLASSIFIER, NULL);
}

/* ---------------------------------------------------------------------------
 * Lists
 * ------------------------------------------------------------------------- */

struct _TickerListClassifier
{
	GObject parent_instance;

	gchar  *name;
	gchar  *tag;
	GStrv   symbols;
};

static void ticker_list_classifier_iface_init(TickerClassifierInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerListClassifier, ticker_list_classifier, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_CLASSIFIER, ticker_list_classifier_iface_init))

static void
ticker_list_classifier_finalize(
	GObject *object
){
	TickerListClassifier *self = TICKER_LIST_CLASSIFIER(object);

	g_free(self->name);
	g_free(self->tag);
	g_strfreev(self->symbols);

	G_OBJECT_CLASS(ticker_list_classifier_parent_class)->finalize(object);
}

static void
ticker_list_classifier_class_init(
	TickerListClassifierClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_list_classifier_finalize;
}

static void
ticker_list_classifier_init(
	TickerListClassifier *self
){
	(void)self;
}

static const gchar *
list_get_name(
	TickerClassifier *self
){
	return TICKER_LIST_CLASSIFIER(self)->name;
}

static void
list_classify(
	TickerClassifier          *classifier,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats,
	GPtrArray                 *tags
){
	TickerListClassifier *self = TICKER_LIST_CLASSIFIER(classifier);
	guint i;

	(void)profile;
	(void)stats;
	for (i = 0; self->symbols[i] != NULL; i++)
		if (g_ascii_strcasecmp(self->symbols[i], symbol) == 0) {
			add_tag(tags, self->tag);
			return;
		}
}

static void
ticker_list_classifier_iface_init(
	TickerClassifierInterface *iface
){
	iface->get_name = list_get_name;
	iface->classify = list_classify;
}

/* a list from its YAML: name, tag, symbols */
static TickerListClassifier *
list_from_mapping(
	YamlMapping  *map,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(TickerListClassifier) self = g_object_new(TICKER_TYPE_LIST_CLASSIFIER, NULL);
	const gchar *tag = ticker_yaml_string(map, "tag");
	GStrvBuilder *builder;
	GStrv symbols;
	guint i;
	const gchar *p;

	if (tag == NULL || *tag == '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: a tag list needs a tag", origin);
		return NULL;
	}
	for (p = tag; *p != '\0'; p++)
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '_' && *p != '-') {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
				"%s: the tag '%s' may hold only lower-case letters, digits, '_' and '-'", origin, tag);
			return NULL;
		}
	symbols = ticker_yaml_strv(map, "symbols");
	if (symbols == NULL || symbols[0] == NULL) {
		g_strfreev(symbols);
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: the tag list '%s' has no symbols", origin, tag);
		return NULL;
	}
	builder = g_strv_builder_new();
	for (i = 0; symbols[i] != NULL; i++) {
		g_autofree gchar *upper = g_strstrip(g_ascii_strup(symbols[i], -1));

		if (*upper != '\0')
			g_strv_builder_add(builder, upper);
	}
	g_strfreev(symbols);
	self->symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	self->tag = g_strdup(tag);
	self->name = g_strdup(ticker_yaml_string(map, "name") != NULL ? ticker_yaml_string(map, "name") : tag);
	return g_steal_pointer(&self);
}

/**
 * ticker_list_classifier_new_from_data:
 * @yaml: a tag list in YAML (name, tag, symbols)
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_CONFIG error
 *
 * Returns: (transfer full) (nullable): the classifier giving the list's
 *   symbols its tag
 */
TickerListClassifier *
ticker_list_classifier_new_from_data(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlNode) root = NULL;
	YamlMapping *map;

	g_return_val_if_fail(yaml != NULL, NULL);

	root = ticker_yaml_load_data(yaml, -1, origin, error);
	if (root == NULL)
		return NULL;
	map = ticker_yaml_as_mapping(root, origin, "a tag list", error);
	if (map == NULL)
		return NULL;
	return list_from_mapping(map, origin, error);
}

/**
 * ticker_list_classifier_get_tag:
 * @self: a list classifier
 *
 * Returns: (transfer none): the tag it gives
 */
const gchar *
ticker_list_classifier_get_tag(
	TickerListClassifier *self
){
	g_return_val_if_fail(TICKER_IS_LIST_CLASSIFIER(self), NULL);

	return self->tag;
}

/**
 * ticker_list_classifier_get_symbols:
 * @self: a list classifier
 *
 * Returns: (transfer none) (array zero-terminated=1): the symbols it tags
 */
const gchar * const *
ticker_list_classifier_get_symbols(
	TickerListClassifier *self
){
	g_return_val_if_fail(TICKER_IS_LIST_CLASSIFIER(self), NULL);

	return (const gchar * const *)self->symbols;
}

static gpointer
load_list(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	(void)builtin;
	return list_from_mapping(root, origin, error);
}

static const gchar *
list_name_of(
	gpointer item
){
	return TICKER_LIST_CLASSIFIER(item)->name;
}

GPtrArray *
ticker_classifiers_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	GPtrArray *lists;
	GPtrArray *classifiers;
	guint i;

	classifiers = g_ptr_array_new_with_free_func(g_object_unref);
	g_ptr_array_add(classifiers, ticker_dividend_classifier_new(TICKER_DAY_NONE));
	g_ptr_array_add(classifiers, ticker_profile_classifier_new());
	lists = ticker_catalog_load("tags", user_dir, load_list, list_name_of, g_object_unref, problems);
	for (i = 0; i < lists->len; i++)
		g_ptr_array_add(classifiers, g_object_ref(g_ptr_array_index(lists, i)));
	g_ptr_array_unref(lists);
	return classifiers;
}

/* ---------------------------------------------------------------------------
 * Running classifiers
 * ------------------------------------------------------------------------- */

/**
 * ticker_classifiers_apply:
 * @classifiers: (element-type TickerClassifier): the classifiers
 * @symbol: the symbol
 * @profile: (nullable): what is known of its issuer
 * @stats: (nullable): its dividend record
 *
 * Returns: (transfer full): every tag @symbol earns, sorted
 */
GStrv
ticker_classifiers_apply(
	GPtrArray                 *classifiers,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats
){
	g_autoptr(GPtrArray) tags = g_ptr_array_new_with_free_func(g_free);
	guint i;

	g_return_val_if_fail(classifiers != NULL && symbol != NULL, NULL);

	/* an index is quoted, never held: nothing to classify */
	if (profile != NULL && profile->kind == TICKER_INSTRUMENT_KIND_INDEX) {
		g_ptr_array_add(tags, NULL);
		return (GStrv)g_ptr_array_steal(tags, NULL);
	}
	for (i = 0; i < classifiers->len; i++)
		ticker_classifier_classify(g_ptr_array_index(classifiers, i), symbol, profile, stats, tags);
	g_ptr_array_sort_values(tags, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(tags, NULL);
	return (GStrv)g_ptr_array_steal(tags, NULL);
}

typedef struct
{
	TickerCollections *collections;
	GPtrArray         *classifiers;
	GStrv              symbols;
	TickerFetchPolicy  policy;
	GHashTable        *profiles;   /* symbol -> TickerProfile */
	guint              pending;
} ClassifyJob;

static void
classify_job_free(
	gpointer data
){
	ClassifyJob *job = data;

	g_object_unref(job->collections);
	g_ptr_array_unref(job->classifiers);
	g_strfreev(job->symbols);
	g_hash_table_unref(job->profiles);
	g_free(job);
}

/* every record known: classify each symbol and store its tags */
static void
on_stats(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	ClassifyJob *job = g_task_get_task_data(task);
	g_autoptr(GPtrArray) stats = NULL;
	g_auto(GStrv) failures = NULL;
	g_autoptr(GHashTable) tags = NULL;
	g_autoptr(GError) error = NULL;
	guint i;

	stats = ticker_dividend_stats_fetch_finish(TICKER_MARKET_SERVICE(source), result, &failures, NULL);
	if (g_task_return_error_if_cancelled(task))
		return;
	tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_strfreev);
	for (i = 0; job->symbols[i] != NULL; i++) {
		const gchar *symbol = job->symbols[i];
		const TickerDividendStats *found = NULL;
		GStrv earned;
		guint j;

		for (j = 0; stats != NULL && j < stats->len && found == NULL; j++) {
			TickerDividendStats *s = g_ptr_array_index(stats, j);

			if (g_strcmp0(s->symbol, symbol) == 0)
				found = s;
		}
		earned = ticker_classifiers_apply(job->classifiers, symbol, g_hash_table_lookup(job->profiles, symbol), found);
		if (!ticker_collections_set_computed_tags(job->collections, symbol, (const gchar * const *)earned, &error)) {
			g_strfreev(earned);
			g_task_return_error(task, g_steal_pointer(&error));
			return;
		}
		g_hash_table_insert(tags, g_strdup(symbol), earned);
	}
	g_task_return_pointer(task, g_steal_pointer(&tags), (GDestroyNotify)g_hash_table_unref);
}

/* one profile in (or not: a symbol without one is classified without) */
static void
on_profile(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	ClassifyJob *job = g_task_get_task_data(task);
	TickerProfile *profile;

	profile = ticker_market_service_profile_finish(TICKER_MARKET_SERVICE(source), result, NULL);
	if (profile != NULL)
		g_hash_table_insert(job->profiles, g_strdup(profile->symbol), profile);
	if (--job->pending > 0) {
		g_object_unref(task);
		return;
	}
	/* the last profile hands its reference to the dividend fetch */
	ticker_dividend_stats_fetch_async(TICKER_MARKET_SERVICE(source), (const gchar * const *)job->symbols,
		TICKER_DAY_NONE, job->policy, g_task_get_cancellable(task), on_stats, task);
}

/**
 * ticker_classify_async:
 * @market: the market service
 * @collections: where the tags are stored
 * @classifiers: (element-type TickerClassifier): the classifiers to run
 * @symbols: (array zero-terminated=1): the symbols to classify
 * @policy: how to fetch profiles and dividends
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Fetches each symbol's profile and dividend record, runs the classifiers
 * and stores what each symbol earns as its computed tags. Missing data is
 * no error: a symbol is classified on what is known.
 */
void
ticker_classify_async(
	TickerMarketService  *market,
	TickerCollections    *collections,
	GPtrArray            *classifiers,
	const gchar * const  *symbols,
	TickerFetchPolicy     policy,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
){
	g_autoptr(GTask) task = NULL;
	ClassifyJob *job;
	GStrvBuilder *builder;
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));
	g_return_if_fail(TICKER_IS_COLLECTIONS(collections));
	g_return_if_fail(classifiers != NULL && symbols != NULL);

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_classify_async);
	job = g_new0(ClassifyJob, 1);
	job->collections = g_object_ref(collections);
	job->classifiers = g_ptr_array_ref(classifiers);
	job->policy = policy;
	job->profiles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)ticker_profile_unref);
	/* upper case, each once */
	builder = g_strv_builder_new();
	{
		g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

		for (i = 0; symbols[i] != NULL; i++) {
			gchar *upper = g_strstrip(g_ascii_strup(symbols[i], -1));

			if (*upper == '\0' || !g_hash_table_add(seen, upper)) {
				if (*upper == '\0')
					g_free(upper);
				continue;
			}
			g_strv_builder_add(builder, upper);
		}
	}
	job->symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	g_task_set_task_data(task, job, classify_job_free);

	if (job->symbols[0] == NULL) {
		g_task_return_pointer(task, g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
			(GDestroyNotify)g_strfreev), (GDestroyNotify)g_hash_table_unref);
		return;
	}
	job->pending = g_strv_length(job->symbols);
	for (i = 0; job->symbols[i] != NULL; i++)
		ticker_market_service_profile_async(market, job->symbols[i], policy, cancellable, on_profile,
			g_object_ref(task));
}

/**
 * ticker_classify_finish:
 * @market: the market service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type utf8 GStrv) (nullable): each
 *   symbol's tags
 */
GHashTable *
ticker_classify_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
