/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-alerts.c - alert rules in the store (migration 5) and checking
 * them (see ticker-alerts.h).
 *
 * A check fetches only what the enabled rules need, in three steps: the
 * quotes of every symbol a price or change rule names (one request), the
 * dividend record of every symbol a yield or ex-dividend rule names (one
 * request), then each portfolio a drift rule names. A rule fires at most
 * once a day: its last_fired day is stored when it fires, and a rule that
 * fired today is skipped unless the check is forced.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "../store/ticker-store-private.h"
#include "../config/ticker-yaml-private.h"

G_DEFINE_ENUM_TYPE(TickerAlertKind, ticker_alert_kind,
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_PRICE_ABOVE, "price-above"),
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_PRICE_BELOW, "price-below"),
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_CHANGE_BEYOND, "change-beyond"),
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_YIELD_ABOVE, "yield-above"),
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_EX_DIVIDEND_WITHIN, "ex-dividend-within"),
	G_DEFINE_ENUM_VALUE(TICKER_ALERT_DRIFT_BEYOND, "drift-beyond"))

G_DEFINE_BOXED_TYPE(TickerAlertRule, ticker_alert_rule, ticker_alert_rule_ref, ticker_alert_rule_unref)
G_DEFINE_BOXED_TYPE(TickerAlert, ticker_alert, ticker_alert_ref, ticker_alert_unref)

struct _TickerAlerts
{
	GObject parent_instance;

	TickerStore *store;
};

G_DEFINE_FINAL_TYPE(TickerAlerts, ticker_alerts, G_TYPE_OBJECT)

enum
{
	SIGNAL_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

#define RULE_COLUMNS "id, name, kind, symbol, portfolio, threshold, notify, enabled, last_fired"

/* ---------------------------------------------------------------------------
 * Boxed values
 * ------------------------------------------------------------------------- */

/**
 * ticker_alert_rule_new:
 * @name: its name
 * @kind: what it watches
 * @threshold: its threshold
 *
 * An enabled rule, never fired, naming no symbol or portfolio yet.
 *
 * Returns: (transfer full): the rule
 */
TickerAlertRule *
ticker_alert_rule_new(
	const gchar     *name,
	TickerAlertKind  kind,
	gdouble          threshold
){
	TickerAlertRule *self;

	g_return_val_if_fail(name != NULL, NULL);

	self = g_new0(TickerAlertRule, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->name = g_strdup(name);
	self->kind = kind;
	self->threshold = threshold;
	self->enabled = TRUE;
	self->last_fired = TICKER_DAY_NONE;
	return self;
}

/**
 * ticker_alert_rule_ref:
 * @self: a rule
 *
 * Returns: (transfer full): @self
 */
TickerAlertRule *
ticker_alert_rule_ref(
	TickerAlertRule *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_alert_rule_unref:
 * @self: a rule
 *
 * Drops a reference.
 */
void
ticker_alert_rule_unref(
	TickerAlertRule *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->symbol);
	g_free(self->portfolio);
	g_free(self->notify);
	g_free(self);
}

/**
 * ticker_alert_ref:
 * @self: an alert
 *
 * Returns: (transfer full): @self
 */
TickerAlert *
ticker_alert_ref(
	TickerAlert *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_alert_unref:
 * @self: an alert
 *
 * Drops a reference.
 */
void
ticker_alert_unref(
	TickerAlert *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	ticker_alert_rule_unref(self->rule);
	g_free(self->message);
	g_free(self);
}

static TickerAlert *
alert_new(
	TickerAlertRule *rule,
	TickerDay        day,
	gdouble          value,
	gchar           *message
){
	TickerAlert *alert = g_new0(TickerAlert, 1);

	g_atomic_ref_count_init(&alert->ref_count);
	alert->rule = ticker_alert_rule_ref(rule);
	alert->day = day;
	alert->value = value;
	alert->message = message;
	return alert;
}

/**
 * ticker_alert_notify:
 * @self: an alert
 * @error: return location for an error
 *
 * Runs the rule's notify command, if it has one, with the message as its
 * last argument and the alert in its environment; does not wait for it.
 *
 * Returns: whether it could be started (or there was none)
 */
gboolean
ticker_alert_notify(
	TickerAlert  *self,
	GError      **error
){
	g_auto(GStrv) argv = NULL;
	g_auto(GStrv) env = NULL;
	g_autoptr(GPtrArray) full = NULL;
	gchar value[G_ASCII_DTOSTR_BUF_SIZE];
	gint argc;
	gint i;

	g_return_val_if_fail(self != NULL, FALSE);

	if (self->rule->notify == NULL || *self->rule->notify == '\0')
		return TRUE;
	if (!g_shell_parse_argv(self->rule->notify, &argc, &argv, error)) {
		g_prefix_error(error, "alert %s: notify: ", self->rule->name);
		return FALSE;
	}
	full = g_ptr_array_new();
	for (i = 0; i < argc; i++)
		g_ptr_array_add(full, argv[i]);
	g_ptr_array_add(full, self->message);
	g_ptr_array_add(full, NULL);
	g_ascii_formatd(value, sizeof(value), "%.10g", self->value);
	env = g_get_environ();
	env = g_environ_setenv(env, "TICKER_ALERT_NAME", self->rule->name, TRUE);
	env = g_environ_setenv(env, "TICKER_ALERT_MESSAGE", self->message, TRUE);
	env = g_environ_setenv(env, "TICKER_ALERT_SYMBOL", self->rule->symbol != NULL ? self->rule->symbol :
		self->rule->portfolio != NULL ? self->rule->portfolio : "", TRUE);
	env = g_environ_setenv(env, "TICKER_ALERT_VALUE", value, TRUE);
	if (!g_spawn_async(NULL, (gchar **)full->pdata, env, G_SPAWN_SEARCH_PATH | G_SPAWN_STDIN_FROM_DEV_NULL, NULL,
			NULL, NULL, error)) {
		g_prefix_error(error, "alert %s: notify: ", self->rule->name);
		return FALSE;
	}
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * The store
 * ------------------------------------------------------------------------- */

static void
ticker_alerts_dispose(
	GObject *object
){
	g_clear_object(&TICKER_ALERTS(object)->store);

	G_OBJECT_CLASS(ticker_alerts_parent_class)->dispose(object);
}

static void
ticker_alerts_class_init(
	TickerAlertsClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_alerts_dispose;

	/**
	 * TickerAlerts::changed:
	 * @self: the alerts
	 *
	 * A rule was added, deleted or changed.
	 */
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
		NULL, G_TYPE_NONE, 0);
}

static void
ticker_alerts_init(
	TickerAlerts *self
){
	(void)self;
}

/**
 * ticker_alerts_new:
 * @store: the store
 *
 * Returns: (transfer full): the alert rules kept in @store
 */
TickerAlerts *
ticker_alerts_new(
	TickerStore *store
){
	TickerAlerts *self;

	g_return_val_if_fail(TICKER_IS_STORE(store), NULL);

	self = g_object_new(TICKER_TYPE_ALERTS, NULL);
	self->store = g_object_ref(store);
	return self;
}

static TickerAlertRule *
rule_from_row(
	OrmRow *row
){
	TickerAlertRule *rule;
	gint kind = 0;

	ticker_enum_from_nick(TICKER_TYPE_ALERT_KIND, ticker_store_row_string(row, 2), &kind);
	rule = ticker_alert_rule_new(ticker_store_row_string(row, 1), (TickerAlertKind)kind, orm_row_get_float(row, 5));
	rule->id = orm_row_get_integer(row, 0);
	rule->symbol = g_strdup(ticker_store_row_string(row, 3));
	rule->portfolio = g_strdup(ticker_store_row_string(row, 4));
	rule->notify = g_strdup(ticker_store_row_string(row, 6));
	rule->enabled = orm_row_get_integer(row, 7) != 0;
	rule->last_fired = ticker_store_row_day(row, 8);
	return rule;
}

/**
 * ticker_alerts_list:
 * @self: the alerts
 * @error: return location for a %TICKER_ERROR_STORE error
 *
 * Returns: (transfer full) (element-type TickerAlertRule) (nullable): every
 *   rule, by name
 */
GPtrArray *
ticker_alerts_list(
	TickerAlerts  *self,
	GError       **error
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *rules;

	g_return_val_if_fail(TICKER_IS_ALERTS(self), NULL);

	result = ticker_store_query(self->store, error, "SELECT " RULE_COLUMNS " FROM alerts ORDER BY name COLLATE NOCASE",
		NULL);
	if (result == NULL)
		return NULL;
	rules = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_alert_rule_unref);
	while (orm_result_next(result))
		g_ptr_array_add(rules, rule_from_row(orm_result_get_row(result)));
	return rules;
}

/**
 * ticker_alerts_find:
 * @self: the alerts
 * @name: a rule's name (any case)
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: (transfer full) (nullable): the rule
 */
TickerAlertRule *
ticker_alerts_find(
	TickerAlerts  *self,
	const gchar   *name,
	GError       **error
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_ALERTS(self), NULL);
	g_return_val_if_fail(name != NULL, NULL);

	result = ticker_store_query(self->store, error,
		"SELECT " RULE_COLUMNS " FROM alerts WHERE name = ? COLLATE NOCASE", ticker_store_value_string(name), NULL);
	if (result == NULL)
		return NULL;
	if (!orm_result_next(result)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "there is no alert named '%s'", name);
		return NULL;
	}
	return rule_from_row(orm_result_get_row(result));
}

/* checks what @rule needs for its kind */
static gboolean
check_rule(
	TickerAlertRule  *rule,
	GError          **error
){
	const gchar *kind = ticker_enum_to_nick(TICKER_TYPE_ALERT_KIND, rule->kind);

	if (rule->name == NULL || *g_strstrip(rule->name) == '\0') {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "an alert needs a name");
		return FALSE;
	}
	if (!isfinite(rule->threshold)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "alert %s: the threshold must be a number",
			rule->name);
		return FALSE;
	}
	if (rule->kind == TICKER_ALERT_DRIFT_BEYOND) {
		if (rule->portfolio == NULL || *rule->portfolio == '\0') {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "alert %s: %s needs a portfolio",
				rule->name, kind);
			return FALSE;
		}
	} else {
		g_autofree gchar *symbol = NULL;

		if (rule->symbol == NULL || !ticker_symbol_is_valid((symbol = ticker_symbol_normalize(rule->symbol)))) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "alert %s: %s needs a symbol", rule->name,
				kind);
			return FALSE;
		}
		g_free(rule->symbol);
		rule->symbol = g_steal_pointer(&symbol);
	}
	switch (rule->kind) {
	case TICKER_ALERT_PRICE_ABOVE:
	case TICKER_ALERT_PRICE_BELOW:
	case TICKER_ALERT_CHANGE_BEYOND:
	case TICKER_ALERT_DRIFT_BEYOND:
	case TICKER_ALERT_EX_DIVIDEND_WITHIN:
		if (rule->threshold <= 0) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "alert %s: %s needs a threshold above 0",
				rule->name, kind);
			return FALSE;
		}
		break;
	case TICKER_ALERT_YIELD_ABOVE:
		if (rule->threshold <= 0 || rule->threshold >= 1) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"alert %s: a yield is a fraction between 0 and 1 (0.05 for 5%%)", rule->name);
			return FALSE;
		}
		break;
	}
	return TRUE;
}

/**
 * ticker_alerts_add:
 * @self: the alerts
 * @rule: a rule; its id is set
 * @error: return location for an error
 *
 * Stores a rule, checked for its kind: a symbol (or a portfolio for
 * drift-beyond) and a threshold that makes sense.
 *
 * Returns: whether it was stored
 */
gboolean
ticker_alerts_add(
	TickerAlerts     *self,
	TickerAlertRule  *rule,
	GError          **error
){
	g_autoptr(TickerAlertRule) existing = NULL;
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(TICKER_IS_ALERTS(self), FALSE);
	g_return_val_if_fail(rule != NULL, FALSE);

	if (!check_rule(rule, error))
		return FALSE;
	existing = ticker_alerts_find(self, rule->name, NULL);
	if (existing != NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "there already is an alert named '%s'", rule->name);
		return FALSE;
	}
	if (!ticker_store_exec(self->store, error,
			"INSERT INTO alerts (name, kind, symbol, portfolio, threshold, notify, enabled, created_at)"
			" VALUES (?,?,?,?,?,?,?,?)",
			ticker_store_value_string(rule->name),
			ticker_store_value_string(ticker_enum_to_nick(TICKER_TYPE_ALERT_KIND, rule->kind)),
			ticker_store_value_string(rule->symbol), ticker_store_value_string(rule->portfolio),
			ticker_store_value_double(rule->threshold), ticker_store_value_string(rule->notify),
			ticker_store_value_int(rule->enabled ? 1 : 0), ticker_store_value_int(g_get_real_time()), NULL))
		return FALSE;
	result = ticker_store_query(self->store, error, "SELECT last_insert_rowid()", NULL);
	if (result != NULL && orm_result_next(result))
		rule->id = orm_row_get_integer(orm_result_get_row(result), 0);
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0);
	return TRUE;
}

/**
 * ticker_alerts_delete:
 * @self: the alerts
 * @name: a rule's name
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: whether it was deleted
 */
gboolean
ticker_alerts_delete(
	TickerAlerts  *self,
	const gchar   *name,
	GError       **error
){
	g_autoptr(TickerAlertRule) rule = NULL;

	g_return_val_if_fail(TICKER_IS_ALERTS(self), FALSE);

	rule = ticker_alerts_find(self, name, error);
	if (rule == NULL)
		return FALSE;
	if (!ticker_store_exec(self->store, error, "DELETE FROM alerts WHERE id = ?", ticker_store_value_int(rule->id),
			NULL))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0);
	return TRUE;
}

/**
 * ticker_alerts_set_enabled:
 * @self: the alerts
 * @name: a rule's name
 * @enabled: whether it is checked
 * @error: return location for a %TICKER_ERROR_NOT_FOUND error
 *
 * Returns: whether it was changed
 */
gboolean
ticker_alerts_set_enabled(
	TickerAlerts  *self,
	const gchar   *name,
	gboolean       enabled,
	GError       **error
){
	g_autoptr(TickerAlertRule) rule = NULL;

	g_return_val_if_fail(TICKER_IS_ALERTS(self), FALSE);

	rule = ticker_alerts_find(self, name, error);
	if (rule == NULL)
		return FALSE;
	if (!ticker_store_exec(self->store, error, "UPDATE alerts SET enabled = ? WHERE id = ?",
			ticker_store_value_int(enabled ? 1 : 0), ticker_store_value_int(rule->id), NULL))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0);
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Checking
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerCollections *collections;
	TickerLedger      *ledger;
	GPtrArray         *rules;       /* the rules to check */
	GPtrArray         *fired;       /* TickerAlert */
	TickerDay          today;
	guint              next_drift;  /* the next rule to look at for drift */
} CheckJob;

static void
check_job_free(
	gpointer data
){
	CheckJob *job = data;

	g_object_unref(job->collections);
	g_object_unref(job->ledger);
	g_ptr_array_unref(job->rules);
	g_ptr_array_unref(job->fired);
	g_free(job);
}

static gboolean
is_quote_kind(
	TickerAlertKind kind
){
	return kind == TICKER_ALERT_PRICE_ABOVE || kind == TICKER_ALERT_PRICE_BELOW || kind == TICKER_ALERT_CHANGE_BEYOND;
}

static gboolean
is_dividend_kind(
	TickerAlertKind kind
){
	return kind == TICKER_ALERT_YIELD_ABOVE || kind == TICKER_ALERT_EX_DIVIDEND_WITHIN;
}

/* the symbols the rules of @wanted kinds name, each once */
static GStrv
symbols_of(
	GPtrArray *rules,
	gboolean (*wanted)(TickerAlertKind)
){
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	GStrvBuilder *builder = g_strv_builder_new();
	GStrv symbols;
	guint i;

	for (i = 0; i < rules->len; i++) {
		TickerAlertRule *rule = g_ptr_array_index(rules, i);

		if (wanted(rule->kind) && rule->symbol != NULL && g_hash_table_add(seen, rule->symbol))
			g_strv_builder_add(builder, rule->symbol);
	}
	symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return symbols;
}

static void
fire(
	GTask           *task,
	TickerAlertRule *rule,
	gdouble          value,
	gchar           *message
){
	CheckJob *job = g_task_get_task_data(task);
	TickerAlerts *self = TICKER_ALERTS(g_task_get_source_object(task));

	g_ptr_array_add(job->fired, alert_new(rule, job->today, value, message));
	rule->last_fired = job->today;
	ticker_store_exec(self->store, NULL, "UPDATE alerts SET last_fired = ? WHERE id = ?",
		ticker_store_value_day(job->today), ticker_store_value_int(rule->id), NULL);
}

static void check_drift(GTask *task);

static void
on_portfolio_valued(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	CheckJob *job = g_task_get_task_data(task);
	TickerAlertRule *rule = g_ptr_array_index(job->rules, job->next_drift - 1);
	g_autoptr(TickerValuation) valuation = NULL;
	guint i;

	valuation = ticker_portfolio_value_finish(TICKER_MARKET_SERVICE(source), result, NULL);
	/* a portfolio worth nothing has no allocation to drift from */
	if (valuation != NULL && ticker_decimal_to_double(&valuation->value) > 0) {
		const TickerSleeveState *worst = NULL;

		for (i = 0; i < valuation->sleeves->len; i++) {
			const TickerSleeveState *state = g_ptr_array_index(valuation->sleeves, i);

			if (worst == NULL || fabs(state->drift) > fabs(worst->drift))
				worst = state;
		}
		if (worst != NULL && fabs(worst->drift) * 100 > rule->threshold)
			fire(task, rule, worst->drift * 100, g_strdup_printf("%s: the %s sleeve is %+.1f points from its "
				"target (%.1f%% against %.1f%%)", valuation->portfolio->name, worst->sleeve, worst->drift * 100,
				worst->actual * 100, worst->target * 100));
	}
	check_drift(task);
}

/* each drift rule's portfolio, one after another; then done */
static void
check_drift(
	GTask *task
){
	CheckJob *job = g_task_get_task_data(task);
	TickerMarketService *market = g_object_get_data(G_OBJECT(task), "ticker-market");

	while (job->next_drift < job->rules->len) {
		TickerAlertRule *rule = g_ptr_array_index(job->rules, job->next_drift++);
		g_autoptr(TickerPortfolio) portfolio = NULL;

		if (rule->kind != TICKER_ALERT_DRIFT_BEYOND)
			continue;
		portfolio = ticker_collections_get_portfolio(job->collections, rule->portfolio, NULL);
		if (portfolio == NULL)
			continue;
		ticker_portfolio_value_async(market, job->ledger, job->collections, portfolio, job->today, TICKER_FETCH_CACHED,
			g_task_get_cancellable(task), on_portfolio_valued, task);
		return;
	}
	g_task_return_pointer(task, g_ptr_array_ref(job->fired), (GDestroyNotify)g_ptr_array_unref);
	g_object_unref(task);
}

static void
on_stats(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	CheckJob *job = g_task_get_task_data(task);
	g_autoptr(GPtrArray) stats = NULL;
	guint i;
	guint j;

	stats = ticker_dividend_stats_fetch_finish(TICKER_MARKET_SERVICE(source), result, NULL, NULL);
	for (i = 0; stats != NULL && i < job->rules->len; i++) {
		TickerAlertRule *rule = g_ptr_array_index(job->rules, i);

		if (!is_dividend_kind(rule->kind))
			continue;
		for (j = 0; j < stats->len; j++) {
			TickerDividendStats *s = g_ptr_array_index(stats, j);

			if (g_strcmp0(s->symbol, rule->symbol) != 0)
				continue;
			if (rule->kind == TICKER_ALERT_YIELD_ABOVE && isfinite(s->yield) && s->yield > rule->threshold)
				fire(task, rule, s->yield, g_strdup_printf("%s yields %.2f%%, above %.2f%%", rule->symbol,
					s->yield * 100, rule->threshold * 100));
			if (rule->kind == TICKER_ALERT_EX_DIVIDEND_WITHIN && s->next_ex_day != TICKER_DAY_NONE &&
			    s->next_ex_day >= job->today && s->next_ex_day - job->today <= rule->threshold) {
				g_autofree gchar *when = ticker_day_to_iso(s->next_ex_day);
				g_autofree gchar *amount = ticker_decimal_to_string(&s->next_amount);

				fire(task, rule, (gdouble)(s->next_ex_day - job->today), g_strdup_printf("%s goes ex-dividend "
					"on %s (%s a share%s)", rule->symbol, when, amount, s->next_announced ? "" : ", projected"));
			}
		}
	}
	check_drift(task);
}

/* the dividend records the rules need, or straight on to drift */
static void
check_dividends(
	GTask *task
){
	CheckJob *job = g_task_get_task_data(task);
	TickerMarketService *market = g_object_get_data(G_OBJECT(task), "ticker-market");
	g_auto(GStrv) symbols = symbols_of(job->rules, is_dividend_kind);

	if (symbols[0] == NULL) {
		check_drift(task);
		return;
	}
	ticker_dividend_stats_fetch_async(market, (const gchar * const *)symbols, job->today, TICKER_FETCH_CACHED,
		g_task_get_cancellable(task), on_stats, task);
}

static void
on_quotes(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	CheckJob *job = g_task_get_task_data(task);
	g_autoptr(GPtrArray) quotes = NULL;
	guint i;
	guint j;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, NULL, NULL);
	for (i = 0; quotes != NULL && i < job->rules->len; i++) {
		TickerAlertRule *rule = g_ptr_array_index(job->rules, i);

		if (!is_quote_kind(rule->kind))
			continue;
		for (j = 0; j < quotes->len; j++) {
			TickerQuote *quote = g_ptr_array_index(quotes, j);
			gdouble price = ticker_decimal_to_double(&quote->price);
			g_autofree gchar *shown = ticker_decimal_to_string(&quote->price);

			if (g_strcmp0(quote->symbol, rule->symbol) != 0)
				continue;
			if (rule->kind == TICKER_ALERT_PRICE_ABOVE && price > rule->threshold)
				fire(task, rule, price, g_strdup_printf("%s is at %s, above %g", rule->symbol, shown,
					rule->threshold));
			else if (rule->kind == TICKER_ALERT_PRICE_BELOW && price < rule->threshold)
				fire(task, rule, price, g_strdup_printf("%s is at %s, below %g", rule->symbol, shown,
					rule->threshold));
			else if (rule->kind == TICKER_ALERT_CHANGE_BEYOND && quote->has_previous_close) {
				gdouble previous = ticker_decimal_to_double(&quote->previous_close);
				gdouble change = previous > 0 ? (price / previous - 1) * 100 : 0;

				if (fabs(change) > rule->threshold)
					fire(task, rule, change, g_strdup_printf("%s moved %+.2f%% today, to %s", rule->symbol, change,
						shown));
			}
		}
	}
	check_dividends(task);
}

/**
 * ticker_alerts_check_async:
 * @self: the alerts
 * @market: the market service
 * @collections: the collections (for drift rules' portfolios)
 * @ledger: the ledger (for portfolios of accounts)
 * @today: the day checked; %TICKER_DAY_NONE for today
 * @force: whether rules that fired today are checked again
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Checks every enabled rule (that has not fired today, unless forced) and
 * stores the day for each that fires. Missing data (a symbol no provider
 * knows, a portfolio deleted) fires nothing.
 */
void
ticker_alerts_check_async(
	TickerAlerts        *self,
	TickerMarketService *market,
	TickerCollections   *collections,
	TickerLedger        *ledger,
	TickerDay            today,
	gboolean             force,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GPtrArray) all = NULL;
	g_auto(GStrv) symbols = NULL;
	GTask *task;
	CheckJob *job;
	GError *error = NULL;
	guint i;

	g_return_if_fail(TICKER_IS_ALERTS(self));
	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_alerts_check_async);
	g_object_set_data_full(G_OBJECT(task), "ticker-market", g_object_ref(market), g_object_unref);
	all = ticker_alerts_list(self, &error);
	if (all == NULL) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	job = g_new0(CheckJob, 1);
	job->collections = g_object_ref(collections);
	job->ledger = g_object_ref(ledger);
	job->today = today != TICKER_DAY_NONE ? today : ticker_day_today();
	job->rules = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_alert_rule_unref);
	job->fired = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_alert_unref);
	for (i = 0; i < all->len; i++) {
		TickerAlertRule *rule = g_ptr_array_index(all, i);

		if (rule->enabled && (force || rule->last_fired != job->today))
			g_ptr_array_add(job->rules, ticker_alert_rule_ref(rule));
	}
	g_task_set_task_data(task, job, check_job_free);

	/* quotes first, when a rule needs them */
	symbols = symbols_of(job->rules, is_quote_kind);
	if (symbols[0] == NULL) {
		check_dividends(task);
		return;
	}
	ticker_market_service_quotes_async(market, (const gchar * const *)symbols, TICKER_FETCH_CACHED, cancellable,
		on_quotes, task);
}

/**
 * ticker_alerts_check_finish:
 * @self: the alerts
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (element-type TickerAlert) (nullable): the
 *   alerts that fired
 */
GPtrArray *
ticker_alerts_check_finish(
	TickerAlerts  *self,
	GAsyncResult  *result,
	GError       **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
