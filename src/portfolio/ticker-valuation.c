/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-valuation.c - a portfolio's positions, value and drift (see
 * ticker-valuation.h).
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_BOXED_TYPE(TickerValuation, ticker_valuation, ticker_valuation_ref, ticker_valuation_unref)

#define CASH_LABEL "(cash)"

static void
sleeve_state_free(
	gpointer data
){
	TickerSleeveState *state = data;

	g_free(state->sleeve);
	g_free(state->selector);
	g_ptr_array_unref(state->symbols);
	g_free(state);
}

static TickerSleeveState *
sleeve_state_new(
	const gchar *sleeve,
	const gchar *selector,
	gdouble      target
){
	TickerSleeveState *state = g_new0(TickerSleeveState, 1);

	state->sleeve = g_strdup(sleeve);
	state->selector = g_strdup(selector);
	state->target = target;
	state->symbols = g_ptr_array_new_with_free_func(g_free);
	return state;
}

/**
 * ticker_valuation_ref:
 * @self: a valuation
 *
 * Returns: (transfer full): @self
 */
TickerValuation *
ticker_valuation_ref(
	TickerValuation *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_valuation_unref:
 * @self: a valuation
 *
 * Drops a reference.
 */
void
ticker_valuation_unref(
	TickerValuation *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	ticker_portfolio_unref(self->portfolio);
	g_ptr_array_unref(self->positions);
	g_hash_table_unref(self->quotes);
	g_hash_table_unref(self->sleeve_of);
	g_ptr_array_unref(self->sleeves);
	g_ptr_array_unref(self->issues);
	g_free(self);
}

/**
 * ticker_valuation_find_sleeve:
 * @self: a valuation
 * @sleeve: a sleeve's name
 *
 * Returns: (transfer none) (nullable): the sleeve
 */
const TickerSleeveState *
ticker_valuation_find_sleeve(
	const TickerValuation *self,
	const gchar           *sleeve
){
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	for (i = 0; i < self->sleeves->len; i++) {
		TickerSleeveState *state = g_ptr_array_index(self->sleeves, i);

		if (g_strcmp0(state->sleeve, sleeve) == 0)
			return state;
	}
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Positions
 * ------------------------------------------------------------------------- */

/* adds @from into @into: shares, cost, income and realized gains */
static void
merge_position(
	TickerPosition       *into,
	const TickerPosition *from
){
	TickerDecimal sum;

	if (ticker_decimal_add(&into->quantity, &from->quantity, &sum, NULL))
		into->quantity = sum;
	if (ticker_decimal_add(&into->cost, &from->cost, &sum, NULL))
		into->cost = sum;
	if (ticker_decimal_add(&into->income, &from->income, &sum, NULL))
		into->income = sum;
	if (ticker_decimal_add(&into->realized, &from->realized, &sum, NULL))
		into->realized = sum;
	into->basis_known = into->basis_known && from->basis_known;
	if (from->first_acquired != TICKER_DAY_NONE &&
	    (into->first_acquired == TICKER_DAY_NONE || from->first_acquired < into->first_acquired))
		into->first_acquired = from->first_acquired;
}

static gint
compare_positions(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0((*(TickerPosition * const *)a)->symbol, (*(TickerPosition * const *)b)->symbol);
}

/**
 * ticker_portfolio_positions:
 * @portfolio: a portfolio
 * @ledger: the ledger its accounts are in
 * @as_of: the day; %TICKER_DAY_NONE for today
 * @cash: (out) (optional): its cash
 * @issues: (element-type utf8) (nullable): where the ledger's issues are added
 * @error: return location for an error
 *
 * What a portfolio holds: its accounts' positions merged by symbol (each
 * with account 0), or a copy of a model portfolio's holdings. Positions
 * sold out are left out.
 *
 * Returns: (transfer full) (element-type TickerPosition) (nullable): the
 *   positions, by symbol
 */
GPtrArray *
ticker_portfolio_positions(
	TickerPortfolio  *portfolio,
	TickerLedger     *ledger,
	TickerDay         as_of,
	TickerDecimal    *cash,
	GPtrArray        *issues,
	GError          **error
){
	g_autoptr(GHashTable) by_symbol = NULL;
	g_autoptr(GPtrArray) positions = NULL;
	TickerDecimal total_cash;
	guint i;
	guint j;

	g_return_val_if_fail(portfolio != NULL, NULL);
	g_return_val_if_fail(TICKER_IS_LEDGER(ledger), NULL);

	if (as_of == TICKER_DAY_NONE)
		as_of = ticker_day_today();
	total_cash = ticker_decimal_from_units(0);
	by_symbol = g_hash_table_new(g_str_hash, g_str_equal);
	positions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_position_unref);

	if (ticker_portfolio_is_model(portfolio)) {
		for (i = 0; i < portfolio->model->len; i++) {
			TickerPosition *model = g_ptr_array_index(portfolio->model, i);
			TickerPosition *copy;

			if (ticker_decimal_is_zero(&model->quantity))
				continue;
			copy = ticker_position_new(model->symbol);
			merge_position(copy, model);
			copy->basis_known = model->basis_known;
			g_ptr_array_add(positions, copy);
		}
	} else {
		for (i = 0; i < portfolio->accounts->len; i++) {
			g_autoptr(TickerLedgerState) state = NULL;
			TickerDecimal sum;

			state = ticker_ledger_compute(ledger, g_array_index(portfolio->accounts, gint64, i), as_of, error);
			if (state == NULL)
				return NULL;
			if (ticker_decimal_add(&total_cash, &state->cash, &sum, NULL))
				total_cash = sum;
			for (j = 0; issues != NULL && j < state->issues->len; j++)
				g_ptr_array_add(issues, g_strdup(g_ptr_array_index(state->issues, j)));
			for (j = 0; j < state->positions->len; j++) {
				TickerPosition *position = g_ptr_array_index(state->positions, j);
				TickerPosition *merged;

				if (ticker_decimal_is_zero(&position->quantity))
					continue;
				merged = g_hash_table_lookup(by_symbol, position->symbol);
				if (merged == NULL) {
					merged = ticker_position_new(position->symbol);
					g_ptr_array_add(positions, merged);
					g_hash_table_insert(by_symbol, merged->symbol, merged);
				}
				merge_position(merged, position);
			}
		}
	}
	g_ptr_array_sort(positions, compare_positions);
	if (cash != NULL)
		*cash = total_cash;
	return g_steal_pointer(&positions);
}

/* ---------------------------------------------------------------------------
 * Valuation
 * ------------------------------------------------------------------------- */

/* the sleeve state of @sleeve, made (with target 0) when missing */
static TickerSleeveState *
unassigned_sleeve(
	TickerValuation *self
){
	TickerSleeveState *state = (TickerSleeveState *)ticker_valuation_find_sleeve(self, TICKER_SLEEVE_UNASSIGNED);

	if (state == NULL) {
		state = sleeve_state_new(TICKER_SLEEVE_UNASSIGNED, NULL, 0);
		g_ptr_array_add(self->sleeves, state);
	}
	return state;
}

/* the sleeve a security belongs to: the first target sleeve (in order,
 * "rest" aside) that takes it, else the "rest" sleeve, else none */
static TickerSleeveState *
sleeve_for(
	TickerValuation   *self,
	TickerCollections *collections,
	const gchar       *symbol
){
	TickerSleeveState *rest = NULL;
	guint i;

	for (i = 0; i < self->sleeves->len; i++) {
		TickerSleeveState *state = g_ptr_array_index(self->sleeves, i);

		if (state->selector == NULL)
			continue;
		if (g_strcmp0(state->selector, "rest") == 0) {
			rest = state;
			continue;
		}
		if (ticker_collections_selector_matches(collections, state->selector, symbol,
				TICKER_INSTRUMENT_KIND_UNKNOWN))
			return state;
	}
	return rest;
}

/* @into += @amount */
static void
add_to(
	TickerDecimal       *into,
	const TickerDecimal *amount
){
	TickerDecimal sum;

	if (ticker_decimal_add(into, amount, &sum, NULL))
		*into = sum;
}

/**
 * ticker_valuation_compute:
 * @collections: the collections (for tags in selectors)
 * @portfolio: the portfolio
 * @as_of: the day the positions are for
 * @positions: (element-type TickerPosition): what it holds
 * @cash: its cash
 * @quotes: (element-type TickerQuote) (nullable): the latest quotes
 *
 * Values @positions at @quotes and works out each sleeve's drift. A
 * position without a quote is counted in @unvalued and left out of the
 * value (and of its sleeve).
 *
 * Returns: (transfer full): the valuation
 */
TickerValuation *
ticker_valuation_compute(
	TickerCollections   *collections,
	TickerPortfolio     *portfolio,
	TickerDay            as_of,
	GPtrArray           *positions,
	const TickerDecimal *cash,
	GPtrArray           *quotes
){
	TickerValuation *self;
	TickerDecimal total;
	gdouble total_double;
	guint i;

	g_return_val_if_fail(TICKER_IS_COLLECTIONS(collections), NULL);
	g_return_val_if_fail(portfolio != NULL && positions != NULL && cash != NULL, NULL);

	self = g_new0(TickerValuation, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->portfolio = ticker_portfolio_ref(portfolio);
	self->as_of = as_of;
	self->positions = g_ptr_array_ref(positions);
	self->quotes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)ticker_quote_unref);
	self->sleeve_of = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->cash = *cash;
	self->value = *cash;
	self->cost = ticker_decimal_from_units(0);
	self->sleeves = g_ptr_array_new_with_free_func(sleeve_state_free);
	self->issues = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; quotes != NULL && i < quotes->len; i++) {
		TickerQuote *quote = g_ptr_array_index(quotes, i);

		g_hash_table_replace(self->quotes, g_strdup(quote->symbol), ticker_quote_ref(quote));
	}
	for (i = 0; i < portfolio->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(portfolio->targets, i);

		g_ptr_array_add(self->sleeves, sleeve_state_new(target->sleeve, target->selector, target->weight));
	}

	/* each holding: its value, and its sleeve's */
	for (i = 0; i < positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(positions, i);
		TickerQuote *quote = g_hash_table_lookup(self->quotes, position->symbol);
		TickerSleeveState *sleeve;
		TickerDecimal value;
		g_autoptr(GError) error = NULL;

		if (quote == NULL) {
			self->unvalued++;
			g_ptr_array_add(self->issues, g_strdup_printf("%s has no price: left out of the value",
				position->symbol));
			continue;
		}
		/* contracts count their multiplier: 2 options at 1.25 are 250 */
		if (!ticker_symbol_value(position->symbol, &position->quantity, &quote->price, &value, &error)) {
			self->unvalued++;
			g_ptr_array_add(self->issues, g_strdup_printf("%s: %s", position->symbol, error->message));
			continue;
		}
		add_to(&self->value, &value);
		if (position->basis_known)
			add_to(&self->cost, &position->cost);
		if (self->sleeves->len == 0)
			continue;
		sleeve = sleeve_for(self, collections, position->symbol);
		if (sleeve == NULL)
			sleeve = unassigned_sleeve(self);
		add_to(&sleeve->value, &value);
		g_ptr_array_add(sleeve->symbols, g_strdup(position->symbol));
		g_hash_table_replace(self->sleeve_of, g_strdup(position->symbol), g_strdup(sleeve->sleeve));
	}

	/* the cash: the cash sleeve's, else the rest's */
	if (self->sleeves->len > 0 && !ticker_decimal_is_zero(cash)) {
		TickerSleeveState *sleeve = NULL;
		TickerSleeveState *rest = NULL;

		for (i = 0; i < self->sleeves->len && sleeve == NULL; i++) {
			TickerSleeveState *state = g_ptr_array_index(self->sleeves, i);

			if (g_strcmp0(state->selector, "cash") == 0)
				sleeve = state;
			else if (g_strcmp0(state->selector, "rest") == 0)
				rest = state;
		}
		if (sleeve == NULL)
			sleeve = rest != NULL ? rest : unassigned_sleeve(self);
		add_to(&sleeve->value, cash);
		g_ptr_array_add(sleeve->symbols, g_strdup(CASH_LABEL));
	}

	/* shares, drift and the trades that would close it */
	total = self->value;
	total_double = ticker_decimal_to_double(&total);
	for (i = 0; i < self->sleeves->len; i++) {
		TickerSleeveState *state = g_ptr_array_index(self->sleeves, i);
		TickerDecimal weight;
		TickerDecimal goal;

		state->actual = total_double > 0 ? ticker_decimal_to_double(&state->value) / total_double : 0;
		state->drift = state->actual - state->target;
		goal = ticker_decimal_from_units(0);
		if (ticker_decimal_from_double(state->target, &weight, NULL))
			ticker_decimal_mul_round(&total, &weight, TICKER_ROUND_HALF_EVEN, &goal, NULL);
		if (!ticker_decimal_sub(&goal, &state->value, &state->difference, NULL))
			state->difference = ticker_decimal_from_units(0);
	}
	if (ticker_decimal_sign(&total) < 0)
		g_ptr_array_add(self->issues, g_strdup("the portfolio is worth less than nothing: its cash is negative"));
	return self;
}

/* ---------------------------------------------------------------------------
 * Valuing with fresh quotes
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerCollections *collections;
	TickerPortfolio   *portfolio;
	TickerDay          as_of;
	GPtrArray         *positions;
	TickerDecimal      cash;
	GPtrArray         *issues;
} ValueJob;

static void
value_job_free(
	gpointer data
){
	ValueJob *job = data;

	g_object_unref(job->collections);
	ticker_portfolio_unref(job->portfolio);
	g_ptr_array_unref(job->positions);
	g_ptr_array_unref(job->issues);
	g_free(job);
}

/* the valuation, with the ledger's issues and the quotes' failures */
static TickerValuation *
value_job_finish(
	ValueJob            *job,
	GPtrArray           *quotes,
	const gchar * const *failures
){
	TickerValuation *valuation;
	guint i;

	valuation = ticker_valuation_compute(job->collections, job->portfolio, job->as_of, job->positions, &job->cash,
		quotes);
	for (i = 0; i < job->issues->len; i++)
		g_ptr_array_add(valuation->issues, g_strdup(g_ptr_array_index(job->issues, i)));
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		g_ptr_array_add(valuation->issues, g_strdup(failures[i]));
	return valuation;
}

static void
on_quotes(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	ValueJob *job = g_task_get_task_data(task);
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) failures = NULL;
	g_autoptr(GError) error = NULL;
	TickerValuation *valuation;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (quotes == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	/* without prices the positions are still worth knowing */
	if (quotes == NULL)
		g_ptr_array_add(job->issues, g_strdup_printf("no prices: %s", error->message));
	valuation = value_job_finish(job, quotes, (const gchar * const *)failures);
	g_task_return_pointer(task, valuation, (GDestroyNotify)ticker_valuation_unref);
}

/**
 * ticker_portfolio_value_async:
 * @market: the market service
 * @ledger: the ledger
 * @collections: the collections
 * @portfolio: the portfolio to value
 * @as_of: the day of its positions; %TICKER_DAY_NONE for today
 * @policy: how to fetch quotes
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Works out a portfolio's positions and values them at the latest quotes.
 */
void
ticker_portfolio_value_async(
	TickerMarketService *market,
	TickerLedger        *ledger,
	TickerCollections   *collections,
	TickerPortfolio     *portfolio,
	TickerDay            as_of,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GStrvBuilder) builder = NULL;
	g_auto(GStrv) symbols = NULL;
	ValueJob *job;
	GError *error = NULL;
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));
	g_return_if_fail(TICKER_IS_LEDGER(ledger));
	g_return_if_fail(TICKER_IS_COLLECTIONS(collections));
	g_return_if_fail(portfolio != NULL);

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_portfolio_value_async);
	job = g_new0(ValueJob, 1);
	job->collections = g_object_ref(collections);
	job->portfolio = ticker_portfolio_ref(portfolio);
	job->as_of = as_of != TICKER_DAY_NONE ? as_of : ticker_day_today();
	job->issues = g_ptr_array_new_with_free_func(g_free);
	g_task_set_task_data(task, job, value_job_free);

	job->positions = ticker_portfolio_positions(portfolio, ledger, job->as_of, &job->cash, job->issues, &error);
	if (job->positions == NULL) {
		job->positions = g_ptr_array_new();
		g_task_return_error(task, error);
		return;
	}
	builder = g_strv_builder_new();
	for (i = 0; i < job->positions->len; i++)
		g_strv_builder_add(builder, ((TickerPosition *)g_ptr_array_index(job->positions, i))->symbol);
	symbols = g_strv_builder_end(builder);
	if (symbols[0] == NULL) {
		g_task_return_pointer(task, value_job_finish(job, NULL, NULL), (GDestroyNotify)ticker_valuation_unref);
		return;
	}
	ticker_market_service_quotes_async(market, (const gchar * const *)symbols, policy, cancellable, on_quotes,
		g_steal_pointer(&task));
}

/**
 * ticker_portfolio_value_finish:
 * @market: the market service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the valuation
 */
TickerValuation *
ticker_portfolio_value_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
