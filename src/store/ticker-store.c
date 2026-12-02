/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-store.c - the SQLite database behind libticker.
 *
 * The schema is a list of numbered migrations applied by orm-glib's
 * migrator when the store opens; a migration is never edited once
 * released (its checksum is recorded), only followed by a new one.
 */

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <string.h>

#include "ticker.h"
#include "ticker-store-private.h"

struct _TickerStore
{
	GObject parent_instance;

	gchar          *path;
	OrmEngine      *engine;
	OrmConnection  *connection;
	OrmTransaction *transaction;
	guint           transaction_depth;
	gint64          schema_version;
};

G_DEFINE_FINAL_TYPE(TickerStore, ticker_store, G_TYPE_OBJECT)

/* ---------------------------------------------------------------------------
 * Schema
 * ------------------------------------------------------------------------- */

/*
 * Migration 1: the market data cache. Decimals are INTEGER millionths,
 * days INTEGER day numbers, timestamps INTEGER microseconds.
 */
static const gchar migration_1_up[] =
	"CREATE TABLE instruments ("
	"  symbol TEXT PRIMARY KEY,"
	"  kind TEXT NOT NULL,"
	"  fund_kind TEXT,"
	"  name TEXT, exchange TEXT, currency TEXT NOT NULL DEFAULT 'USD',"
	"  sector TEXT, industry TEXT, country TEXT, description TEXT, website TEXT,"
	"  cik TEXT, cusip TEXT, isin TEXT,"
	"  provider TEXT, fetched_at INTEGER NOT NULL);"
	"CREATE TABLE quotes ("
	"  symbol TEXT PRIMARY KEY,"
	"  currency TEXT NOT NULL,"
	"  price INTEGER NOT NULL,"
	"  previous_close INTEGER, open INTEGER, high INTEGER, low INTEGER,"
	"  volume INTEGER, market_time INTEGER,"
	"  provider TEXT, fetched_at INTEGER NOT NULL);"
	"CREATE TABLE bars ("
	"  symbol TEXT NOT NULL, day INTEGER NOT NULL,"
	"  open INTEGER NOT NULL, high INTEGER NOT NULL, low INTEGER NOT NULL,"
	"  close INTEGER NOT NULL, adj_close INTEGER NOT NULL, volume INTEGER,"
	"  currency TEXT NOT NULL, provider TEXT,"
	"  PRIMARY KEY (symbol, day));"
	"CREATE TABLE dividends ("
	"  symbol TEXT NOT NULL, ex_day INTEGER NOT NULL, kind TEXT NOT NULL,"
	"  amount INTEGER NOT NULL, adjusted_amount INTEGER NOT NULL, currency TEXT NOT NULL,"
	"  declared_day INTEGER, record_day INTEGER, pay_day INTEGER,"
	"  frequency TEXT NOT NULL, provider TEXT, fetched_at INTEGER NOT NULL,"
	"  PRIMARY KEY (symbol, ex_day, kind));"
	"CREATE INDEX dividends_by_pay_day ON dividends (pay_day);"
	"CREATE TABLE splits ("
	"  symbol TEXT NOT NULL, day INTEGER NOT NULL,"
	"  numerator INTEGER NOT NULL CHECK (numerator > 0),"
	"  denominator INTEGER NOT NULL CHECK (denominator > 0),"
	"  provider TEXT, PRIMARY KEY (symbol, day));"
	"CREATE TABLE fundamentals ("
	"  symbol TEXT NOT NULL, metric TEXT NOT NULL, value REAL NOT NULL,"
	"  as_of INTEGER, provider TEXT, fetched_at INTEGER NOT NULL,"
	"  PRIMARY KEY (symbol, metric));"
	"CREATE TABLE metric_points ("
	"  symbol TEXT NOT NULL, metric TEXT NOT NULL, period_end INTEGER NOT NULL,"
	"  fiscal_period TEXT NOT NULL DEFAULT '', fiscal_year INTEGER NOT NULL DEFAULT 0,"
	"  value REAL NOT NULL, unit TEXT, filed INTEGER, provider TEXT,"
	"  PRIMARY KEY (symbol, metric, period_end, fiscal_period));"
	"CREATE TABLE fetches ("
	"  symbol TEXT NOT NULL, capability TEXT NOT NULL, provider TEXT,"
	"  fetched_at INTEGER NOT NULL, PRIMARY KEY (symbol, capability));";

static const gchar migration_1_down[] =
	"DROP TABLE fetches; DROP TABLE metric_points; DROP TABLE fundamentals;"
	"DROP TABLE splits; DROP TABLE dividends; DROP TABLE bars; DROP TABLE quotes;"
	"DROP TABLE instruments;";

/* 2: what the dividend merge noticed (providers disagreeing on an amount) */
static const gchar migration_2_up[] =
	"CREATE TABLE dividend_notes ("
	"  symbol TEXT NOT NULL, note TEXT NOT NULL, noted_at INTEGER NOT NULL,"
	"  PRIMARY KEY (symbol, note));";

static const gchar migration_2_down[] =
	"DROP TABLE dividend_notes;";

/* 3: accounts, their transactions, imports and reported holdings */
static const gchar migration_3_up[] =
	"CREATE TABLE accounts ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, broker TEXT, number TEXT,"
	"  type TEXT NOT NULL, currency TEXT NOT NULL, cost_method TEXT NOT NULL,"
	"  opened INTEGER, closed INTEGER, notes TEXT, created_at INTEGER NOT NULL);"
	"CREATE TABLE imports ("
	"  id INTEGER PRIMARY KEY, format TEXT NOT NULL, file TEXT, imported_at INTEGER NOT NULL,"
	"  rows INTEGER NOT NULL, added INTEGER NOT NULL, duplicates INTEGER NOT NULL,"
	"  skipped INTEGER NOT NULL, warnings INTEGER NOT NULL);"
	"CREATE TABLE transactions ("
	"  id INTEGER PRIMARY KEY, account_id INTEGER NOT NULL, day INTEGER NOT NULL, settle_day INTEGER,"
	"  kind TEXT NOT NULL, symbol TEXT, quantity INTEGER NOT NULL DEFAULT 0,"
	"  price INTEGER NOT NULL DEFAULT 0, amount INTEGER NOT NULL DEFAULT 0,"
	"  fees INTEGER NOT NULL DEFAULT 0, currency TEXT NOT NULL, description TEXT,"
	"  fingerprint TEXT, import_id INTEGER, created_at INTEGER NOT NULL,"
	"  UNIQUE (account_id, fingerprint));"
	"CREATE INDEX transactions_by_account_day ON transactions (account_id, day);"
	"CREATE INDEX transactions_by_symbol ON transactions (symbol);"
	"CREATE TABLE holdings_reported ("
	"  account_id INTEGER NOT NULL, day INTEGER NOT NULL, symbol TEXT NOT NULL,"
	"  quantity INTEGER NOT NULL, cost INTEGER, basis_known INTEGER NOT NULL, import_id INTEGER,"
	"  PRIMARY KEY (account_id, day, symbol));";

static const gchar migration_3_down[] =
	"DROP TABLE holdings_reported; DROP TABLE transactions; DROP TABLE imports; DROP TABLE accounts;";

/* 4: watchlists, portfolios, tags and saved screens */
static const gchar migration_4_up[] =
	"CREATE TABLE watchlists ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, notes TEXT, created_at INTEGER NOT NULL);"
	"CREATE TABLE watchlist_items ("
	"  watchlist_id INTEGER NOT NULL, symbol TEXT NOT NULL, position INTEGER NOT NULL,"
	"  note TEXT, target_price INTEGER, added INTEGER NOT NULL,"
	"  PRIMARY KEY (watchlist_id, symbol));"
	"CREATE TABLE portfolios ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, description TEXT, created_at INTEGER NOT NULL);"
	"CREATE TABLE portfolio_accounts ("
	"  portfolio_id INTEGER NOT NULL, account_id INTEGER NOT NULL, PRIMARY KEY (portfolio_id, account_id));"
	"CREATE TABLE portfolio_holdings ("
	"  portfolio_id INTEGER NOT NULL, symbol TEXT NOT NULL, quantity INTEGER NOT NULL, cost INTEGER,"
	"  PRIMARY KEY (portfolio_id, symbol));"
	"CREATE TABLE portfolio_targets ("
	"  portfolio_id INTEGER NOT NULL, sleeve TEXT NOT NULL, weight REAL NOT NULL, selector TEXT NOT NULL,"
	"  position INTEGER NOT NULL, PRIMARY KEY (portfolio_id, sleeve));"
	"CREATE TABLE tags ("
	"  symbol TEXT NOT NULL, tag TEXT NOT NULL, source TEXT NOT NULL, noted_at INTEGER NOT NULL,"
	"  PRIMARY KEY (symbol, tag, source));"
	"CREATE INDEX tags_by_tag ON tags (tag);"
	"CREATE TABLE screens ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, description TEXT, query TEXT NOT NULL,"
	"  updated_at INTEGER NOT NULL);";

static const gchar migration_4_down[] =
	"DROP TABLE screens; DROP TABLE tags; DROP TABLE portfolio_targets; DROP TABLE portfolio_holdings;"
	"DROP TABLE portfolio_accounts; DROP TABLE portfolios; DROP TABLE watchlist_items; DROP TABLE watchlists;";

/* 5: alert rules */
static const gchar migration_5_up[] =
	"CREATE TABLE alerts ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, kind TEXT NOT NULL, symbol TEXT, portfolio TEXT,"
	"  threshold REAL NOT NULL, notify TEXT, enabled INTEGER NOT NULL DEFAULT 1, last_fired INTEGER,"
	"  created_at INTEGER NOT NULL);";

static const gchar migration_5_down[] = "DROP TABLE alerts;";

/* 6: chat sessions, their messages and the images sent with them (the
 * bytes live in files beside the database; see TickerChatStore) */
static const gchar migration_6_up[] =
	"CREATE TABLE chat_sessions ("
	"  id INTEGER PRIMARY KEY, title TEXT NOT NULL, provider TEXT NOT NULL, model TEXT, effort TEXT,"
	"  permission TEXT NOT NULL DEFAULT 'read', cli_session_id TEXT, created_at INTEGER NOT NULL,"
	"  updated_at INTEGER NOT NULL);"
	"CREATE TABLE chat_messages ("
	"  id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL REFERENCES chat_sessions(id) ON DELETE CASCADE,"
	"  role TEXT NOT NULL, text TEXT NOT NULL, steps TEXT, cost_micros INTEGER NOT NULL DEFAULT -1,"
	"  created_at INTEGER NOT NULL);"
	"CREATE INDEX chat_messages_session ON chat_messages(session_id, id);"
	"CREATE TABLE chat_attachments ("
	"  id INTEGER PRIMARY KEY, message_id INTEGER NOT NULL REFERENCES chat_messages(id) ON DELETE CASCADE,"
	"  name TEXT NOT NULL, mime TEXT NOT NULL, path TEXT NOT NULL, size INTEGER NOT NULL,"
	"  width INTEGER NOT NULL DEFAULT 0, height INTEGER NOT NULL DEFAULT 0);"
	"CREATE INDEX chat_attachments_message ON chat_attachments(message_id);";

static const gchar migration_6_down[] =
	"DROP TABLE chat_attachments; DROP TABLE chat_messages; DROP TABLE chat_sessions;";

/*
 * migrate:
 * Applies every pending migration.
 */
static gboolean
migrate(
	TickerStore  *self,
	GError      **error
){
	g_autoptr(OrmMigrator) migrator = NULL;
	g_autoptr(GArray) applied = NULL;
	g_autoptr(GArray) pending = NULL;
	OrmMigration *migrations[6];
	GError *cause;
	gboolean ok;
	guint i;

	migrations[0] = orm_migration_new(1, "market data cache", migration_1_up, migration_1_down);
	migrations[1] = orm_migration_new(2, "dividend merge notes", migration_2_up, migration_2_down);
	migrations[2] = orm_migration_new(3, "accounts and transactions", migration_3_up, migration_3_down);
	migrations[3] = orm_migration_new(4, "watchlists, portfolios, tags, screens", migration_4_up, migration_4_down);
	migrations[4] = orm_migration_new(5, "alert rules", migration_5_up, migration_5_down);
	migrations[5] = orm_migration_new(6, "chat sessions", migration_6_up, migration_6_down);

	cause = NULL;
	migrator = orm_migrator_new(self->connection, (OrmMigration * const *)migrations,
		G_N_ELEMENTS(migrations), &cause);
	ok = migrator != NULL && orm_migrator_up(migrator, 0, &cause) &&
		orm_migrator_status(migrator, &applied, &pending, &cause);
	for (i = 0; i < G_N_ELEMENTS(migrations); i++)
		orm_migration_free(migrations[i]);

	if (!ok) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_STORE,
			"cannot bring the database %s up to date: %s", self->path,
			cause != NULL ? cause->message : "unknown error");
		g_clear_error(&cause);
		return FALSE;
	}
	self->schema_version = applied->len > 0 ?
		g_array_index(applied, gint64, applied->len - 1) : 0;
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * SQL helpers
 * ------------------------------------------------------------------------- */

/* collects the NULL-terminated OrmValue arguments after @sql */
static GList *
collect_params(
	va_list args
){
	GList *params;
	OrmValue *value;

	params = NULL;
	while ((value = va_arg(args, OrmValue *)) != NULL)
		params = g_list_prepend(params, value);
	return g_list_reverse(params);
}

/* restates an orm-glib failure as TICKER_ERROR_STORE */
static void
store_error(
	GError      **error,
	GError       *cause,
	const gchar  *sql
){
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_STORE, "database error: %s",
		cause != NULL ? cause->message : "unknown");
	g_debug("failing SQL: %s", sql);
	g_clear_error(&cause);
}

/**
 * ticker_store_exec: (skip)
 * @self: a store
 * @error: return location for a %TICKER_ERROR_STORE error
 * @sql: a statement with ? placeholders
 * @...: one #OrmValue (transfer full) per placeholder, then %NULL
 *
 * Runs a statement that returns no rows, to completion.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_store_exec(
	TickerStore  *self,
	GError      **error,
	const gchar  *sql,
	...
){
	GList *params;
	GError *cause;
	gboolean ok;
	va_list args;

	va_start(args, sql);
	params = collect_params(args);
	va_end(args);

	/* execute, not query: a query result may only run its statement when
	 * it is stepped, and nobody steps the result of an INSERT */
	cause = NULL;
	ok = orm_connection_execute_with_params(self->connection, sql, params, &cause);
	g_list_free_full(params, (GDestroyNotify)orm_value_free);
	if (!ok)
		store_error(error, cause, sql);
	return ok;
}

/**
 * ticker_store_query: (skip)
 * @self: a store
 * @error: return location for a %TICKER_ERROR_STORE error
 * @sql: a query with ? placeholders
 * @...: one #OrmValue (transfer full) per placeholder, then %NULL
 *
 * Runs a query.
 *
 * Returns: (transfer full) (nullable): the rows
 */
OrmResult *
ticker_store_query(
	TickerStore  *self,
	GError      **error,
	const gchar  *sql,
	...
){
	OrmResult *result;
	GList *params;
	GError *cause;
	va_list args;

	va_start(args, sql);
	params = collect_params(args);
	va_end(args);

	cause = NULL;
	result = orm_connection_query_prepared(self->connection, sql, params, &cause);
	g_list_free_full(params, (GDestroyNotify)orm_value_free);
	if (result == NULL)
		store_error(error, cause, sql);
	return result;
}

/**
 * ticker_store_begin: (skip)
 * @self: a store
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Starts a transaction; nested calls join the outer one, and only the
 * outermost commit or rollback ends it.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_store_begin(
	TickerStore  *self,
	GError      **error
){
	GError *cause;

	if (self->transaction_depth++ > 0)
		return TRUE;
	cause = NULL;
	self->transaction = orm_connection_begin_transaction(self->connection, &cause);
	if (self->transaction == NULL) {
		self->transaction_depth = 0;
		store_error(error, cause, "BEGIN");
		return FALSE;
	}
	return TRUE;
}

/**
 * ticker_store_commit: (skip)
 * @self: a store
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Ends a ticker_store_begin(); the outermost one commits.
 *
 * Returns: %TRUE on success (on failure the transaction is rolled back)
 */
gboolean
ticker_store_commit(
	TickerStore  *self,
	GError      **error
){
	GError *cause;

	g_return_val_if_fail(self->transaction_depth > 0, FALSE);

	if (--self->transaction_depth > 0)
		return TRUE;
	cause = NULL;
	if (!orm_transaction_commit(self->transaction, &cause)) {
		orm_transaction_rollback(self->transaction, NULL);
		g_clear_object(&self->transaction);
		store_error(error, cause, "COMMIT");
		return FALSE;
	}
	g_clear_object(&self->transaction);
	return TRUE;
}

/**
 * ticker_store_rollback: (skip)
 * @self: a store
 *
 * Abandons the whole transaction, however deeply nested the call is.
 */
void
ticker_store_rollback(
	TickerStore *self
){
	if (self->transaction_depth == 0)
		return;
	self->transaction_depth = 0;
	orm_transaction_rollback(self->transaction, NULL);
	g_clear_object(&self->transaction);
}

/**
 * ticker_store_value_string: (skip)
 * @text: (nullable): text
 *
 * Returns: (transfer full): a parameter; %NULL becomes SQL NULL
 */
OrmValue *
ticker_store_value_string(
	const gchar *text
){
	return text != NULL ? orm_value_new_string(text) : orm_value_new_null();
}

/**
 * ticker_store_value_decimal: (skip)
 * @value: (nullable): a decimal
 *
 * Returns: (transfer full): a parameter holding the millionths
 */
OrmValue *
ticker_store_value_decimal(
	const TickerDecimal *value
){
	return value != NULL ? orm_value_new_integer(value->units) : orm_value_new_null();
}

/**
 * ticker_store_value_day: (skip)
 * @day: a day
 *
 * Returns: (transfer full): a parameter; %TICKER_DAY_NONE becomes SQL NULL
 */
OrmValue *
ticker_store_value_day(
	TickerDay day
){
	return ticker_day_is_valid(day) ? orm_value_new_integer(day) : orm_value_new_null();
}

/**
 * ticker_store_value_int: (skip)
 * @value: an integer
 *
 * Returns: (transfer full): a parameter
 */
OrmValue *
ticker_store_value_int(
	gint64 value
){
	return orm_value_new_integer(value);
}

/**
 * ticker_store_value_double: (skip)
 * @value: a double
 *
 * Returns: (transfer full): a parameter; NaN becomes SQL NULL
 */
OrmValue *
ticker_store_value_double(
	gdouble value
){
	return isfinite(value) ? orm_value_new_float(value) : orm_value_new_null();
}

/**
 * ticker_store_row_decimal: (skip)
 * @row: a row
 * @index: a column
 *
 * Returns: the decimal (zero for NULL)
 */
TickerDecimal
ticker_store_row_decimal(
	OrmRow *row,
	gint    index
){
	return ticker_decimal_from_units(orm_row_is_null(row, index) ? 0 : orm_row_get_integer(row, index));
}

/**
 * ticker_store_row_day: (skip)
 * @row: a row
 * @index: a column
 *
 * Returns: the day, or %TICKER_DAY_NONE for NULL
 */
TickerDay
ticker_store_row_day(
	OrmRow *row,
	gint    index
){
	return orm_row_is_null(row, index) ? TICKER_DAY_NONE : (TickerDay)orm_row_get_integer(row, index);
}

/**
 * ticker_store_row_string: (skip)
 * @row: a row
 * @index: a column
 *
 * Returns: (transfer none) (nullable): the text, or %NULL
 */
const gchar *
ticker_store_row_string(
	OrmRow *row,
	gint    index
){
	return orm_row_is_null(row, index) ? NULL : orm_row_get_string(row, index);
}

/* the capability's nick, the key the fetch log uses */
static const gchar *
capability_nick(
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

/* an enum's nick for storage */
static const gchar *
nick_of(
	GType enum_type,
	gint  value
){
	GEnumClass *klass;
	GEnumValue *found;
	const gchar *nick;

	klass = g_type_class_ref(enum_type);
	found = g_enum_get_value(klass, value);
	nick = found != NULL ? found->value_nick : NULL;
	g_type_class_unref(klass);
	return nick;
}

/* an enum value from its stored nick, @fallback when unknown */
static gint
value_of(
	GType        enum_type,
	const gchar *nick,
	gint         fallback
){
	GEnumClass *klass;
	GEnumValue *found;
	gint value;

	if (nick == NULL)
		return fallback;
	klass = g_type_class_ref(enum_type);
	found = g_enum_get_value_by_nick(klass, nick);
	value = found != NULL ? found->value : fallback;
	g_type_class_unref(klass);
	return value;
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_store_dispose(
	GObject *object
){
	TickerStore *self;

	self = TICKER_STORE(object);
	ticker_store_rollback(self);
	if (self->connection != NULL)
		orm_connection_close(self->connection);
	g_clear_object(&self->connection);
	g_clear_object(&self->engine);

	G_OBJECT_CLASS(ticker_store_parent_class)->dispose(object);
}

static void
ticker_store_finalize(
	GObject *object
){
	g_free(TICKER_STORE(object)->path);

	G_OBJECT_CLASS(ticker_store_parent_class)->finalize(object);
}

static void
ticker_store_class_init(
	TickerStoreClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = ticker_store_dispose;
	object_class->finalize = ticker_store_finalize;
}

static void
ticker_store_init(
	TickerStore *self
){
	(void)self;
}

/**
 * ticker_store_new:
 * @path: the database file, or ":memory:" for a private in-memory one
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Opens (creating when needed) a database and brings its schema up to
 * date. The file's directory is created with mode 0700.
 *
 * Returns: (transfer full) (nullable): the store
 */
TickerStore *
ticker_store_new(
	const gchar  *path,
	GError      **error
){
	g_autoptr(TickerStore) self = NULL;
	GError *cause;

	g_return_val_if_fail(path != NULL, NULL);

	if (strcmp(path, ":memory:") != 0) {
		g_autofree gchar *dir = NULL;

		dir = g_path_get_dirname(path);
		if (g_mkdir_with_parents(dir, 0700) != 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_IO, "cannot create %s: %s", dir,
				g_strerror(errno));
			return NULL;
		}
	}

	self = g_object_new(TICKER_TYPE_STORE, NULL);
	self->path = g_strdup(path);
	cause = NULL;
	self->engine = orm_engine_new_sqlite(path, &cause);
	if (self->engine != NULL)
		self->connection = orm_engine_connect(self->engine, &cause);
	if (self->connection == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_STORE, "cannot open the database %s: %s",
			path, cause != NULL ? cause->message : "unknown error");
		g_clear_error(&cause);
		return NULL;
	}

	/* WAL lets a GUI read while a CLI import writes; in-memory has no WAL */
	if (strcmp(path, ":memory:") != 0 &&
	    !orm_connection_execute(self->connection, "PRAGMA journal_mode = WAL", &cause)) {
		store_error(error, cause, "PRAGMA journal_mode");
		return NULL;
	}
	if (!migrate(self, error))
		return NULL;
	return g_steal_pointer(&self);
}

/**
 * ticker_store_get_path:
 * @self: a store
 *
 * Returns: (transfer none): the database path
 */
const gchar *
ticker_store_get_path(
	TickerStore *self
){
	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);

	return self->path;
}

/**
 * ticker_store_get_schema_version:
 * @self: a store
 *
 * Returns: the newest migration applied
 */
gint64
ticker_store_get_schema_version(
	TickerStore *self
){
	g_return_val_if_fail(TICKER_IS_STORE(self), 0);

	return self->schema_version;
}

/* ---------------------------------------------------------------------------
 * Profiles
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_put_profile:
 * @self: a store
 * @profile: a profile
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves (or replaces) what is known about a symbol.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_store_put_profile(
	TickerStore          *self,
	const TickerProfile  *profile,
	GError              **error
){
	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(profile != NULL, FALSE);

	return ticker_store_exec(self, error,
		"INSERT INTO instruments (symbol, kind, fund_kind, name, exchange, currency, sector,"
		" industry, country, description, website, cik, cusip, isin, provider, fetched_at)"
		" VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"
		" ON CONFLICT (symbol) DO UPDATE SET kind = excluded.kind,"
		" fund_kind = excluded.fund_kind, name = excluded.name, exchange = excluded.exchange,"
		" currency = excluded.currency, sector = excluded.sector, industry = excluded.industry,"
		" country = excluded.country, description = excluded.description,"
		" website = excluded.website, cik = excluded.cik, cusip = excluded.cusip,"
		" isin = excluded.isin, provider = excluded.provider, fetched_at = excluded.fetched_at",
		ticker_store_value_string(profile->symbol),
		ticker_store_value_string(nick_of(TICKER_TYPE_INSTRUMENT_KIND, profile->kind)),
		ticker_store_value_string(profile->kind == TICKER_INSTRUMENT_KIND_FUND ?
			nick_of(TICKER_TYPE_FUND_KIND, profile->fund_kind) : NULL),
		ticker_store_value_string(profile->name),
		ticker_store_value_string(profile->exchange),
		ticker_store_value_string(profile->currency),
		ticker_store_value_string(profile->sector),
		ticker_store_value_string(profile->industry),
		ticker_store_value_string(profile->country),
		ticker_store_value_string(profile->description),
		ticker_store_value_string(profile->website),
		ticker_store_value_string(profile->cik),
		ticker_store_value_string(profile->cusip),
		ticker_store_value_string(profile->isin),
		ticker_store_value_string(profile->provider),
		ticker_store_value_int(profile->fetched_at),
		NULL);
}

/**
 * ticker_store_get_profile:
 * @self: a store
 * @symbol: a symbol
 * @error: return location for a %TICKER_ERROR error
 *
 * Returns: (transfer full) (nullable): the profile, or %NULL with
 *   %TICKER_ERROR_NOT_FOUND
 */
TickerProfile *
ticker_store_get_profile(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	TickerProfile *profile;
	OrmRow *row;
	static const gchar *fields[] = {
		"name", "exchange", "currency", "sector", "industry", "country",
		"description", "website", "cik", "cusip", "isin", "provider"
	};
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT kind, fund_kind, name, exchange, currency, sector, industry, country,"
		" description, website, cik, cusip, isin, provider, fetched_at"
		" FROM instruments WHERE symbol = ?",
		ticker_store_value_string(symbol), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "nothing is known about '%s'",
			symbol);
		return NULL;
	}
	row = orm_result_get_row(result);
	profile = ticker_profile_new(symbol, value_of(TICKER_TYPE_INSTRUMENT_KIND,
		ticker_store_row_string(row, 0), TICKER_INSTRUMENT_KIND_UNKNOWN));
	profile->fund_kind = value_of(TICKER_TYPE_FUND_KIND, ticker_store_row_string(row, 1),
		TICKER_FUND_KIND_ETF);
	for (i = 0; i < G_N_ELEMENTS(fields); i++)
		ticker_profile_set_string(profile, fields[i], ticker_store_row_string(row, (gint)i + 2));
	profile->fetched_at = orm_row_get_integer(row, 14);
	return profile;
}

/**
 * ticker_store_list_symbols:
 * @self: a store
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (nullable): every symbol with a saved profile,
 *   sorted
 */
GStrv
ticker_store_list_symbols(
	TickerStore  *self,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GStrvBuilder) builder = NULL;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);

	result = ticker_store_query(self, error, "SELECT symbol FROM instruments ORDER BY symbol", NULL);
	if (result == NULL)
		return NULL;
	builder = g_strv_builder_new();
	while (orm_result_next(result))
		g_strv_builder_add(builder, orm_row_get_string(orm_result_get_row(result), 0));
	return g_strv_builder_end(builder);
}

/* ---------------------------------------------------------------------------
 * Quotes
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_put_quote:
 * @self: a store
 * @quote: a quote
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves the latest quote of a symbol, replacing the previous one.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_store_put_quote(
	TickerStore        *self,
	const TickerQuote  *quote,
	GError            **error
){
	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(quote != NULL, FALSE);

	return ticker_store_exec(self, error,
		"INSERT OR REPLACE INTO quotes (symbol, currency, price, previous_close, open, high,"
		" low, volume, market_time, provider, fetched_at) VALUES (?,?,?,?,?,?,?,?,?,?,?)",
		ticker_store_value_string(quote->symbol),
		ticker_store_value_string(quote->currency),
		ticker_store_value_decimal(&quote->price),
		ticker_store_value_decimal(quote->has_previous_close ? &quote->previous_close : NULL),
		ticker_store_value_decimal(quote->has_range ? &quote->open : NULL),
		ticker_store_value_decimal(quote->has_range ? &quote->high : NULL),
		ticker_store_value_decimal(quote->has_range ? &quote->low : NULL),
		quote->volume >= 0 ? ticker_store_value_int(quote->volume) : orm_value_new_null(),
		quote->market_time != 0 ? ticker_store_value_int(quote->market_time) : orm_value_new_null(),
		ticker_store_value_string(quote->provider),
		ticker_store_value_int(quote->fetched_at),
		NULL);
}

/**
 * ticker_store_get_quote:
 * @self: a store
 * @symbol: a symbol
 * @error: return location for a %TICKER_ERROR error
 *
 * Returns: (transfer full) (nullable): the saved quote, or %NULL with
 *   %TICKER_ERROR_NOT_FOUND
 */
TickerQuote *
ticker_store_get_quote(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	TickerQuote *quote;
	TickerDecimal price;
	OrmRow *row;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT currency, price, previous_close, open, high, low, volume, market_time,"
		" provider, fetched_at FROM quotes WHERE symbol = ?",
		ticker_store_value_string(symbol), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no saved quote for '%s'", symbol);
		return NULL;
	}
	row = orm_result_get_row(result);
	price = ticker_store_row_decimal(row, 1);
	quote = ticker_quote_new(symbol, ticker_store_row_string(row, 0), &price);
	quote->has_previous_close = !orm_row_is_null(row, 2);
	quote->previous_close = ticker_store_row_decimal(row, 2);
	quote->has_range = !orm_row_is_null(row, 3);
	quote->open = ticker_store_row_decimal(row, 3);
	quote->high = ticker_store_row_decimal(row, 4);
	quote->low = ticker_store_row_decimal(row, 5);
	quote->volume = orm_row_is_null(row, 6) ? -1 : orm_row_get_integer(row, 6);
	quote->market_time = orm_row_is_null(row, 7) ? 0 : orm_row_get_integer(row, 7);
	ticker_quote_set_provider(quote, ticker_store_row_string(row, 8));
	quote->fetched_at = orm_row_get_integer(row, 9);
	return quote;
}

/* ---------------------------------------------------------------------------
 * Bars
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_put_bars:
 * @self: a store
 * @series: bars
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves bars in one transaction, replacing any saved for the same days.
 *
 * Returns: %TRUE on success; on failure nothing is saved
 */
gboolean
ticker_store_put_bars(
	TickerStore            *self,
	const TickerBarSeries  *series,
	GError                **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(series != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	for (i = 0; i < ticker_bar_series_get_n_bars(series); i++) {
		const TickerBar *bar;

		bar = ticker_bar_series_get_bar(series, i);
		if (!ticker_store_exec(self, error,
				"INSERT OR REPLACE INTO bars (symbol, day, open, high, low, close, adj_close,"
				" volume, currency, provider) VALUES (?,?,?,?,?,?,?,?,?,?)",
				ticker_store_value_string(series->symbol),
				ticker_store_value_int(bar->day),
				ticker_store_value_decimal(&bar->open),
				ticker_store_value_decimal(&bar->high),
				ticker_store_value_decimal(&bar->low),
				ticker_store_value_decimal(&bar->close),
				ticker_store_value_decimal(&bar->adj_close),
				bar->volume >= 0 ? ticker_store_value_int(bar->volume) : orm_value_new_null(),
				ticker_store_value_string(series->currency),
				ticker_store_value_string(series->provider),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_get_bars:
 * @self: a store
 * @symbol: a symbol
 * @from: the first day, or %TICKER_DAY_NONE
 * @to: the last day, or %TICKER_DAY_NONE
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (nullable): the saved bars, possibly none
 */
TickerBarSeries *
ticker_store_get_bars(
	TickerStore  *self,
	const gchar  *symbol,
	TickerDay     from,
	TickerDay     to,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	TickerBarSeries *series;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT day, open, high, low, close, adj_close, volume, currency, provider"
		" FROM bars WHERE symbol = ? AND day BETWEEN ? AND ? ORDER BY day",
		ticker_store_value_string(symbol),
		ticker_store_value_int(from == TICKER_DAY_NONE ? TICKER_DAY_MIN : from),
		ticker_store_value_int(to == TICKER_DAY_NONE ? TICKER_DAY_MAX : to),
		NULL);
	if (result == NULL)
		return NULL;
	series = NULL;
	while (orm_result_next(result)) {
		OrmRow *row;
		TickerBar bar;

		row = orm_result_get_row(result);
		if (series == NULL) {
			series = ticker_bar_series_new(symbol, ticker_store_row_string(row, 7),
				TICKER_BAR_INTERVAL_DAY);
			ticker_bar_series_set_provider(series, ticker_store_row_string(row, 8));
		}
		bar.day = (TickerDay)orm_row_get_integer(row, 0);
		bar.open = ticker_store_row_decimal(row, 1);
		bar.high = ticker_store_row_decimal(row, 2);
		bar.low = ticker_store_row_decimal(row, 3);
		bar.close = ticker_store_row_decimal(row, 4);
		bar.adj_close = ticker_store_row_decimal(row, 5);
		bar.volume = orm_row_is_null(row, 6) ? -1 : orm_row_get_integer(row, 6);
		ticker_bar_series_add(series, &bar);
	}
	if (series == NULL)
		series = ticker_bar_series_new(symbol, NULL, TICKER_BAR_INTERVAL_DAY);
	return series;
}

/* ---------------------------------------------------------------------------
 * Dividends and splits
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_put_dividends:
 * @self: a store
 * @dividends: (element-type TickerDividend): dividends
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves dividends in one transaction; a dividend with the same symbol,
 * ex-day and kind as a saved one replaces it.
 *
 * Returns: %TRUE on success; on failure nothing is saved
 */
gboolean
ticker_store_put_dividends(
	TickerStore  *self,
	GPtrArray    *dividends,
	GError      **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(dividends != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *d;

		d = g_ptr_array_index(dividends, i);
		if (!ticker_store_exec(self, error,
				"INSERT OR REPLACE INTO dividends (symbol, ex_day, kind, amount, adjusted_amount,"
				" currency, declared_day, record_day, pay_day, frequency, provider, fetched_at)"
				" VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
				ticker_store_value_string(d->symbol),
				ticker_store_value_int(d->ex_day),
				ticker_store_value_string(nick_of(TICKER_TYPE_DIVIDEND_KIND, d->kind)),
				ticker_store_value_decimal(&d->amount),
				ticker_store_value_decimal(&d->adjusted_amount),
				ticker_store_value_string(d->currency),
				ticker_store_value_day(d->declared_day),
				ticker_store_value_day(d->record_day),
				ticker_store_value_day(d->pay_day),
				ticker_store_value_string(nick_of(TICKER_TYPE_DIVIDEND_FREQUENCY, d->frequency)),
				ticker_store_value_string(d->provider),
				ticker_store_value_int(d->fetched_at),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_replace_dividends:
 * @self: a store
 * @symbol: the symbol
 * @dividends: (element-type TickerDividend): its whole dividend history
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Replaces everything stored about @symbol's dividends with @dividends,
 * in one transaction: a payment a provider has since moved by a day (or
 * withdrawn) does not linger beside the corrected one.
 *
 * Returns: %FALSE on failure (nothing is changed)
 */
gboolean
ticker_store_replace_dividends(
	TickerStore  *self,
	const gchar  *symbol,
	GPtrArray    *dividends,
	GError      **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(symbol != NULL && dividends != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	if (!ticker_store_exec(self, error, "DELETE FROM dividends WHERE symbol = ?",
			ticker_store_value_string(symbol), NULL)) {
		ticker_store_rollback(self);
		return FALSE;
	}
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *d = g_ptr_array_index(dividends, i);

		if (g_strcmp0(d->symbol, symbol) != 0)
			continue;
		if (!ticker_store_exec(self, error,
				"INSERT OR REPLACE INTO dividends (symbol, ex_day, kind, amount, adjusted_amount,"
				" currency, declared_day, record_day, pay_day, frequency, provider, fetched_at)"
				" VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
				ticker_store_value_string(d->symbol),
				ticker_store_value_int(d->ex_day),
				ticker_store_value_string(nick_of(TICKER_TYPE_DIVIDEND_KIND, d->kind)),
				ticker_store_value_decimal(&d->amount),
				ticker_store_value_decimal(&d->adjusted_amount),
				ticker_store_value_string(d->currency),
				ticker_store_value_day(d->declared_day),
				ticker_store_value_day(d->record_day),
				ticker_store_value_day(d->pay_day),
				ticker_store_value_string(nick_of(TICKER_TYPE_DIVIDEND_FREQUENCY, d->frequency)),
				ticker_store_value_string(d->provider),
				ticker_store_value_int(d->fetched_at),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_put_dividend_notes:
 * @self: a store
 * @symbol: the symbol
 * @notes: (element-type utf8): what the last merge noticed, possibly nothing
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Replaces the symbol's dividend notes.
 *
 * Returns: %FALSE on failure
 */
gboolean
ticker_store_put_dividend_notes(
	TickerStore  *self,
	const gchar  *symbol,
	GPtrArray    *notes,
	GError      **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(symbol != NULL && notes != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	if (!ticker_store_exec(self, error, "DELETE FROM dividend_notes WHERE symbol = ?",
			ticker_store_value_string(symbol), NULL)) {
		ticker_store_rollback(self);
		return FALSE;
	}
	for (i = 0; i < notes->len; i++) {
		if (!ticker_store_exec(self, error,
				"INSERT OR IGNORE INTO dividend_notes (symbol, note, noted_at) VALUES (?,?,?)",
				ticker_store_value_string(symbol),
				ticker_store_value_string(g_ptr_array_index(notes, i)),
				ticker_store_value_int(g_get_real_time()),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_get_dividend_notes:
 * @self: a store
 * @symbol: the symbol
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (nullable): the notes of the symbol's last
 *   dividend merge, possibly none
 */
GStrv
ticker_store_get_dividend_notes(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	GStrvBuilder *builder;
	GStrv notes;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error, "SELECT note FROM dividend_notes WHERE symbol = ? ORDER BY note",
		ticker_store_value_string(symbol), NULL);
	if (result == NULL)
		return NULL;
	builder = g_strv_builder_new();
	while (orm_result_next(result))
		g_strv_builder_add(builder, ticker_store_row_string(orm_result_get_row(result), 0));
	notes = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return notes;
}

/**
 * ticker_store_get_dividends:
 * @self: a store
 * @symbol: a symbol
 * @from: the first ex-day, or %TICKER_DAY_NONE
 * @to: the last ex-day, or %TICKER_DAY_NONE
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer container) (element-type TickerDividend) (nullable):
 *   the saved dividends in ex-day order, possibly none
 */
GPtrArray *
ticker_store_get_dividends(
	TickerStore  *self,
	const gchar  *symbol,
	TickerDay     from,
	TickerDay     to,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *dividends;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT ex_day, kind, amount, adjusted_amount, currency, declared_day, record_day,"
		" pay_day, frequency, provider, fetched_at FROM dividends"
		" WHERE symbol = ? AND ex_day BETWEEN ? AND ? ORDER BY ex_day, kind",
		ticker_store_value_string(symbol),
		ticker_store_value_int(from == TICKER_DAY_NONE ? TICKER_DAY_MIN : from),
		ticker_store_value_int(to == TICKER_DAY_NONE ? TICKER_DAY_MAX : to),
		NULL);
	if (result == NULL)
		return NULL;
	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	while (orm_result_next(result)) {
		TickerDividend *d;
		TickerDecimal amount;
		OrmRow *row;

		row = orm_result_get_row(result);
		amount = ticker_store_row_decimal(row, 2);
		d = ticker_dividend_new(symbol, ticker_store_row_string(row, 4),
			(TickerDay)orm_row_get_integer(row, 0), &amount);
		d->kind = value_of(TICKER_TYPE_DIVIDEND_KIND, ticker_store_row_string(row, 1),
			TICKER_DIVIDEND_KIND_REGULAR);
		d->adjusted_amount = ticker_store_row_decimal(row, 3);
		d->declared_day = ticker_store_row_day(row, 5);
		d->record_day = ticker_store_row_day(row, 6);
		d->pay_day = ticker_store_row_day(row, 7);
		d->frequency = value_of(TICKER_TYPE_DIVIDEND_FREQUENCY, ticker_store_row_string(row, 8),
			TICKER_DIVIDEND_FREQUENCY_UNKNOWN);
		ticker_dividend_set_provider(d, ticker_store_row_string(row, 9));
		d->fetched_at = orm_row_get_integer(row, 10);
		g_ptr_array_add(dividends, d);
	}
	/* sort by the enum order, not the stored nick's alphabetical order */
	g_ptr_array_sort_values(dividends, (GCompareFunc)ticker_dividend_compare);
	return dividends;
}

/**
 * ticker_store_put_splits:
 * @self: a store
 * @splits: (element-type TickerSplit): splits
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves splits in one transaction.
 *
 * Returns: %TRUE on success; on failure nothing is saved
 */
gboolean
ticker_store_put_splits(
	TickerStore  *self,
	GPtrArray    *splits,
	GError      **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(splits != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	for (i = 0; i < splits->len; i++) {
		TickerSplit *s;

		s = g_ptr_array_index(splits, i);
		if (!ticker_store_exec(self, error,
				"INSERT OR REPLACE INTO splits (symbol, day, numerator, denominator, provider)"
				" VALUES (?,?,?,?,?)",
				ticker_store_value_string(s->symbol),
				ticker_store_value_int(s->day),
				ticker_store_value_int(s->numerator),
				ticker_store_value_int(s->denominator),
				ticker_store_value_string(s->provider),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_get_splits:
 * @self: a store
 * @symbol: a symbol
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer container) (element-type TickerSplit) (nullable): the
 *   saved splits in day order, possibly none
 */
GPtrArray *
ticker_store_get_splits(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *splits;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT day, numerator, denominator, provider FROM splits WHERE symbol = ? ORDER BY day",
		ticker_store_value_string(symbol), NULL);
	if (result == NULL)
		return NULL;
	splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	while (orm_result_next(result)) {
		TickerSplit *split;
		OrmRow *row;

		row = orm_result_get_row(result);
		split = ticker_split_new(symbol, (TickerDay)orm_row_get_integer(row, 0),
			(guint32)orm_row_get_integer(row, 1), (guint32)orm_row_get_integer(row, 2));
		ticker_split_set_provider(split, ticker_store_row_string(row, 3));
		g_ptr_array_add(splits, split);
	}
	return splits;
}

/* ---------------------------------------------------------------------------
 * Fundamentals and metric histories
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_put_fundamentals:
 * @self: a store
 * @fundamentals: a snapshot
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Replaces the saved snapshot of the symbol: metrics the new snapshot
 * does not have are removed, so a stale figure never lingers.
 *
 * Returns: %TRUE on success; on failure nothing changes
 */
gboolean
ticker_store_put_fundamentals(
	TickerStore               *self,
	const TickerFundamentals  *fundamentals,
	GError                   **error
){
	g_auto(GStrv) metrics = NULL;
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(fundamentals != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	if (!ticker_store_exec(self, error, "DELETE FROM fundamentals WHERE symbol = ?",
			ticker_store_value_string(fundamentals->symbol), NULL)) {
		ticker_store_rollback(self);
		return FALSE;
	}
	metrics = ticker_fundamentals_list_metrics(fundamentals);
	for (i = 0; metrics[i] != NULL; i++) {
		gdouble value;

		ticker_fundamentals_get(fundamentals, metrics[i], &value);
		if (!ticker_store_exec(self, error,
				"INSERT INTO fundamentals (symbol, metric, value, as_of, provider, fetched_at)"
				" VALUES (?,?,?,?,?,?)",
				ticker_store_value_string(fundamentals->symbol),
				ticker_store_value_string(metrics[i]),
				ticker_store_value_double(value),
				ticker_store_value_day(fundamentals->as_of),
				ticker_store_value_string(fundamentals->provider),
				ticker_store_value_int(fundamentals->fetched_at),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_get_fundamentals:
 * @self: a store
 * @symbol: a symbol
 * @error: return location for a %TICKER_ERROR error
 *
 * Returns: (transfer full) (nullable): the saved snapshot, or %NULL with
 *   %TICKER_ERROR_NOT_FOUND when none is saved
 */
TickerFundamentals *
ticker_store_get_fundamentals(
	TickerStore  *self,
	const gchar  *symbol,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	TickerFundamentals *fundamentals;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT metric, value, as_of, provider, fetched_at FROM fundamentals WHERE symbol = ?",
		ticker_store_value_string(symbol), NULL);
	if (result == NULL)
		return NULL;
	fundamentals = NULL;
	while (orm_result_next(result)) {
		OrmRow *row;

		row = orm_result_get_row(result);
		if (fundamentals == NULL) {
			fundamentals = ticker_fundamentals_new(symbol);
			fundamentals->as_of = ticker_store_row_day(row, 2);
			ticker_fundamentals_set_provider(fundamentals, ticker_store_row_string(row, 3));
			fundamentals->fetched_at = orm_row_get_integer(row, 4);
		}
		ticker_fundamentals_set(fundamentals, orm_row_get_string(row, 0), orm_row_get_float(row, 1));
	}
	if (fundamentals == NULL)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no saved fundamentals for '%s'",
			symbol);
	return fundamentals;
}

/**
 * ticker_store_put_metric_series:
 * @self: a store
 * @series: a metric history
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Saves a metric history in one transaction, replacing points with the
 * same period.
 *
 * Returns: %TRUE on success; on failure nothing is saved
 */
gboolean
ticker_store_put_metric_series(
	TickerStore               *self,
	const TickerMetricSeries  *series,
	GError                   **error
){
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(series != NULL, FALSE);

	if (!ticker_store_begin(self, error))
		return FALSE;
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *p;

		p = ticker_metric_series_get_point(series, i);
		if (!ticker_store_exec(self, error,
				"INSERT OR REPLACE INTO metric_points (symbol, metric, period_end, fiscal_period,"
				" fiscal_year, value, unit, filed, provider) VALUES (?,?,?,?,?,?,?,?,?)",
				ticker_store_value_string(series->symbol),
				ticker_store_value_string(series->metric),
				ticker_store_value_int(p->period_end),
				ticker_store_value_string(p->fiscal_period),
				ticker_store_value_int(p->fiscal_year),
				ticker_store_value_double(p->value),
				ticker_store_value_string(series->unit),
				ticker_store_value_day(p->filed),
				ticker_store_value_string(series->provider),
				NULL)) {
			ticker_store_rollback(self);
			return FALSE;
		}
	}
	return ticker_store_commit(self, error);
}

/**
 * ticker_store_get_metric_series:
 * @self: a store
 * @symbol: a symbol
 * @metric: a metric name
 * @error: return location for a %TICKER_ERROR error
 *
 * Returns: (transfer full) (nullable): the saved history, or %NULL with
 *   %TICKER_ERROR_NOT_FOUND when none is saved
 */
TickerMetricSeries *
ticker_store_get_metric_series(
	TickerStore  *self,
	const gchar  *symbol,
	const gchar  *metric,
	GError      **error
){
	g_autoptr(OrmResult) result = NULL;
	TickerMetricSeries *series;

	g_return_val_if_fail(TICKER_IS_STORE(self), NULL);
	g_return_val_if_fail(symbol != NULL && metric != NULL, NULL);

	result = ticker_store_query(self, error,
		"SELECT period_end, fiscal_period, fiscal_year, value, unit, filed, provider"
		" FROM metric_points WHERE symbol = ? AND metric = ? ORDER BY period_end, fiscal_period",
		ticker_store_value_string(symbol), ticker_store_value_string(metric), NULL);
	if (result == NULL)
		return NULL;
	series = NULL;
	while (orm_result_next(result)) {
		TickerMetricPoint point;
		OrmRow *row;

		row = orm_result_get_row(result);
		if (series == NULL) {
			series = ticker_metric_series_new(symbol, metric, ticker_store_row_string(row, 4));
			ticker_metric_series_set_provider(series, ticker_store_row_string(row, 6));
		}
		memset(&point, 0, sizeof point);
		point.period_end = (TickerDay)orm_row_get_integer(row, 0);
		g_strlcpy(point.fiscal_period, ticker_store_row_string(row, 1) != NULL ?
			ticker_store_row_string(row, 1) : "", sizeof point.fiscal_period);
		point.fiscal_year = (gint)orm_row_get_integer(row, 2);
		point.value = orm_row_get_float(row, 3);
		point.filed = ticker_store_row_day(row, 5);
		ticker_metric_series_add(series, &point);
	}
	if (series == NULL)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no saved '%s' history for '%s'",
			metric, symbol);
	return series;
}

/* ---------------------------------------------------------------------------
 * Cache freshness
 * ------------------------------------------------------------------------- */

/**
 * ticker_store_forget_provider:
 * @self: a store
 * @provider: a provider's name ("demo")
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Drops everything @provider supplied -- bars, dividends, splits, quotes,
 * fundamentals, reported metrics, profiles -- and the record of having
 * fetched it, so the next request asks the providers in use again. The
 * demo market's synthetic data is forgotten this way when demo mode is
 * off, so it is never shown as real.
 *
 * Returns: how many fetches were forgotten (0 when there were none), or
 *   -1 with @error set
 */
gint
ticker_store_forget_provider(
	TickerStore  *self,
	const gchar  *provider,
	GError      **error
){
	static const gchar *tables[] = {
		"bars", "dividends", "splits", "quotes", "fundamentals", "metric_points", "instruments"
	};
	g_autoptr(OrmResult) result = NULL;
	gint64 fetches;
	guint i;

	g_return_val_if_fail(TICKER_IS_STORE(self), -1);
	g_return_val_if_fail(provider != NULL, -1);

	/* the fetch log (a row per symbol and capability) says whether there
	 * is anything to forget: most opens find nothing and stop here */
	result = ticker_store_query(self, error, "SELECT count(*) FROM fetches WHERE provider = ?",
		ticker_store_value_string(provider), NULL);
	if (result == NULL)
		return -1;
	fetches = orm_result_next(result) ? orm_row_get_integer(orm_result_get_row(result), 0) : 0;
	if (fetches == 0)
		return 0;

	if (!ticker_store_begin(self, error))
		return -1;
	for (i = 0; i < G_N_ELEMENTS(tables); i++) {
		g_autofree gchar *sql = g_strdup_printf("DELETE FROM %s WHERE provider = ?", tables[i]);

		if (!ticker_store_exec(self, error, sql, ticker_store_value_string(provider), NULL)) {
			ticker_store_rollback(self);
			return -1;
		}
	}
	if (!ticker_store_exec(self, error, "DELETE FROM fetches WHERE provider = ?",
		    ticker_store_value_string(provider), NULL) ||
	    !ticker_store_commit(self, error)) {
		ticker_store_rollback(self);
		return -1;
	}
	return (gint)fetches;
}

/**
 * ticker_store_note_fetch:
 * @self: a store
 * @symbol: a symbol
 * @capability: one capability: what was fetched
 * @provider: (nullable): who supplied it
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Records that @capability data for @symbol was fetched now; the router
 * compares this with its time-to-live before fetching again.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_store_note_fetch(
	TickerStore               *self,
	const gchar               *symbol,
	TickerProviderCapability   capability,
	const gchar               *provider,
	GError                   **error
){
	g_return_val_if_fail(TICKER_IS_STORE(self), FALSE);
	g_return_val_if_fail(symbol != NULL, FALSE);

	return ticker_store_exec(self, error,
		"INSERT OR REPLACE INTO fetches (symbol, capability, provider, fetched_at)"
		" VALUES (?,?,?,?)",
		ticker_store_value_string(symbol),
		ticker_store_value_string(capability_nick(capability)),
		ticker_store_value_string(provider),
		ticker_store_value_int(g_get_real_time()),
		NULL);
}

/**
 * ticker_store_get_fetch_time:
 * @self: a store
 * @symbol: a symbol
 * @capability: one capability
 * @provider: (out) (optional) (transfer full) (nullable): who supplied it
 *
 * Returns: when @capability data for @symbol was last fetched, in
 *   microseconds since the epoch, or 0 when never
 */
gint64
ticker_store_get_fetch_time(
	TickerStore               *self,
	const gchar               *symbol,
	TickerProviderCapability   capability,
	gchar                    **provider
){
	g_autoptr(OrmResult) result = NULL;
	OrmRow *row;

	g_return_val_if_fail(TICKER_IS_STORE(self), 0);
	g_return_val_if_fail(symbol != NULL, 0);

	if (provider != NULL)
		*provider = NULL;
	result = ticker_store_query(self, NULL,
		"SELECT fetched_at, provider FROM fetches WHERE symbol = ? AND capability = ?",
		ticker_store_value_string(symbol),
		ticker_store_value_string(capability_nick(capability)), NULL);
	if (result == NULL || !orm_result_next(result))
		return 0;
	row = orm_result_get_row(result);
	if (provider != NULL)
		*provider = g_strdup(ticker_store_row_string(row, 1));
	return orm_row_get_integer(row, 0);
}
