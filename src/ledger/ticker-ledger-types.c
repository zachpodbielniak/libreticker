/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger-types.c - accounts, transactions, lots, positions, and the
 * lot engine that works holdings out from transactions.
 *
 * The lot engine replays an account's transactions in order (by day; on
 * one day transfers in and purchases before sales, so a same-day round
 * trip has shares to sell) up to a day:
 *
 *   buy, reinvest, transfer in   a new lot: the shares and their cost (the
 *                                cash paid; a transfer without cash is
 *                                priced at its price, or has no known cost)
 *   sell, transfer out           shares leave the oldest lots first (FIFO)
 *                                or at the average cost; a sale realizes
 *                                its proceeds less the cost of what left
 *   split                        the shares added (or removed) spread over
 *                                the lots in proportion; costs unchanged
 *   return of capital            lowers the cost of the shares held in
 *                                proportion; beyond the cost it is a gain
 *   dividend, interest, gain     income of the position (and cash)
 *   sweep                        nothing: cash moving to the core fund
 *   everything else              cash only
 *
 * What does not add up (selling more than is held, shares without a
 * cost) is reported in the state's issues and never stops the replay.
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerAccountType, ticker_account_type,
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_TAXABLE, "taxable"),
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_TRADITIONAL_IRA, "traditional-ira"),
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_ROTH_IRA, "roth-ira"),
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_401K, "401k"),
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_HSA, "hsa"),
	G_DEFINE_ENUM_VALUE(TICKER_ACCOUNT_TYPE_OTHER, "other"))

G_DEFINE_ENUM_TYPE(TickerCostMethod, ticker_cost_method,
	G_DEFINE_ENUM_VALUE(TICKER_COST_METHOD_FIFO, "fifo"),
	G_DEFINE_ENUM_VALUE(TICKER_COST_METHOD_AVERAGE, "average"))

G_DEFINE_ENUM_TYPE(TickerTransactionKind, ticker_transaction_kind,
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_BUY, "buy"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_SELL, "sell"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_DIVIDEND, "dividend"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_REINVEST, "reinvest"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_INTEREST, "interest"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_CAPITAL_GAIN, "capital-gain"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL, "return-of-capital"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_FEE, "fee"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_TAX, "tax"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_DEPOSIT, "deposit"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_WITHDRAWAL, "withdrawal"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_SPLIT, "split"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_TRANSFER_IN, "transfer-in"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_TRANSFER_OUT, "transfer-out"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_SWEEP, "sweep"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_ADJUSTMENT, "adjustment"),
	G_DEFINE_ENUM_VALUE(TICKER_TRANSACTION_KIND_OTHER, "other"))

G_DEFINE_BOXED_TYPE(TickerAccount, ticker_account, ticker_account_ref, ticker_account_unref)
G_DEFINE_BOXED_TYPE(TickerTransaction, ticker_transaction, ticker_transaction_ref, ticker_transaction_unref)
G_DEFINE_BOXED_TYPE(TickerLot, ticker_lot, ticker_lot_ref, ticker_lot_unref)
G_DEFINE_BOXED_TYPE(TickerPosition, ticker_position, ticker_position_ref, ticker_position_unref)
G_DEFINE_BOXED_TYPE(TickerLedgerState, ticker_ledger_state, ticker_ledger_state_ref, ticker_ledger_state_unref)

/**
 * ticker_transaction_kind_is_income:
 * @kind: a kind
 *
 * Returns: whether it is income received: a dividend, interest or a
 *   capital gain distribution
 */
gboolean
ticker_transaction_kind_is_income(
	TickerTransactionKind kind
){
	return kind == TICKER_TRANSACTION_KIND_DIVIDEND || kind == TICKER_TRANSACTION_KIND_INTEREST ||
		kind == TICKER_TRANSACTION_KIND_CAPITAL_GAIN;
}

static void
set_currency(
	gchar       *slot,
	const gchar *currency
){
	g_strlcpy(slot, currency != NULL && strlen(currency) == 3 ? currency : "USD", 4);
}

/* ---------------------------------------------------------------------------
 * Accounts
 * ------------------------------------------------------------------------- */

/**
 * ticker_account_new:
 * @name: a unique name
 *
 * Returns: (transfer full): a taxable USD account, FIFO, not yet stored
 */
TickerAccount *
ticker_account_new(
	const gchar *name
){
	TickerAccount *self;

	g_return_val_if_fail(name != NULL, NULL);

	self = g_new0(TickerAccount, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->name = g_strdup(name);
	set_currency(self->currency, NULL);
	self->opened = TICKER_DAY_NONE;
	self->closed = TICKER_DAY_NONE;
	return self;
}

/**
 * ticker_account_ref:
 * @self: an account
 *
 * Returns: (transfer full): @self
 */
TickerAccount *
ticker_account_ref(
	TickerAccount *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_account_unref:
 * @self: an account
 *
 * Drops a reference.
 */
void
ticker_account_unref(
	TickerAccount *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->name);
	g_free(self->broker);
	g_free(self->number);
	g_free(self->notes);
	g_free(self);
}

/**
 * ticker_account_redacted_number:
 * @self: an account
 *
 * The account number with all but its last four characters hidden, as
 * libreticker shows it ("****5678").
 *
 * Returns: (transfer full) (nullable): the number, or %NULL without one
 */
gchar *
ticker_account_redacted_number(
	const TickerAccount *self
){
	gsize length;

	g_return_val_if_fail(self != NULL, NULL);

	if (self->number == NULL)
		return NULL;
	length = strlen(self->number);
	if (length <= 4)
		return g_strdup(self->number);
	return g_strconcat("****", self->number + length - 4, NULL);
}

/* ---------------------------------------------------------------------------
 * Transactions
 * ------------------------------------------------------------------------- */

/**
 * ticker_transaction_new:
 * @kind: what it is
 * @day: when it happened
 *
 * Returns: (transfer full): a transaction with zero amounts, in USD
 */
TickerTransaction *
ticker_transaction_new(
	TickerTransactionKind  kind,
	TickerDay              day
){
	TickerTransaction *self;

	self = g_new0(TickerTransaction, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->kind = kind;
	self->day = day;
	self->settle_day = TICKER_DAY_NONE;
	set_currency(self->currency, NULL);
	return self;
}

/**
 * ticker_transaction_ref:
 * @self: a transaction
 *
 * Returns: (transfer full): @self
 */
TickerTransaction *
ticker_transaction_ref(
	TickerTransaction *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_transaction_unref:
 * @self: a transaction
 *
 * Drops a reference.
 */
void
ticker_transaction_unref(
	TickerTransaction *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->description);
	g_free(self->fingerprint);
	g_free(self);
}

/**
 * ticker_transaction_dup:
 * @self: a transaction
 *
 * Returns: (transfer full): an independent copy
 */
TickerTransaction *
ticker_transaction_dup(
	const TickerTransaction *self
){
	TickerTransaction *copy;

	g_return_val_if_fail(self != NULL, NULL);

	copy = g_new0(TickerTransaction, 1);
	*copy = *self;
	g_atomic_ref_count_init(&copy->ref_count);
	copy->symbol = g_strdup(self->symbol);
	copy->description = g_strdup(self->description);
	copy->fingerprint = g_strdup(self->fingerprint);
	return copy;
}

/**
 * ticker_transaction_set_symbol:
 * @self: a transaction
 * @symbol: (nullable): the security, normalised
 *
 * Sets the security.
 */
void
ticker_transaction_set_symbol(
	TickerTransaction *self,
	const gchar       *symbol
){
	g_return_if_fail(self != NULL);

	g_free(self->symbol);
	self->symbol = symbol != NULL && *symbol != '\0' ? ticker_symbol_normalize(symbol) : NULL;
}

/**
 * ticker_transaction_set_description:
 * @self: a transaction
 * @description: (nullable): the broker's text
 *
 * Sets the description, trimmed.
 */
void
ticker_transaction_set_description(
	TickerTransaction *self,
	const gchar       *description
){
	g_return_if_fail(self != NULL);

	g_free(self->description);
	self->description = description != NULL ? g_strstrip(g_strdup(description)) : NULL;
}

/* the order of kinds on one day: what brings shares in before what takes them out */
static gint
kind_rank(
	TickerTransactionKind kind
){
	switch (kind) {
	case TICKER_TRANSACTION_KIND_DEPOSIT:
	case TICKER_TRANSACTION_KIND_TRANSFER_IN:
		return 0;
	case TICKER_TRANSACTION_KIND_BUY:
	case TICKER_TRANSACTION_KIND_REINVEST:
		return 1;
	case TICKER_TRANSACTION_KIND_SPLIT:
		return 2;
	case TICKER_TRANSACTION_KIND_SELL:
		return 4;
	case TICKER_TRANSACTION_KIND_TRANSFER_OUT:
	case TICKER_TRANSACTION_KIND_WITHDRAWAL:
		return 5;
	case TICKER_TRANSACTION_KIND_DIVIDEND:
	case TICKER_TRANSACTION_KIND_INTEREST:
	case TICKER_TRANSACTION_KIND_CAPITAL_GAIN:
	case TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL:
	case TICKER_TRANSACTION_KIND_FEE:
	case TICKER_TRANSACTION_KIND_TAX:
	case TICKER_TRANSACTION_KIND_SWEEP:
	case TICKER_TRANSACTION_KIND_ADJUSTMENT:
	case TICKER_TRANSACTION_KIND_OTHER:
	default:
		return 3;
	}
}

/**
 * ticker_transaction_compare:
 * @a: a transaction
 * @b: a transaction
 *
 * Orders transactions as the lot engine replays them: by day, then
 * whatever brings shares in before whatever takes them out, then by id.
 *
 * Returns: < 0, 0 or > 0
 */
gint
ticker_transaction_compare(
	const TickerTransaction *a,
	const TickerTransaction *b
){
	if (a->day != b->day)
		return a->day < b->day ? -1 : 1;
	if (kind_rank(a->kind) != kind_rank(b->kind))
		return kind_rank(a->kind) - kind_rank(b->kind);
	return a->id < b->id ? -1 : a->id > b->id;
}

/* ---------------------------------------------------------------------------
 * Lots and positions
 * ------------------------------------------------------------------------- */

static TickerLot *
lot_new(
	gint64       account_id,
	const gchar *symbol,
	TickerDay    acquired
){
	TickerLot *self;

	self = g_new0(TickerLot, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->account_id = account_id;
	self->symbol = g_strdup(symbol);
	self->acquired = acquired;
	self->basis_known = TRUE;
	return self;
}

/**
 * ticker_lot_ref:
 * @self: a lot
 *
 * Returns: (transfer full): @self
 */
TickerLot *
ticker_lot_ref(
	TickerLot *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_lot_unref:
 * @self: a lot
 *
 * Drops a reference.
 */
void
ticker_lot_unref(
	TickerLot *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self);
}

/**
 * ticker_position_new:
 * @symbol: the security
 *
 * A position of nothing, its basis known, acquired on no day.
 *
 * Returns: (transfer full): a new position
 */
TickerPosition *
ticker_position_new(
	const gchar *symbol
){
	TickerPosition *self;

	g_return_val_if_fail(symbol != NULL, NULL);

	self = g_new0(TickerPosition, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->basis_known = TRUE;
	self->first_acquired = TICKER_DAY_NONE;
	return self;
}

/**
 * ticker_position_ref:
 * @self: a position
 *
 * Returns: (transfer full): @self
 */
TickerPosition *
ticker_position_ref(
	TickerPosition *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_position_unref:
 * @self: a position
 *
 * Drops a reference.
 */
void
ticker_position_unref(
	TickerPosition *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self);
}

/**
 * ticker_position_average_cost:
 * @self: a position
 * @average: (out caller-allocates): the cost per share
 *
 * Returns: %FALSE when no shares are held
 */
gboolean
ticker_position_average_cost(
	const TickerPosition *self,
	TickerDecimal        *average
){
	g_return_val_if_fail(self != NULL && average != NULL, FALSE);

	if (ticker_decimal_sign(&self->quantity) <= 0)
		return FALSE;
	return ticker_decimal_div_round(&self->cost, &self->quantity, TICKER_ROUND_HALF_EVEN, average, NULL);
}

/**
 * ticker_ledger_state_ref:
 * @self: a state
 *
 * Returns: (transfer full): @self
 */
TickerLedgerState *
ticker_ledger_state_ref(
	TickerLedgerState *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_ledger_state_unref:
 * @self: a state
 *
 * Drops a reference.
 */
void
ticker_ledger_state_unref(
	TickerLedgerState *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_ptr_array_unref(self->lots);
	g_ptr_array_unref(self->positions);
	g_ptr_array_unref(self->issues);
	g_free(self);
}

/**
 * ticker_ledger_state_find:
 * @self: a state
 * @symbol: a symbol
 *
 * Returns: (transfer none) (nullable): the position in @symbol
 */
TickerPosition *
ticker_ledger_state_find(
	TickerLedgerState *self,
	const gchar       *symbol
){
	guint i;

	g_return_val_if_fail(self != NULL && symbol != NULL, NULL);

	for (i = 0; i < self->positions->len; i++)
		if (g_strcmp0(((TickerPosition *)g_ptr_array_index(self->positions, i))->symbol, symbol) == 0)
			return g_ptr_array_index(self->positions, i);
	return NULL;
}

/* ---------------------------------------------------------------------------
 * The lot engine
 * ------------------------------------------------------------------------- */

typedef struct
{
	gint64         account_id;
	gchar         *symbol;
	GPtrArray     *lots;        /* TickerLot, oldest first */
	TickerDecimal  realized;
	TickerDecimal  income;
} Holding;

static void
holding_free(
	gpointer data
){
	Holding *holding = data;

	g_free(holding->symbol);
	g_ptr_array_unref(holding->lots);
	g_free(holding);
}

static Holding *
holding_for(
	GHashTable  *holdings,
	gint64       account_id,
	const gchar *symbol
){
	g_autofree gchar *key = g_strdup_printf("%" G_GINT64_FORMAT "/%s", account_id, symbol);
	Holding *holding;

	holding = g_hash_table_lookup(holdings, key);
	if (holding == NULL) {
		holding = g_new0(Holding, 1);
		holding->account_id = account_id;
		holding->symbol = g_strdup(symbol);
		holding->lots = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_lot_unref);
		g_hash_table_insert(holdings, g_steal_pointer(&key), holding);
	}
	return holding;
}

static TickerDecimal
held(
	Holding *holding
){
	TickerDecimal total = TICKER_DECIMAL_INIT(0);
	guint i;

	for (i = 0; i < holding->lots->len; i++)
		ticker_decimal_add(&total, &((TickerLot *)g_ptr_array_index(holding->lots, i))->quantity, &total, NULL);
	return total;
}

static TickerDecimal
held_cost(
	Holding *holding
){
	TickerDecimal total = TICKER_DECIMAL_INIT(0);
	guint i;

	for (i = 0; i < holding->lots->len; i++)
		ticker_decimal_add(&total, &((TickerLot *)g_ptr_array_index(holding->lots, i))->cost, &total, NULL);
	return total;
}

/* a * b / c, rounded half-even; zero on overflow (reported) */
static TickerDecimal
scale(
	const TickerDecimal *a,
	const TickerDecimal *b,
	const TickerDecimal *c,
	GPtrArray           *issues
){
	TickerDecimal product;
	TickerDecimal out;

	if (ticker_decimal_is_zero(c) ||
	    !ticker_decimal_mul_round(a, b, TICKER_ROUND_HALF_EVEN, &product, NULL) ||
	    !ticker_decimal_div_round(&product, c, TICKER_ROUND_HALF_EVEN, &out, NULL)) {
		g_ptr_array_add(issues, g_strdup("an amount was too large to work out exactly"));
		return ticker_decimal_from_units(0);
	}
	return out;
}

static void
acquire(
	Holding                 *holding,
	const TickerTransaction *t,
	TickerCostMethod         method,
	GPtrArray               *issues
){
	TickerLot *lot;

	lot = lot_new(t->account_id, t->symbol, t->day);
	lot->quantity = t->quantity;
	if (ticker_decimal_sign(&t->amount) < 0) {
		ticker_decimal_neg(&t->amount, &lot->cost, NULL);
	} else if (ticker_decimal_sign(&t->price) > 0) {
		ticker_decimal_mul_round(&t->price, &t->quantity, TICKER_ROUND_HALF_EVEN, &lot->cost, NULL);
	} else {
		g_autofree gchar *day = ticker_day_to_iso(t->day);

		lot->basis_known = FALSE;
		g_ptr_array_add(issues, g_strdup_printf("%s: shares that came in on %s have no known cost", t->symbol, day));
	}
	/* average cost keeps one lot: everything merges into it */
	if (method == TICKER_COST_METHOD_AVERAGE && holding->lots->len > 0) {
		TickerLot *only = g_ptr_array_index(holding->lots, 0);

		ticker_decimal_add(&only->quantity, &lot->quantity, &only->quantity, NULL);
		ticker_decimal_add(&only->cost, &lot->cost, &only->cost, NULL);
		only->basis_known = only->basis_known && lot->basis_known;
		ticker_lot_unref(lot);
		return;
	}
	g_ptr_array_add(holding->lots, lot);
}

/* removes @quantity (> 0) shares; returns their cost */
static TickerDecimal
release(
	Holding                 *holding,
	const TickerTransaction *t,
	const TickerDecimal     *quantity,
	GPtrArray               *issues
){
	TickerDecimal remaining = *quantity;
	TickerDecimal cost = TICKER_DECIMAL_INIT(0);
	TickerDecimal have = held(holding);

	if (ticker_decimal_compare(&remaining, &have) > 0) {
		g_autofree gchar *day = ticker_day_to_iso(t->day);
		g_autofree gchar *want = ticker_decimal_to_string(quantity);
		g_autofree gchar *got = ticker_decimal_to_string(&have);

		g_ptr_array_add(issues, g_strdup_printf("%s: %s of %s shares left on %s, but only %s were held",
			t->symbol, want, t->symbol, day, got));
		remaining = have;
	}
	while (ticker_decimal_sign(&remaining) > 0 && holding->lots->len > 0) {
		TickerLot *lot = g_ptr_array_index(holding->lots, 0);

		if (ticker_decimal_compare(&lot->quantity, &remaining) <= 0) {
			/* the whole lot goes */
			ticker_decimal_add(&cost, &lot->cost, &cost, NULL);
			ticker_decimal_sub(&remaining, &lot->quantity, &remaining, NULL);
			g_ptr_array_remove_index(holding->lots, 0);
		} else {
			/* part of it: its cost in proportion */
			TickerDecimal part = scale(&lot->cost, &remaining, &lot->quantity, issues);

			ticker_decimal_add(&cost, &part, &cost, NULL);
			ticker_decimal_sub(&lot->cost, &part, &lot->cost, NULL);
			ticker_decimal_sub(&lot->quantity, &remaining, &lot->quantity, NULL);
			remaining = ticker_decimal_from_units(0);
		}
	}
	return cost;
}

static void
split(
	Holding                 *holding,
	const TickerTransaction *t,
	GPtrArray               *issues
){
	TickerDecimal before = held(holding);
	TickerDecimal after;
	TickerDecimal given = TICKER_DECIMAL_INIT(0);
	guint i;

	if (ticker_decimal_sign(&before) <= 0) {
		g_ptr_array_add(issues, g_strdup_printf("%s: a split while no shares were held", t->symbol));
		return;
	}
	ticker_decimal_add(&before, &t->quantity, &after, NULL);
	/* each lot in proportion; the last takes what rounding left */
	for (i = 0; i < holding->lots->len; i++) {
		TickerLot *lot = g_ptr_array_index(holding->lots, i);

		if (i + 1 == holding->lots->len) {
			ticker_decimal_sub(&after, &given, &lot->quantity, NULL);
		} else {
			lot->quantity = scale(&lot->quantity, &after, &before, issues);
			ticker_decimal_add(&given, &lot->quantity, &given, NULL);
		}
	}
}

static void
return_capital(
	Holding                 *holding,
	const TickerTransaction *t,
	GPtrArray               *issues
){
	TickerDecimal cost = held_cost(holding);
	TickerDecimal excess;
	guint i;

	if (ticker_decimal_compare(&t->amount, &cost) >= 0) {
		/* more than the basis: the basis goes to zero, the rest is a gain */
		ticker_decimal_sub(&t->amount, &cost, &excess, NULL);
		ticker_decimal_add(&holding->realized, &excess, &holding->realized, NULL);
		for (i = 0; i < holding->lots->len; i++)
			((TickerLot *)g_ptr_array_index(holding->lots, i))->cost = ticker_decimal_from_units(0);
		return;
	}
	for (i = 0; i < holding->lots->len; i++) {
		TickerLot *lot = g_ptr_array_index(holding->lots, i);
		TickerDecimal cut = scale(&t->amount, &lot->cost, &cost, issues);

		ticker_decimal_sub(&lot->cost, &cut, &lot->cost, NULL);
	}
}

static gint
compare_positions(
	gconstpointer a,
	gconstpointer b
){
	const TickerPosition *x = *(TickerPosition * const *)a;
	const TickerPosition *y = *(TickerPosition * const *)b;
	gint order = strcmp(x->symbol, y->symbol);

	return order != 0 ? order : (x->account_id < y->account_id ? -1 : x->account_id > y->account_id);
}

/**
 * ticker_lots_compute:
 * @transactions: (element-type TickerTransaction): transactions, in any order
 * @method: how sales are matched to lots
 * @as_of: the last day to replay, or %TICKER_DAY_NONE for all
 *
 * Replays @transactions (see the top of ticker-ledger-types.c) into lots,
 * one position per account and symbol, the cash balance and realized
 * gains.
 *
 * Returns: (transfer full): the state
 */
TickerLedgerState *
ticker_lots_compute(
	GPtrArray        *transactions,
	TickerCostMethod  method,
	TickerDay         as_of
){
	g_autoptr(GPtrArray) sorted = NULL;
	g_autoptr(GHashTable) holdings = NULL;
	TickerLedgerState *state;
	GHashTableIter iter;
	gpointer value;
	guint i;
	guint j;

	g_return_val_if_fail(transactions != NULL, NULL);

	state = g_new0(TickerLedgerState, 1);
	g_atomic_ref_count_init(&state->ref_count);
	state->lots = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_lot_unref);
	state->positions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_position_unref);
	state->issues = g_ptr_array_new_with_free_func(g_free);
	holdings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, holding_free);

	sorted = g_ptr_array_new();
	for (i = 0; i < transactions->len; i++)
		g_ptr_array_add(sorted, g_ptr_array_index(transactions, i));
	g_ptr_array_sort_values(sorted, (GCompareFunc)ticker_transaction_compare);

	for (i = 0; i < sorted->len; i++) {
		const TickerTransaction *t = g_ptr_array_index(sorted, i);
		Holding *holding;
		TickerDecimal quantity;
		TickerDecimal cost;
		TickerDecimal gain;

		if (as_of != TICKER_DAY_NONE && t->day > as_of)
			break;
		if (t->kind != TICKER_TRANSACTION_KIND_SWEEP)
			ticker_decimal_add(&state->cash, &t->amount, &state->cash, NULL);
		if (t->symbol == NULL)
			continue;
		holding = holding_for(holdings, t->account_id, t->symbol);
		switch (t->kind) {
		case TICKER_TRANSACTION_KIND_BUY:
		case TICKER_TRANSACTION_KIND_REINVEST:
		case TICKER_TRANSACTION_KIND_TRANSFER_IN:
		case TICKER_TRANSACTION_KIND_ADJUSTMENT:
			if (ticker_decimal_sign(&t->quantity) > 0)
				acquire(holding, t, method, state->issues);
			else if (ticker_decimal_sign(&t->quantity) < 0) {
				ticker_decimal_neg(&t->quantity, &quantity, NULL);
				release(holding, t, &quantity, state->issues);
			}
			break;
		case TICKER_TRANSACTION_KIND_SELL:
		case TICKER_TRANSACTION_KIND_TRANSFER_OUT:
			if (ticker_decimal_sign(&t->quantity) == 0)
				break;
			ticker_decimal_abs(&t->quantity, &quantity, NULL);
			cost = release(holding, t, &quantity, state->issues);
			/* a sale realizes its proceeds less the cost; a transfer moves the basis */
			if (t->kind == TICKER_TRANSACTION_KIND_SELL) {
				ticker_decimal_sub(&t->amount, &cost, &gain, NULL);
				ticker_decimal_add(&holding->realized, &gain, &holding->realized, NULL);
			}
			break;
		case TICKER_TRANSACTION_KIND_SPLIT:
			split(holding, t, state->issues);
			break;
		case TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL:
			if (ticker_decimal_sign(&t->amount) > 0)
				return_capital(holding, t, state->issues);
			break;
		case TICKER_TRANSACTION_KIND_DIVIDEND:
		case TICKER_TRANSACTION_KIND_INTEREST:
		case TICKER_TRANSACTION_KIND_CAPITAL_GAIN:
			ticker_decimal_add(&holding->income, &t->amount, &holding->income, NULL);
			break;
		case TICKER_TRANSACTION_KIND_FEE:
		case TICKER_TRANSACTION_KIND_TAX:
		case TICKER_TRANSACTION_KIND_DEPOSIT:
		case TICKER_TRANSACTION_KIND_WITHDRAWAL:
		case TICKER_TRANSACTION_KIND_SWEEP:
		case TICKER_TRANSACTION_KIND_OTHER:
		default:
			break;
		}
	}

	/* positions: one per account and symbol held, or with history */
	g_hash_table_iter_init(&iter, holdings);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		Holding *holding = value;
		TickerPosition *position;

		position = ticker_position_new(holding->symbol);
		position->account_id = holding->account_id;
		position->quantity = held(holding);
		position->cost = held_cost(holding);
		position->realized = holding->realized;
		position->income = holding->income;
		position->basis_known = TRUE;
		position->first_acquired = TICKER_DAY_NONE;
		for (j = 0; j < holding->lots->len; j++) {
			TickerLot *lot = g_ptr_array_index(holding->lots, j);

			if (position->first_acquired == TICKER_DAY_NONE || lot->acquired < position->first_acquired)
				position->first_acquired = lot->acquired;
			position->basis_known = position->basis_known && lot->basis_known;
			g_ptr_array_add(state->lots, ticker_lot_ref(lot));
		}
		ticker_decimal_add(&state->realized, &holding->realized, &state->realized, NULL);
		if (ticker_decimal_is_zero(&position->quantity) && ticker_decimal_is_zero(&position->realized) &&
		    ticker_decimal_is_zero(&position->income)) {
			ticker_position_unref(position);
			continue;
		}
		g_ptr_array_add(state->positions, position);
	}
	g_ptr_array_sort(state->positions, compare_positions);
	return state;
}
