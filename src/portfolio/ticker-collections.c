/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-collections.c - watchlists, portfolios, tags and saved screens in
 * the store (migration 4).
 *
 * Names are unique and found ignoring case. Symbols are kept upper case,
 * tags lower case ([a-z0-9_-]). Tags have a source: "user" for the ones a
 * person adds, "computed" for the ones classifiers set; setting computed
 * tags replaces a symbol's earlier computed tags and leaves the user's.
 * Every change emits ::changed with what changed: "watchlists",
 * "portfolios", "tags" or "screens".
 */

#include <string.h>

#include "ticker.h"
#include "../store/ticker-store-private.h"
#include "../config/ticker-catalog-private.h"
#include "ticker-classifier-private.h"

struct _TickerCollections
{
	GObject parent_instance;

	TickerStore *store;
};

G_DEFINE_FINAL_TYPE(TickerCollections, ticker_collections, G_TYPE_OBJECT)

G_DEFINE_BOXED_TYPE(TickerWatchlist, ticker_watchlist, ticker_watchlist_ref, ticker_watchlist_unref)
G_DEFINE_BOXED_TYPE(TickerPortfolio, ticker_portfolio, ticker_portfolio_ref, ticker_portfolio_unref)
G_DEFINE_BOXED_TYPE(TickerScreen, ticker_screen, ticker_screen_ref, ticker_screen_unref)

enum
{
	SIGNAL_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

#define TAG_SOURCE_USER     "user"
#define TAG_SOURCE_COMPUTED "computed"

/* ---------------------------------------------------------------------------
 * Boxed values
 * ------------------------------------------------------------------------- */

static void
watchlist_item_free(
	gpointer data
){
	TickerWatchlistItem *item = data;

	g_free(item->symbol);
	g_free(item->note);
	g_free(item);
}

static TickerWatchlist *
watchlist_new(
	const gchar *name
){
	TickerWatchlist *self = g_new0(TickerWatchlist, 1);

	g_atomic_ref_count_init(&self->ref_count);
	self->name = g_strdup(name);
	self->items = g_ptr_array_new_with_free_func(watchlist_item_free);
	return self;
}

/**
 * ticker_watchlist_ref:
 * @self: a watchlist
 *
 * Returns: (transfer full): @self
 */
TickerWatchlist *
ticker_watchlist_ref(
	TickerWatchlist *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_watchlist_unref:
 * @self: a watchlist
 *
 * Drops a reference.
 */
void
ticker_watchlist_unref(
	TickerWatchlist *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->notes);
	g_ptr_array_unref(self->items);
	g_free(self);
}

/**
 * ticker_watchlist_dup_symbols:
 * @self: a watchlist
 *
 * Returns: (transfer full): its symbols, in order
 */
GStrv
ticker_watchlist_dup_symbols(
	const TickerWatchlist *self
){
	GStrvBuilder *builder;
	GStrv symbols;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	builder = g_strv_builder_new();
	for (i = 0; i < self->items->len; i++)
		g_strv_builder_add(builder, ((TickerWatchlistItem *)g_ptr_array_index(self->items, i))->symbol);
	symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return symbols;
}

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
 * ticker_portfolio_new:
 * @name: its name
 *
 * A portfolio with no accounts, holdings or targets, not yet stored.
 *
 * Returns: (transfer full): a new portfolio
 */
TickerPortfolio *
ticker_portfolio_new(
	const gchar *name
){
	TickerPortfolio *self;

	g_return_val_if_fail(name != NULL, NULL);

	self = g_new0(TickerPortfolio, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->name = g_strdup(name);
	self->accounts = g_array_new(FALSE, FALSE, sizeof(gint64));
	self->model = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_position_unref);
	self->targets = g_ptr_array_new_with_free_func(target_free);
	return self;
}

/**
 * ticker_portfolio_ref:
 * @self: a portfolio
 *
 * Returns: (transfer full): @self
 */
TickerPortfolio *
ticker_portfolio_ref(
	TickerPortfolio *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_portfolio_unref:
 * @self: a portfolio
 *
 * Drops a reference.
 */
void
ticker_portfolio_unref(
	TickerPortfolio *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->description);
	g_array_unref(self->accounts);
	g_ptr_array_unref(self->model);
	g_ptr_array_unref(self->targets);
	g_free(self);
}

/**
 * ticker_portfolio_is_model:
 * @self: a portfolio
 *
 * Returns: whether it holds hypothetical holdings instead of viewing accounts
 */
gboolean
ticker_portfolio_is_model(
	const TickerPortfolio *self
){
	g_return_val_if_fail(self != NULL, FALSE);

	return self->accounts->len == 0;
}

/**
 * ticker_portfolio_add_target:
 * @self: a portfolio
 * @sleeve: the sleeve's name
 * @weight: its share, a fraction
 * @selector: which securities belong to it
 *
 * Appends a target sleeve.
 */
void
ticker_portfolio_add_target(
	TickerPortfolio *self,
	const gchar     *sleeve,
	gdouble          weight,
	const gchar     *selector
){
	TickerTarget *target;

	g_return_if_fail(self != NULL);
	g_return_if_fail(sleeve != NULL && selector != NULL);

	target = g_new0(TickerTarget, 1);
	target->sleeve = g_strdup(sleeve);
	target->weight = weight;
	target->selector = g_strdup(selector);
	g_ptr_array_add(self->targets, target);
}

/**
 * ticker_screen_ref:
 * @self: a screen
 *
 * Returns: (transfer full): @self
 */
TickerScreen *
ticker_screen_ref(
	TickerScreen *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_screen_unref:
 * @self: a screen
 *
 * Drops a reference.
 */
void
ticker_screen_unref(
	TickerScreen *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->description);
	g_free(self->query);
	g_free(self);
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_collections_dispose(
	GObject *object
){
	g_clear_object(&TICKER_COLLECTIONS(object)->store);

	G_OBJECT_CLASS(ticker_collections_parent_class)->dispose(object);
}

static void
ticker_collections_class_init(
	TickerCollectionsClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_collections_dispose;

	/**
	 * TickerCollections::changed:
	 * @self: the collections
	 * @what: "watchlists", "portfolios", "tags" or "screens"
	 *
	 * Something stored changed.
	 */
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
		NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
ticker_collections_init(
	TickerCollections *self
){
	(void)self;
}

/**
 * ticker_collections_new:
 * @store: the store
 *
 * Returns: (transfer full): the collections kept in @store
 */
TickerCollections *
ticker_collections_new(
	TickerStore *store
){
	TickerCollections *self;

	g_return_val_if_fail(TICKER_IS_STORE(store), NULL);

	self = g_object_new(TICKER_TYPE_COLLECTIONS, NULL);
	self->store = g_object_ref(store);
	return self;
}

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static void
emit_changed(
	TickerCollections *self,
	const gchar       *what
){
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, what);
}

/* the integer a one-column query answers, or -1 */
static gint64
scalar(
	TickerStore  *store,
	GError      **error,
	const gchar  *sql
){
	g_autoptr(OrmResult) result = ticker_store_query(store, error, sql, NULL);

	if (result == NULL || !orm_result_next(result))
		return -1;
	return orm_row_get_integer(orm_result_get_row(result), 0);
}

/* a name must have something besides spaces */
static gboolean
check_name(
	const gchar  *name,
	const gchar  *what,
	GError      **error
){
	const gchar *p;

	if (name != NULL)
		for (p = name; *p != '\0'; p++)
			if (!g_ascii_isspace(*p))
				return TRUE;
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a %s needs a name", what);
	return FALSE;
}

/* @symbol upper case and trimmed, or NULL (with an error) when empty */
static gchar *
normalize_symbol(
	const gchar  *symbol,
	GError      **error
){
	g_autofree gchar *copy = NULL;

	if (symbol != NULL)
		copy = g_strstrip(g_ascii_strup(symbol, -1));
	if (copy == NULL || *copy == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a symbol is needed");
		return NULL;
	}
	return g_steal_pointer(&copy);
}

/* @tag lower case, or NULL (with an error) when empty or holding other
 * than letters, digits, '_' and '-' */
static gchar *
normalize_tag(
	const gchar  *tag,
	GError      **error
){
	g_autofree gchar *copy = NULL;
	const gchar *p;

	if (tag != NULL)
		copy = g_strstrip(g_ascii_strdown(tag, -1));
	if (copy == NULL || *copy == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a tag is needed");
		return NULL;
	}
	for (p = copy; *p != '\0'; p++)
		if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"the tag '%s' may hold only letters, digits, '_' and '-'", copy);
			return NULL;
		}
	return g_steal_pointer(&copy);
}

/* the id of the row of @table named @name (ignoring case), or 0 */
static gint64
find_id(
	TickerCollections *self,
	const gchar       *table,
	const gchar       *name
){
	g_autofree gchar *sql = g_strdup_printf("SELECT id FROM %s WHERE name = ? COLLATE NOCASE", table);
	g_autoptr(OrmResult) result = NULL;

	result = ticker_store_query(self->store, NULL, sql, ticker_store_value_string(name), NULL);
	if (result == NULL || !orm_result_next(result))
		return 0;
	return orm_row_get_integer(orm_result_get_row(result), 0);
}

static void
not_found(
	GError      **error,
	const gchar  *what,
	const gchar  *name
){
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no %s named '%s'", what, name);
}

/* ---------------------------------------------------------------------------
 * Watchlists
 * ------------------------------------------------------------------------- */

/* the watchlist stored with @id, its items included */
static TickerWatchlist *
load_watchlist(
	TickerCollections  *self,
	gint64              id,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(TickerWatchlist) list = NULL;
	OrmRow *row;

	result = ticker_store_query(self->store, error, "SELECT name, notes FROM watchlists WHERE id = ?",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no watchlist %" G_GINT64_FORMAT, id);
		return NULL;
	}
	row = orm_result_get_row(result);
	list = watchlist_new(ticker_store_row_string(row, 0));
	list->id = id;
	list->notes = g_strdup(ticker_store_row_string(row, 1));
	g_clear_pointer(&result, g_object_unref);

	result = ticker_store_query(self->store, error,
		"SELECT symbol, note, target_price, added FROM watchlist_items WHERE watchlist_id = ? ORDER BY position",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	while (orm_result_next(result)) {
		TickerWatchlistItem *item = g_new0(TickerWatchlistItem, 1);

		row = orm_result_get_row(result);
		item->symbol = g_strdup(ticker_store_row_string(row, 0));
		item->note = g_strdup(ticker_store_row_string(row, 1));
		item->has_target = !orm_row_is_null(row, 2);
		if (item->has_target)
			item->target_price = ticker_store_row_decimal(row, 2);
		item->added = ticker_store_row_day(row, 3);
		g_ptr_array_add(list->items, item);
	}
	return g_steal_pointer(&list);
}

/**
 * ticker_collections_list_watchlists:
 * @self: the collections
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerWatchlist) (nullable): every
 *   watchlist with its items, by name
 */
GPtrArray *
ticker_collections_list_watchlists(
	TickerCollections  *self,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GArray) ids = NULL;
	g_autoptr(GPtrArray) lists = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT id FROM watchlists ORDER BY name COLLATE NOCASE", NULL);
	if (result == NULL)
		return NULL;
	ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	while (orm_result_next(result)) {
		gint64 id = orm_row_get_integer(orm_result_get_row(result), 0);

		g_array_append_val(ids, id);
	}
	lists = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_watchlist_unref);
	for (i = 0; i < ids->len; i++) {
		TickerWatchlist *list = load_watchlist(self, g_array_index(ids, gint64, i), error);

		if (list == NULL)
			return NULL;
		g_ptr_array_add(lists, list);
	}
	return g_steal_pointer(&lists);
}

/**
 * ticker_collections_get_watchlist:
 * @self: the collections
 * @name: its name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the watchlist
 */
TickerWatchlist *
ticker_collections_get_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	id = find_id(self, "watchlists", name);
	if (id == 0) {
		not_found(error, "watchlist", name);
		return NULL;
	}
	return load_watchlist(self, id, error);
}

/**
 * ticker_collections_create_watchlist:
 * @self: the collections
 * @name: a name no other watchlist has
 * @notes: (nullable): free text
 * @error: return location for a %TICKER_ERROR_CONFLICT error
 *
 * Returns: whether it was created
 */
gboolean
ticker_collections_create_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	const gchar        *notes,
	GError            **error
){
	g_autofree gchar *trimmed = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	if (!check_name(name, "watchlist", error))
		return FALSE;
	trimmed = g_strstrip(g_strdup(name));
	if (find_id(self, "watchlists", trimmed) != 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "there already is a watchlist named '%s'", trimmed);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error, "INSERT INTO watchlists (name, notes, created_at) VALUES (?,?,?)",
			ticker_store_value_string(trimmed), ticker_store_value_string(notes),
			ticker_store_value_int(g_get_real_time()), NULL))
		return FALSE;
	emit_changed(self, "watchlists");
	return TRUE;
}

/**
 * ticker_collections_delete_watchlist:
 * @self: the collections
 * @name: its name
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Deletes a watchlist and its items.
 *
 * Returns: whether it was deleted
 */
gboolean
ticker_collections_delete_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(name != NULL, FALSE);

	id = find_id(self, "watchlists", name);
	if (id == 0) {
		not_found(error, "watchlist", name);
		return FALSE;
	}
	if (!ticker_store_begin(self->store, error))
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM watchlist_items WHERE watchlist_id = ?",
			ticker_store_value_int(id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM watchlists WHERE id = ?", ticker_store_value_int(id),
			NULL) ||
	    !ticker_store_commit(self->store, error)) {
		ticker_store_rollback(self->store);
		return FALSE;
	}
	emit_changed(self, "watchlists");
	return TRUE;
}

/**
 * ticker_collections_watch:
 * @self: the collections
 * @watchlist: the watchlist's name; created when there is none
 * @symbol: the symbol to add (or update)
 * @note: (nullable): a note
 * @target_price: (nullable): a price to watch for
 * @error: return location for an error
 *
 * Adds @symbol at the end of a watchlist, or updates its note and target
 * when it is there already (a %NULL @note or @target_price keeps the one
 * it has).
 *
 * Returns: whether it was stored
 */
gboolean
ticker_collections_watch(
	TickerCollections    *self,
	const gchar          *watchlist,
	const gchar          *symbol,
	const gchar          *note,
	const TickerDecimal  *target_price,
	GError              **error
){
	g_autofree gchar *upper = NULL;
	g_autoptr(OrmResult) result = NULL;
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	if (!check_name(watchlist, "watchlist", error))
		return FALSE;
	upper = normalize_symbol(symbol, error);
	if (upper == NULL)
		return FALSE;
	if (target_price != NULL && ticker_decimal_sign(target_price) <= 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "a target price must be above zero");
		return FALSE;
	}
	id = find_id(self, "watchlists", watchlist);
	if (id == 0) {
		g_autofree gchar *trimmed = g_strstrip(g_strdup(watchlist));

		if (!ticker_store_exec(self->store, error, "INSERT INTO watchlists (name, created_at) VALUES (?,?)",
				ticker_store_value_string(trimmed), ticker_store_value_int(g_get_real_time()), NULL))
			return FALSE;
		id = scalar(self->store, error, "SELECT last_insert_rowid()");
		if (id <= 0)
			return FALSE;
	}

	result = ticker_store_query(self->store, error,
		"SELECT 1 FROM watchlist_items WHERE watchlist_id = ? AND symbol = ?",
		ticker_store_value_int(id), ticker_store_value_string(upper), NULL);
	if (result == NULL)
		return FALSE;
	if (orm_result_next(result)) {
		/* already there: only what was given changes */
		if (note != NULL && !ticker_store_exec(self->store, error,
				"UPDATE watchlist_items SET note = ? WHERE watchlist_id = ? AND symbol = ?",
				ticker_store_value_string(*note != '\0' ? note : NULL), ticker_store_value_int(id),
				ticker_store_value_string(upper), NULL))
			return FALSE;
		if (target_price != NULL && !ticker_store_exec(self->store, error,
				"UPDATE watchlist_items SET target_price = ? WHERE watchlist_id = ? AND symbol = ?",
				ticker_store_value_decimal(target_price), ticker_store_value_int(id),
				ticker_store_value_string(upper), NULL))
			return FALSE;
	} else {
		g_autofree gchar *sql = g_strdup_printf("SELECT COALESCE(MAX(position), 0) + 1 FROM watchlist_items"
			" WHERE watchlist_id = %" G_GINT64_FORMAT, id);
		gint64 position = scalar(self->store, error, sql);

		if (position < 0)
			return FALSE;
		if (!ticker_store_exec(self->store, error,
				"INSERT INTO watchlist_items (watchlist_id, symbol, position, note, target_price, added)"
				" VALUES (?,?,?,?,?,?)",
				ticker_store_value_int(id), ticker_store_value_string(upper), ticker_store_value_int(position),
				ticker_store_value_string(note != NULL && *note != '\0' ? note : NULL),
				target_price != NULL ? ticker_store_value_decimal(target_price) : ticker_store_value_string(NULL),
				ticker_store_value_day(ticker_day_today()), NULL))
			return FALSE;
	}
	emit_changed(self, "watchlists");
	return TRUE;
}

/**
 * ticker_collections_unwatch:
 * @self: the collections
 * @watchlist: the watchlist's name
 * @symbol: the symbol to take off it
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: whether it was removed
 */
gboolean
ticker_collections_unwatch(
	TickerCollections  *self,
	const gchar        *watchlist,
	const gchar        *symbol,
	GError            **error
){
	g_autofree gchar *upper = NULL;
	g_autofree gchar *sql = NULL;
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(watchlist != NULL, FALSE);

	upper = normalize_symbol(symbol, error);
	if (upper == NULL)
		return FALSE;
	id = find_id(self, "watchlists", watchlist);
	if (id == 0) {
		not_found(error, "watchlist", watchlist);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error, "DELETE FROM watchlist_items WHERE watchlist_id = ? AND symbol = ?",
			ticker_store_value_int(id), ticker_store_value_string(upper), NULL))
		return FALSE;
	if (scalar(self->store, NULL, "SELECT changes()") == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s is not on the watchlist '%s'", upper, watchlist);
		return FALSE;
	}
	emit_changed(self, "watchlists");
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Portfolios
 * ------------------------------------------------------------------------- */

static TickerPortfolio *
load_portfolio(
	TickerCollections  *self,
	gint64              id,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(TickerPortfolio) portfolio = NULL;
	OrmRow *row;

	result = ticker_store_query(self->store, error, "SELECT name, description FROM portfolios WHERE id = ?",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no portfolio %" G_GINT64_FORMAT, id);
		return NULL;
	}
	row = orm_result_get_row(result);
	portfolio = ticker_portfolio_new(ticker_store_row_string(row, 0));
	portfolio->id = id;
	portfolio->description = g_strdup(ticker_store_row_string(row, 1));
	g_clear_pointer(&result, g_object_unref);

	result = ticker_store_query(self->store, error,
		"SELECT account_id FROM portfolio_accounts WHERE portfolio_id = ? ORDER BY account_id",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	while (orm_result_next(result)) {
		gint64 account = orm_row_get_integer(orm_result_get_row(result), 0);

		g_array_append_val(portfolio->accounts, account);
	}
	g_clear_pointer(&result, g_object_unref);

	result = ticker_store_query(self->store, error,
		"SELECT symbol, quantity, cost FROM portfolio_holdings WHERE portfolio_id = ? ORDER BY symbol",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	while (orm_result_next(result)) {
		TickerPosition *position;

		row = orm_result_get_row(result);
		position = ticker_position_new(ticker_store_row_string(row, 0));
		position->quantity = ticker_store_row_decimal(row, 1);
		position->basis_known = !orm_row_is_null(row, 2);
		if (position->basis_known)
			position->cost = ticker_store_row_decimal(row, 2);
		g_ptr_array_add(portfolio->model, position);
	}
	g_clear_pointer(&result, g_object_unref);

	result = ticker_store_query(self->store, error,
		"SELECT sleeve, weight, selector FROM portfolio_targets WHERE portfolio_id = ? ORDER BY position",
		ticker_store_value_int(id), NULL);
	if (result == NULL)
		return NULL;
	while (orm_result_next(result)) {
		row = orm_result_get_row(result);
		ticker_portfolio_add_target(portfolio, ticker_store_row_string(row, 0), orm_row_get_float(row, 1),
			ticker_store_row_string(row, 2));
	}
	return g_steal_pointer(&portfolio);
}

/**
 * ticker_collections_list_portfolios:
 * @self: the collections
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerPortfolio) (nullable): every
 *   portfolio, by name
 */
GPtrArray *
ticker_collections_list_portfolios(
	TickerCollections  *self,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GArray) ids = NULL;
	g_autoptr(GPtrArray) portfolios = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT id FROM portfolios ORDER BY name COLLATE NOCASE", NULL);
	if (result == NULL)
		return NULL;
	ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	while (orm_result_next(result)) {
		gint64 id = orm_row_get_integer(orm_result_get_row(result), 0);

		g_array_append_val(ids, id);
	}
	portfolios = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_portfolio_unref);
	for (i = 0; i < ids->len; i++) {
		TickerPortfolio *portfolio = load_portfolio(self, g_array_index(ids, gint64, i), error);

		if (portfolio == NULL)
			return NULL;
		g_ptr_array_add(portfolios, portfolio);
	}
	return g_steal_pointer(&portfolios);
}

/**
 * ticker_collections_get_portfolio:
 * @self: the collections
 * @name: its name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the portfolio
 */
TickerPortfolio *
ticker_collections_get_portfolio(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	id = find_id(self, "portfolios", name);
	if (id == 0) {
		not_found(error, "portfolio", name);
		return NULL;
	}
	return load_portfolio(self, id, error);
}

/* checks @portfolio's targets: valid selectors, distinct sleeve names,
 * weights in [0, 1] adding up to 1 (within a hundredth of a percent) */
static gboolean
check_targets(
	const TickerPortfolio  *portfolio,
	GError                **error
){
	g_autoptr(GHashTable) names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	gdouble total;
	guint rest;
	guint i;

	total = 0;
	rest = 0;
	for (i = 0; i < portfolio->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(portfolio->targets, i);
		gchar *key;

		if (!check_name(target->sleeve, "sleeve", error) || !ticker_selector_is_valid(target->selector, error))
			return FALSE;
		key = g_utf8_casefold(target->sleeve, -1);
		if (!g_hash_table_add(names, key)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "two sleeves are named '%s'",
				target->sleeve);
			return FALSE;
		}
		if (!(target->weight >= 0 && target->weight <= 1)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"the sleeve '%s' has a weight of %g: a weight is a fraction between 0 and 1", target->sleeve,
				target->weight);
			return FALSE;
		}
		if (g_strcmp0(target->selector, "rest") == 0)
			rest++;
		total += target->weight;
	}
	if (rest > 1) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "only one sleeve can take the rest");
		return FALSE;
	}
	if (portfolio->targets->len > 0 && (total < 0.9999 || total > 1.0001)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"the sleeves' weights add up to %.4g%%, not 100%%", total * 100);
		return FALSE;
	}
	return TRUE;
}

/* writes @portfolio's accounts, holdings and targets (in the transaction) */
static gboolean
write_portfolio_parts(
	TickerCollections  *self,
	TickerPortfolio    *portfolio,
	GError            **error
){
	guint i;

	if (!ticker_store_exec(self->store, error, "DELETE FROM portfolio_accounts WHERE portfolio_id = ?",
			ticker_store_value_int(portfolio->id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM portfolio_holdings WHERE portfolio_id = ?",
			ticker_store_value_int(portfolio->id), NULL) ||
	    !ticker_store_exec(self->store, error, "DELETE FROM portfolio_targets WHERE portfolio_id = ?",
			ticker_store_value_int(portfolio->id), NULL))
		return FALSE;
	for (i = 0; i < portfolio->accounts->len; i++)
		if (!ticker_store_exec(self->store, error,
				"INSERT OR IGNORE INTO portfolio_accounts (portfolio_id, account_id) VALUES (?,?)",
				ticker_store_value_int(portfolio->id),
				ticker_store_value_int(g_array_index(portfolio->accounts, gint64, i)), NULL))
			return FALSE;
	for (i = 0; i < portfolio->model->len; i++) {
		TickerPosition *position = g_ptr_array_index(portfolio->model, i);

		if (!ticker_store_exec(self->store, error,
				"INSERT OR REPLACE INTO portfolio_holdings (portfolio_id, symbol, quantity, cost) VALUES (?,?,?,?)",
				ticker_store_value_int(portfolio->id), ticker_store_value_string(position->symbol),
				ticker_store_value_decimal(&position->quantity),
				position->basis_known ? ticker_store_value_decimal(&position->cost) : ticker_store_value_string(NULL),
				NULL))
			return FALSE;
	}
	for (i = 0; i < portfolio->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(portfolio->targets, i);

		if (!ticker_store_exec(self->store, error,
				"INSERT INTO portfolio_targets (portfolio_id, sleeve, weight, selector, position) VALUES (?,?,?,?,?)",
				ticker_store_value_int(portfolio->id), ticker_store_value_string(target->sleeve),
				ticker_store_value_double(target->weight), ticker_store_value_string(target->selector),
				ticker_store_value_int(i), NULL))
			return FALSE;
	}
	return TRUE;
}

/**
 * ticker_collections_save_portfolio:
 * @self: the collections
 * @portfolio: the portfolio; a new one (id 0) is created, one with an id
 *   replaced whole; its id is set
 * @error: return location for an error
 *
 * Stores a portfolio with its accounts, model holdings and targets in one
 * transaction. The targets are checked: valid selectors, distinct sleeves,
 * weights adding up to 100%.
 *
 * Returns: whether it was stored
 */
gboolean
ticker_collections_save_portfolio(
	TickerCollections  *self,
	TickerPortfolio    *portfolio,
	GError            **error
){
	gint64 existing;
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(portfolio != NULL, FALSE);

	if (!check_name(portfolio->name, "portfolio", error) || !check_targets(portfolio, error))
		return FALSE;
	for (i = 0; i < portfolio->model->len; i++) {
		TickerPosition *position = g_ptr_array_index(portfolio->model, i);

		if (ticker_decimal_sign(&position->quantity) < 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"a model portfolio cannot hold fewer than no shares of %s", position->symbol);
			return FALSE;
		}
	}
	existing = find_id(self, "portfolios", portfolio->name);
	if (existing != 0 && existing != portfolio->id) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "there already is a portfolio named '%s'",
			portfolio->name);
		return FALSE;
	}

	if (!ticker_store_begin(self->store, error))
		return FALSE;
	if (portfolio->id == 0) {
		if (!ticker_store_exec(self->store, error,
				"INSERT INTO portfolios (name, description, created_at) VALUES (?,?,?)",
				ticker_store_value_string(portfolio->name), ticker_store_value_string(portfolio->description),
				ticker_store_value_int(g_get_real_time()), NULL))
			goto fail;
		portfolio->id = scalar(self->store, error, "SELECT last_insert_rowid()");
		if (portfolio->id <= 0) {
			portfolio->id = 0;
			goto fail;
		}
	} else {
		if (!ticker_store_exec(self->store, error, "UPDATE portfolios SET name = ?, description = ? WHERE id = ?",
				ticker_store_value_string(portfolio->name), ticker_store_value_string(portfolio->description),
				ticker_store_value_int(portfolio->id), NULL))
			goto fail;
		if (scalar(self->store, NULL, "SELECT changes()") == 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no portfolio %" G_GINT64_FORMAT,
				portfolio->id);
			goto fail;
		}
	}
	if (!write_portfolio_parts(self, portfolio, error) || !ticker_store_commit(self->store, error))
		goto fail;
	emit_changed(self, "portfolios");
	return TRUE;

fail:
	ticker_store_rollback(self->store);
	return FALSE;
}

/**
 * ticker_collections_delete_portfolio:
 * @self: the collections
 * @name: its name
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Deletes a portfolio (never the accounts it views).
 *
 * Returns: whether it was deleted
 */
gboolean
ticker_collections_delete_portfolio(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	gint64 id;
	const gchar *tables[] = { "portfolio_accounts", "portfolio_holdings", "portfolio_targets" };
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(name != NULL, FALSE);

	id = find_id(self, "portfolios", name);
	if (id == 0) {
		not_found(error, "portfolio", name);
		return FALSE;
	}
	if (!ticker_store_begin(self->store, error))
		return FALSE;
	for (i = 0; i < G_N_ELEMENTS(tables); i++) {
		g_autofree gchar *sql = g_strdup_printf("DELETE FROM %s WHERE portfolio_id = ?", tables[i]);

		if (!ticker_store_exec(self->store, error, sql, ticker_store_value_int(id), NULL)) {
			ticker_store_rollback(self->store);
			return FALSE;
		}
	}
	if (!ticker_store_exec(self->store, error, "DELETE FROM portfolios WHERE id = ?", ticker_store_value_int(id),
			NULL) ||
	    !ticker_store_commit(self->store, error)) {
		ticker_store_rollback(self->store);
		return FALSE;
	}
	emit_changed(self, "portfolios");
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Tags
 * ------------------------------------------------------------------------- */

/* the strings one column of a query answers */
static GStrv
column_strings(
	TickerCollections *self,
	const gchar       *sql,
	const gchar       *argument
){
	g_autoptr(OrmResult) result = NULL;
	GStrvBuilder *builder = g_strv_builder_new();
	GStrv strings;

	result = ticker_store_query(self->store, NULL, sql, ticker_store_value_string(argument), NULL);
	while (result != NULL && orm_result_next(result))
		g_strv_builder_add(builder, ticker_store_row_string(orm_result_get_row(result), 0));
	strings = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return strings;
}

/**
 * ticker_collections_tags_of:
 * @self: the collections
 * @symbol: a symbol
 *
 * Returns: (transfer full): its tags, the user's and the computed ones, by name
 */
GStrv
ticker_collections_tags_of(
	TickerCollections *self,
	const gchar       *symbol
){
	g_autofree gchar *upper = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	upper = g_ascii_strup(symbol != NULL ? symbol : "", -1);
	return column_strings(self, "SELECT DISTINCT tag FROM tags WHERE symbol = ? ORDER BY tag", upper);
}

/**
 * ticker_collections_has_tag:
 * @self: the collections
 * @symbol: a symbol
 * @tag: a tag
 *
 * Returns: whether @symbol has @tag
 */
gboolean
ticker_collections_has_tag(
	TickerCollections *self,
	const gchar       *symbol,
	const gchar       *tag
){
	g_autofree gchar *upper = NULL;
	g_autofree gchar *lower = NULL;
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	if (symbol == NULL || tag == NULL)
		return FALSE;
	upper = g_ascii_strup(symbol, -1);
	lower = g_ascii_strdown(tag, -1);
	result = ticker_store_query(self->store, NULL, "SELECT 1 FROM tags WHERE symbol = ? AND tag = ? LIMIT 1",
		ticker_store_value_string(upper), ticker_store_value_string(lower), NULL);
	return result != NULL && orm_result_next(result);
}

/**
 * ticker_collections_symbols_tagged:
 * @self: the collections
 * @tag: a tag
 *
 * Returns: (transfer full): the symbols with @tag, sorted
 */
GStrv
ticker_collections_symbols_tagged(
	TickerCollections *self,
	const gchar       *tag
){
	g_autofree gchar *lower = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	lower = g_ascii_strdown(tag != NULL ? tag : "", -1);
	return column_strings(self, "SELECT DISTINCT symbol FROM tags WHERE tag = ? ORDER BY symbol", lower);
}

/**
 * ticker_collections_tag:
 * @self: the collections
 * @symbol: a symbol
 * @tag: the tag to give it (letters, digits, '_' and '-')
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Gives @symbol a tag of the user's. Tagging twice changes nothing.
 *
 * Returns: whether it was stored
 */
gboolean
ticker_collections_tag(
	TickerCollections  *self,
	const gchar        *symbol,
	const gchar        *tag,
	GError            **error
){
	g_autofree gchar *upper = NULL;
	g_autofree gchar *lower = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	upper = normalize_symbol(symbol, error);
	if (upper == NULL)
		return FALSE;
	lower = normalize_tag(tag, error);
	if (lower == NULL)
		return FALSE;
	if (!ticker_store_exec(self->store, error,
			"INSERT OR IGNORE INTO tags (symbol, tag, source, noted_at) VALUES (?,?,?,?)",
			ticker_store_value_string(upper), ticker_store_value_string(lower),
			ticker_store_value_string(TAG_SOURCE_USER), ticker_store_value_int(g_get_real_time()), NULL))
		return FALSE;
	emit_changed(self, "tags");
	return TRUE;
}

/**
 * ticker_collections_untag:
 * @self: the collections
 * @symbol: a symbol
 * @tag: the tag to take away
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Takes away one of the user's tags. A computed tag cannot be taken away:
 * the classifier would give it back.
 *
 * Returns: whether it was removed
 */
gboolean
ticker_collections_untag(
	TickerCollections  *self,
	const gchar        *symbol,
	const gchar        *tag,
	GError            **error
){
	g_autofree gchar *upper = NULL;
	g_autofree gchar *lower = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	upper = normalize_symbol(symbol, error);
	if (upper == NULL)
		return FALSE;
	lower = normalize_tag(tag, error);
	if (lower == NULL)
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM tags WHERE symbol = ? AND tag = ? AND source = ?",
			ticker_store_value_string(upper), ticker_store_value_string(lower),
			ticker_store_value_string(TAG_SOURCE_USER), NULL))
		return FALSE;
	if (scalar(self->store, NULL, "SELECT changes()") == 0) {
		if (ticker_collections_has_tag(self, upper, lower))
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"%s's tag '%s' is computed from its data: it cannot be taken away", upper, lower);
		else
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "%s has no tag '%s'", upper, lower);
		return FALSE;
	}
	emit_changed(self, "tags");
	return TRUE;
}

/**
 * ticker_collections_set_computed_tags:
 * @self: the collections
 * @symbol: a symbol
 * @tags: (array zero-terminated=1): every tag the classifiers give it now
 * @error: return location for an error
 *
 * Replaces @symbol's computed tags (its user tags stay).
 *
 * Returns: whether they were stored
 */
gboolean
ticker_collections_set_computed_tags(
	TickerCollections    *self,
	const gchar          *symbol,
	const gchar * const  *tags,
	GError              **error
){
	g_autofree gchar *upper = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(tags != NULL, FALSE);

	upper = normalize_symbol(symbol, error);
	if (upper == NULL || !ticker_store_begin(self->store, error))
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM tags WHERE symbol = ? AND source = ?",
			ticker_store_value_string(upper), ticker_store_value_string(TAG_SOURCE_COMPUTED), NULL))
		goto fail;
	for (i = 0; tags[i] != NULL; i++) {
		g_autofree gchar *lower = normalize_tag(tags[i], error);

		if (lower == NULL || !ticker_store_exec(self->store, error,
				"INSERT OR IGNORE INTO tags (symbol, tag, source, noted_at) VALUES (?,?,?,?)",
				ticker_store_value_string(upper), ticker_store_value_string(lower),
				ticker_store_value_string(TAG_SOURCE_COMPUTED), ticker_store_value_int(g_get_real_time()), NULL))
			goto fail;
	}
	if (!ticker_store_commit(self->store, error))
		goto fail;
	emit_changed(self, "tags");
	return TRUE;

fail:
	ticker_store_rollback(self->store);
	return FALSE;
}

/**
 * ticker_collections_list_tags:
 * @self: the collections
 * @symbol: (nullable): one symbol's tags only
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Every tag as an array of three strings: symbol, tag and source ("user"
 * or "computed"), by symbol and tag.
 *
 * Returns: (transfer full) (element-type GStrv) (nullable): the tags
 */
GPtrArray *
ticker_collections_list_tags(
	TickerCollections  *self,
	const gchar        *symbol,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autofree gchar *upper = NULL;
	GPtrArray *tags;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	if (symbol != NULL && *symbol != '\0') {
		upper = g_ascii_strup(symbol, -1);
		result = ticker_store_query(self->store, error,
			"SELECT symbol, tag, source FROM tags WHERE symbol = ? ORDER BY symbol, tag, source",
			ticker_store_value_string(upper), NULL);
	} else
		result = ticker_store_query(self->store, error,
			"SELECT symbol, tag, source FROM tags ORDER BY symbol, tag, source", NULL);
	if (result == NULL)
		return NULL;
	tags = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
	while (orm_result_next(result)) {
		OrmRow *row = orm_result_get_row(result);
		gchar **entry = g_new0(gchar *, 4);

		entry[0] = g_strdup(ticker_store_row_string(row, 0));
		entry[1] = g_strdup(ticker_store_row_string(row, 1));
		entry[2] = g_strdup(ticker_store_row_string(row, 2));
		g_ptr_array_add(tags, entry);
	}
	return tags;
}

/* ---------------------------------------------------------------------------
 * Screens
 * ------------------------------------------------------------------------- */

/**
 * ticker_screen_compare_names:
 * @a: a screen
 * @b: another
 *
 * Orders screens by name, ignoring case.
 *
 * Returns: below, at or above zero as @a sorts before, with or after @b
 */
gint
ticker_screen_compare_names(
	const TickerScreen *a,
	const TickerScreen *b
){
	return g_ascii_strcasecmp(a->name, b->name);
}

static TickerScreen *
screen_from_row(
	OrmRow *row
){
	TickerScreen *screen = g_new0(TickerScreen, 1);

	g_atomic_ref_count_init(&screen->ref_count);
	screen->id = orm_row_get_integer(row, 0);
	screen->name = g_strdup(ticker_store_row_string(row, 1));
	screen->description = g_strdup(ticker_store_row_string(row, 2));
	screen->query = g_strdup(ticker_store_row_string(row, 3));
	return screen;
}

/**
 * ticker_collections_list_screens:
 * @self: the collections
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerScreen) (nullable): every
 *   saved screen, by name
 */
GPtrArray *
ticker_collections_list_screens(
	TickerCollections  *self,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *screens;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);

	result = ticker_store_query(self->store, error,
		"SELECT id, name, description, query FROM screens ORDER BY name COLLATE NOCASE", NULL);
	if (result == NULL)
		return NULL;
	screens = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_screen_unref);
	while (orm_result_next(result))
		g_ptr_array_add(screens, screen_from_row(orm_result_get_row(result)));
	return screens;
}

/**
 * ticker_collections_get_screen:
 * @self: the collections
 * @name: its name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the screen
 */
TickerScreen *
ticker_collections_get_screen(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	result = ticker_store_query(self->store, error,
		"SELECT id, name, description, query FROM screens WHERE name = ? COLLATE NOCASE",
		ticker_store_value_string(name), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		not_found(error, "screen", name);
		return NULL;
	}
	return screen_from_row(orm_result_get_row(result));
}

/**
 * ticker_collections_save_screen:
 * @self: the collections
 * @name: its name; a screen of that name is replaced
 * @description: (nullable): what it finds
 * @query: the LQL
 * @error: return location for an error
 *
 * Stores a screen. The query is stored as given; it is checked when run.
 *
 * Returns: whether it was stored
 */
gboolean
ticker_collections_save_screen(
	TickerCollections  *self,
	const gchar        *name,
	const gchar        *description,
	const gchar        *query,
	GError            **error
){
	g_autofree gchar *trimmed = NULL;
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	if (!check_name(name, "screen", error))
		return FALSE;
	if (!check_name(query, "screen's query", error))
		return FALSE;
	trimmed = g_strstrip(g_strdup(name));
	id = find_id(self, "screens", trimmed);
	if (id != 0) {
		if (!ticker_store_exec(self->store, error,
				"UPDATE screens SET description = ?, query = ?, updated_at = ? WHERE id = ?",
				ticker_store_value_string(description), ticker_store_value_string(query),
				ticker_store_value_int(g_get_real_time()), ticker_store_value_int(id), NULL))
			return FALSE;
	} else if (!ticker_store_exec(self->store, error,
			"INSERT INTO screens (name, description, query, updated_at) VALUES (?,?,?,?)",
			ticker_store_value_string(trimmed), ticker_store_value_string(description),
			ticker_store_value_string(query), ticker_store_value_int(g_get_real_time()), NULL))
		return FALSE;
	emit_changed(self, "screens");
	return TRUE;
}

/**
 * ticker_collections_delete_screen:
 * @self: the collections
 * @name: its name
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: whether it was deleted
 */
gboolean
ticker_collections_delete_screen(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
){
	gint64 id;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);
	g_return_val_if_fail(name != NULL, FALSE);

	id = find_id(self, "screens", name);
	if (id == 0) {
		not_found(error, "screen", name);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error, "DELETE FROM screens WHERE id = ?", ticker_store_value_int(id), NULL))
		return FALSE;
	emit_changed(self, "screens");
	return TRUE;
}

/* a screen from its YAML: name, description, query */
static gpointer
load_screen(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	TickerScreen *screen;
	const gchar *name = ticker_yaml_string(root, "name");
	const gchar *query = ticker_yaml_string(root, "query");

	if (name == NULL || *name == '\0' || query == NULL || *query == '\0') {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: a screen needs a name and a query", origin);
		return NULL;
	}
	screen = g_new0(TickerScreen, 1);
	g_atomic_ref_count_init(&screen->ref_count);
	screen->name = g_strdup(name);
	screen->description = g_strdup(ticker_yaml_string(root, "description"));
	screen->query = g_strstrip(g_strdup(query));
	screen->builtin = builtin;
	return screen;
}

static const gchar *
screen_name(
	gpointer item
){
	return ((TickerScreen *)item)->name;
}

GPtrArray *
ticker_screens_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("screens", user_dir, load_screen, screen_name, (GDestroyNotify)ticker_screen_unref,
		problems);
}

static gboolean check_targets(const TickerPortfolio *portfolio, GError **error);

/* a preset from its YAML: name, label, sleeves [{name, weight, selector}];
 * weights in percent (30) or as fractions (0.3) */
static gpointer
load_preset(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	g_autoptr(TickerPortfolio) preset = NULL;
	const gchar *name = ticker_yaml_string(root, "name");
	YamlSequence *sleeves = ticker_yaml_sequence(root, "sleeves");
	guint i;

	(void)builtin;
	if (name == NULL || sleeves == NULL || yaml_sequence_get_length(sleeves) == 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG, "%s: a strategy needs a name and sleeves", origin);
		return NULL;
	}
	preset = ticker_portfolio_new(name);
	preset->description = g_strdup(ticker_yaml_string(root, "label"));
	for (i = 0; i < yaml_sequence_get_length(sleeves); i++) {
		YamlMapping *sleeve = yaml_sequence_get_mapping_element(sleeves, i);
		const gchar *sleeve_name = sleeve != NULL ? ticker_yaml_string(sleeve, "name") : NULL;
		const gchar *selector = sleeve != NULL ? ticker_yaml_string(sleeve, "selector") : NULL;
		gdouble weight = -1;

		if (sleeve != NULL && !ticker_yaml_double(sleeve, "weight", &weight, origin, NULL))
			weight = -1;
		if (weight > 1)
			weight /= 100;
		if (sleeve_name == NULL || selector == NULL || weight < 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG,
				"%s: sleeve %u needs a name, a weight and a selector", origin, i + 1);
			return NULL;
		}
		ticker_portfolio_add_target(preset, sleeve_name, weight, selector);
	}
	if (!check_targets(preset, error)) {
		g_prefix_error(error, "%s: ", origin);
		return NULL;
	}
	return g_steal_pointer(&preset);
}

static const gchar *
preset_name(
	gpointer item
){
	return ((TickerPortfolio *)item)->name;
}

GPtrArray *
ticker_presets_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("strategies", user_dir, load_preset, preset_name,
		(GDestroyNotify)ticker_portfolio_unref, problems);
}

/* ---------------------------------------------------------------------------
 * Selectors
 * ------------------------------------------------------------------------- */

/**
 * ticker_selector_is_valid:
 * @selector: a selector
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Whether @selector is one of tag:NAME (or tag:A,B for any of several),
 * symbols:A,B,..., cash or rest.
 *
 * Returns: whether it is valid
 */
gboolean
ticker_selector_is_valid(
	const gchar  *selector,
	GError      **error
){
	if (selector != NULL) {
		if (g_strcmp0(selector, "cash") == 0 || g_strcmp0(selector, "rest") == 0)
			return TRUE;
		if (g_str_has_prefix(selector, "tag:") && selector[4] != '\0') {
			g_auto(GStrv) tags = g_strsplit(selector + 4, ",", -1);
			gboolean valid = TRUE;
			guint i;

			for (i = 0; tags[i] != NULL && valid; i++) {
				g_autofree gchar *tag = normalize_tag(tags[i], NULL);

				valid = tag != NULL;
			}
			if (valid)
				return TRUE;
		}
		if (g_str_has_prefix(selector, "symbols:")) {
			g_auto(GStrv) symbols = g_strsplit(selector + 8, ",", -1);
			guint i;
			guint named = 0;

			for (i = 0; symbols[i] != NULL; i++)
				if (*g_strstrip(symbols[i]) != '\0')
					named++;
			if (named > 0)
				return TRUE;
		}
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
		"'%s' is not a selector: use tag:NAME (or tag:A,B), symbols:A,B,C, cash or rest", selector != NULL ? selector : "");
	return FALSE;
}

/**
 * ticker_collections_selector_matches:
 * @self: the collections
 * @selector: a selector
 * @symbol: (nullable): a symbol; %NULL or empty for cash itself
 * @kind: what @symbol is, when known
 *
 * Whether @symbol belongs to the sleeve @selector names. "rest" matches
 * everything: the caller gives a security to it only when no other sleeve
 * takes it. "cash" matches cash itself, cash equivalents and anything
 * tagged money_market or cash_equivalent.
 *
 * Returns: whether it matches
 */
gboolean
ticker_collections_selector_matches(
	TickerCollections    *self,
	const gchar          *selector,
	const gchar          *symbol,
	TickerInstrumentKind  kind
){
	g_return_val_if_fail(TICKER_IS_COLLECTIONS(self), FALSE);

	if (selector == NULL)
		return FALSE;
	if (g_strcmp0(selector, "rest") == 0)
		return TRUE;
	if (g_strcmp0(selector, "cash") == 0)
		return symbol == NULL || *symbol == '\0' || kind == TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT ||
		       ticker_collections_has_tag(self, symbol, "money_market") ||
		       ticker_collections_has_tag(self, symbol, "cash_equivalent");
	if (symbol == NULL || *symbol == '\0')
		return FALSE;
	if (g_str_has_prefix(selector, "tag:")) {
		g_auto(GStrv) tags = g_strsplit(selector + 4, ",", -1);
		guint i;

		for (i = 0; tags[i] != NULL; i++)
			if (ticker_collections_has_tag(self, symbol, g_strstrip(tags[i])))
				return TRUE;
		return FALSE;
	}
	if (g_str_has_prefix(selector, "symbols:")) {
		g_auto(GStrv) symbols = g_strsplit(selector + 8, ",", -1);
		guint i;

		for (i = 0; symbols[i] != NULL; i++)
			if (g_ascii_strcasecmp(g_strstrip(symbols[i]), symbol) == 0)
				return TRUE;
	}
	return FALSE;
}
