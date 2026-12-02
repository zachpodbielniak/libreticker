/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-backtest.c - a strategy replayed over history, month by month.
 *
 * Prices are month-end closes as traded (not adjusted: dividends and
 * splits are applied as events, so nothing is counted twice). Each month:
 *
 *   1. splits and dividends with days in the month, in day order (a split
 *      before a dividend on the same day): a split changes the shares, a
 *      dividend pays shares x amount -- into more shares of the payer when
 *      the strategy reinvests, else into cash;
 *   2. cash earns a month of its yearly yield (counted as income);
 *   3. the month's contribution comes in (or a withdrawal goes out, from
 *      cash first, then from every holding in proportion);
 *   4. the sleeves are rebalanced when the strategy says (monthly,
 *      quarterly, annual, or when one drifts past the band); otherwise new
 *      money is spread by the targets.
 *
 * Within a sleeve, money is split equally among its securities that have a
 * price that day; a sleeve with none (a cash sleeve, or securities not yet
 * listed) is held as cash. Trading is free. The month's return is
 * (value - contribution) / last value - 1: time-weighted, so growth
 * figures do not count contributions as gains.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "ticker-strategy-private.h"

G_DEFINE_BOXED_TYPE(TickerBacktest, ticker_backtest, ticker_backtest_ref, ticker_backtest_unref)

/**
 * ticker_backtest_ref:
 * @self: a backtest
 *
 * Returns: (transfer full): @self
 */
TickerBacktest *
ticker_backtest_ref(
	TickerBacktest *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_backtest_unref:
 * @self: a backtest
 *
 * Drops a reference.
 */
void
ticker_backtest_unref(
	TickerBacktest *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->strategy);
	g_array_unref(self->points);
	g_ptr_array_unref(self->issues);
	g_free(self);
}

/* ---------------------------------------------------------------------------
 * The simulation
 * ------------------------------------------------------------------------- */

typedef struct
{
	const TickerStrategy *strategy;
	GPtrArray            *sleeves;     /* GStrv per target */
	GHashTable           *bars;        /* symbol -> TickerBarSeries */
	GHashTable           *dividends;   /* symbol -> GPtrArray of TickerDividend */
	GHashTable           *splits;      /* symbol -> GPtrArray of TickerSplit */
	GHashTable           *shares;      /* symbol -> gdouble* */
	gdouble               cash;
	gdouble               income;      /* this month's */
	GPtrArray            *issues;
	GHashTable           *noted;       /* issues already noted */
} Sim;

typedef struct
{
	TickerDay day;
	gboolean  split;
	gchar    *symbol;
	gdouble   ratio;     /* a split's numerator / denominator */
	gdouble   amount;    /* a dividend's cash per share */
} Event;

static void
note(
	Sim         *sim,
	const gchar *issue
){
	if (g_hash_table_add(sim->noted, g_strdup(issue)))
		g_ptr_array_add(sim->issues, g_strdup(issue));
}

/* the close on or before @day, or NAN */
static gdouble
price(
	Sim         *sim,
	const gchar *symbol,
	TickerDay    day
){
	TickerBarSeries *series = g_hash_table_lookup(sim->bars, symbol);
	const TickerBar *bar;
	gdouble close;

	if (series == NULL)
		return NAN;
	bar = ticker_bar_series_find(series, day, TRUE);
	if (bar == NULL)
		return NAN;
	close = ticker_decimal_to_double(&bar->close);
	return close > 0 ? close : NAN;
}

static gdouble *
shares_of(
	Sim         *sim,
	const gchar *symbol
){
	gdouble *held = g_hash_table_lookup(sim->shares, symbol);

	if (held == NULL) {
		held = g_new0(gdouble, 1);
		g_hash_table_insert(sim->shares, g_strdup(symbol), held);
	}
	return held;
}

/* what the holdings are worth at @day (a holding without a price at its
 * last one: it stops trading but is not lost) */
static gdouble
holdings_value(
	Sim       *sim,
	TickerDay  day
){
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	gdouble total = 0;

	g_hash_table_iter_init(&iter, sim->shares);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		gdouble held = *(gdouble *)value;
		gdouble close;

		if (held <= 0)
			continue;
		close = price(sim, key, day);
		if (isfinite(close))
			total += held * close;
	}
	return total;
}

/* the securities of sleeve @i priced at @day */
static GPtrArray *
priced(
	Sim       *sim,
	guint      i,
	TickerDay  day
){
	GStrv symbols = g_ptr_array_index(sim->sleeves, i);
	GPtrArray *found = g_ptr_array_new();
	guint j;

	for (j = 0; symbols[j] != NULL; j++)
		if (isfinite(price(sim, symbols[j], day)))
			g_ptr_array_add(found, symbols[j]);
	return found;
}

/* puts @amount into the sleeves by their weights: each sleeve's share
 * bought equally across its priced securities, or kept as cash; returns
 * what was spent on shares */
static gdouble
spread(
	Sim       *sim,
	gdouble    amount,
	TickerDay  day
){
	gdouble spent = 0;
	guint i;
	guint j;

	for (i = 0; i < sim->strategy->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(sim->strategy->targets, i);
		g_autoptr(GPtrArray) symbols = priced(sim, i, day);
		gdouble part = amount * target->weight;

		if (symbols->len == 0)
			continue;
		for (j = 0; j < symbols->len; j++) {
			const gchar *symbol = g_ptr_array_index(symbols, j);

			*shares_of(sim, symbol) += part / symbols->len / price(sim, symbol, day);
		}
		spent += part;
	}
	return spent;
}

/* sells everything and buys the targets again with @value in all */
static void
rebalance(
	Sim       *sim,
	gdouble    value,
	TickerDay  day
){
	GHashTableIter iter;
	gpointer held;

	g_hash_table_iter_init(&iter, sim->shares);
	while (g_hash_table_iter_next(&iter, NULL, &held))
		*(gdouble *)held = 0;
	sim->cash = value - spread(sim, value, day);
}

/* whether some sleeve's share is more than the band from its target */
static gboolean
drifted(
	Sim       *sim,
	gdouble    value,
	TickerDay  day
){
	g_autoptr(GHashTable) counted = g_hash_table_new(g_str_hash, g_str_equal);
	gdouble cash_left = sim->cash;
	guint i;
	guint j;

	if (value <= 0)
		return FALSE;
	for (i = 0; i < sim->strategy->targets->len; i++) {
		TickerTarget *target = g_ptr_array_index(sim->strategy->targets, i);
		GStrv symbols = g_ptr_array_index(sim->sleeves, i);
		gdouble worth = 0;

		/* a security in two sleeves is counted in the first */
		for (j = 0; symbols[j] != NULL; j++) {
			gdouble *held = g_hash_table_lookup(sim->shares, symbols[j]);
			gdouble close = price(sim, symbols[j], day);

			if (held != NULL && isfinite(close) && g_hash_table_add(counted, symbols[j]))
				worth += *held * close;
		}
		/* the cash belongs to the first sleeve holding none */
		if (symbols[0] == NULL) {
			worth += cash_left;
			cash_left = 0;
		}
		if (fabs(worth / value - target->weight) * 100 > sim->strategy->band)
			return TRUE;
	}
	return FALSE;
}

static gint
compare_events(
	gconstpointer a,
	gconstpointer b
){
	const Event *x = a;
	const Event *y = b;

	if (x->day != y->day)
		return x->day < y->day ? -1 : 1;
	return (x->split ? 0 : 1) - (y->split ? 0 : 1);
}

static void
event_clear(
	gpointer data
){
	g_free(((Event *)data)->symbol);
}

/* the splits and dividends of held securities in (@after, @until] */
static GArray *
events(
	Sim       *sim,
	TickerDay  after,
	TickerDay  until
){
	GArray *found = g_array_new(FALSE, TRUE, sizeof(Event));
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	guint i;

	g_array_set_clear_func(found, event_clear);
	g_hash_table_iter_init(&iter, sim->shares);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		GPtrArray *splits = g_hash_table_lookup(sim->splits, key);
		GPtrArray *dividends = g_hash_table_lookup(sim->dividends, key);

		if (*(gdouble *)value <= 0)
			continue;
		for (i = 0; splits != NULL && i < splits->len; i++) {
			TickerSplit *split = g_ptr_array_index(splits, i);
			Event event = { 0 };

			if (split->day <= after || split->day > until || split->denominator <= 0 || split->numerator <= 0)
				continue;
			event.day = split->day;
			event.split = TRUE;
			event.symbol = g_strdup(key);
			event.ratio = (gdouble)split->numerator / (gdouble)split->denominator;
			g_array_append_val(found, event);
		}
		for (i = 0; dividends != NULL && i < dividends->len; i++) {
			TickerDividend *dividend = g_ptr_array_index(dividends, i);
			Event event = { 0 };

			if (dividend->ex_day <= after || dividend->ex_day > until)
				continue;
			event.day = dividend->ex_day;
			event.symbol = g_strdup(key);
			event.amount = ticker_decimal_to_double(&dividend->amount);
			g_array_append_val(found, event);
		}
	}
	g_array_sort(found, compare_events);
	return found;
}

/* applies the month's splits and dividends */
static void
apply_events(
	Sim       *sim,
	TickerDay  after,
	TickerDay  until
){
	g_autoptr(GArray) list = events(sim, after, until);
	guint i;

	for (i = 0; i < list->len; i++) {
		Event *event = &g_array_index(list, Event, i);
		gdouble *held = shares_of(sim, event->symbol);
		gdouble paid;
		gdouble close;

		if (event->split) {
			*held *= event->ratio;
			continue;
		}
		paid = *held * event->amount;
		if (!(paid > 0))
			continue;
		sim->income += paid;
		close = price(sim, event->symbol, until);
		if (sim->strategy->drip && isfinite(close))
			*held += paid / close;
		else
			sim->cash += paid;
	}
}

/* takes @amount out: from cash, then from every holding in proportion */
static void
withdraw(
	Sim       *sim,
	gdouble    amount,
	TickerDay  day
){
	gdouble holdings;
	gdouble keep;
	GHashTableIter iter;
	gpointer held;

	sim->cash -= amount;
	if (sim->cash >= 0)
		return;
	holdings = holdings_value(sim, day);
	keep = holdings > 0 ? MAX(0, (holdings + sim->cash) / holdings) : 0;
	g_hash_table_iter_init(&iter, sim->shares);
	while (g_hash_table_iter_next(&iter, NULL, &held))
		*(gdouble *)held *= keep;
	if (holdings + sim->cash < 0)
		note(sim, "the withdrawals used up everything");
	sim->cash = 0;
}

/* the last calendar day of @day's month */
static TickerDay
month_end(
	TickerDay day
){
	gint year;
	gint month;

	ticker_day_get_ymd(day, &year, &month, NULL);
	return ticker_day_add_months(ticker_day_from_ymd(year, month, 1), 1) - 1;
}

/* the first day a sleeve (with securities) can buy one: the latest of the
 * sleeves' earliest prices */
static TickerDay
first_tradable(
	Sim *sim
){
	TickerDay start = TICKER_DAY_NONE;
	guint i;
	guint j;

	for (i = 0; i < sim->sleeves->len; i++) {
		GStrv symbols = g_ptr_array_index(sim->sleeves, i);
		TickerDay earliest = TICKER_DAY_NONE;

		for (j = 0; symbols[j] != NULL; j++) {
			TickerBarSeries *series = g_hash_table_lookup(sim->bars, symbols[j]);

			if (series != NULL && ticker_bar_series_get_n_bars(series) > 0) {
				TickerDay first = ticker_bar_series_get_bar(series, 0)->day;

				if (earliest == TICKER_DAY_NONE || first < earliest)
					earliest = first;
			}
		}
		if (earliest != TICKER_DAY_NONE && (start == TICKER_DAY_NONE || earliest > start))
			start = earliest;
	}
	return start;
}

static TickerDay
last_priced(
	Sim *sim
){
	GHashTableIter iter;
	gpointer value;
	TickerDay last = TICKER_DAY_NONE;

	g_hash_table_iter_init(&iter, sim->bars);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		TickerBarSeries *series = value;
		guint n = ticker_bar_series_get_n_bars(series);

		if (n > 0 && (last == TICKER_DAY_NONE || ticker_bar_series_get_bar(series, n - 1)->day > last))
			last = ticker_bar_series_get_bar(series, n - 1)->day;
	}
	return last;
}

/* growth, volatility and drawdown from the points' returns */
static void
statistics(
	TickerBacktest *self
){
	gdouble index = 1;
	gdouble peak = 1;
	gdouble sum = 0;
	gdouble squares = 0;
	gdouble years;
	guint n = 0;
	guint i;

	for (i = 1; i < self->points->len; i++) {
		TickerBacktestPoint *point = &g_array_index(self->points, TickerBacktestPoint, i);
		gdouble r = point->return_pct / 100;

		index *= 1 + r;
		peak = MAX(peak, index);
		if (peak > 0)
			self->max_drawdown = MAX(self->max_drawdown, 1 - index / peak);
		sum += r;
		squares += r * r;
		n++;
		self->income_total += point->income;
		if (point->day > self->to - 365)
			self->income_last_year += point->income;
	}
	years = (gdouble)(self->to - self->from) / 365.25;
	self->cagr = years > 0 && index > 0 ? pow(index, 1 / years) - 1 : 0;
	if (n > 1) {
		gdouble mean = sum / n;
		gdouble variance = (squares - n * mean * mean) / (n - 1);

		self->volatility = variance > 0 ? sqrt(variance) * sqrt(12) : 0;
	}
	self->income_yield = self->final_value > 0 ? self->income_last_year / self->final_value : 0;
}

/**
 * ticker_backtest_run:
 * @strategy: the strategy
 * @sleeves: (element-type GStrv): per sleeve, what it buys
 *   (ticker_strategy_resolve())
 * @bars: (element-type utf8 TickerBarSeries): daily prices by symbol
 * @dividends: (element-type utf8 GPtrArray) (nullable): each symbol's
 *   dividends (TickerDividend)
 * @splits: (element-type utf8 GPtrArray) (nullable): each symbol's splits
 *   (TickerSplit)
 * @from: the first day; %TICKER_DAY_NONE for the first day every sleeve
 *   can buy something
 * @to: the last day; %TICKER_DAY_NONE for the last price known
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Replays @strategy month by month (see the file's description).
 *
 * Returns: (transfer full) (nullable): the backtest
 */
TickerBacktest *
ticker_backtest_run(
	const TickerStrategy  *strategy,
	GPtrArray             *sleeves,
	GHashTable            *bars,
	GHashTable            *dividends,
	GHashTable            *splits,
	TickerDay              from,
	TickerDay              to,
	GError               **error
){
	g_autoptr(GHashTable) no_dividends = NULL;
	g_autoptr(GHashTable) no_splits = NULL;
	g_autoptr(TickerBacktest) self = NULL;
	TickerBacktestPoint point;
	Sim sim;
	TickerDay day;
	TickerDay previous;
	gdouble invested;
	gdouble last_value;
	gdouble monthly_rate;
	guint step;

	g_return_val_if_fail(strategy != NULL && sleeves != NULL && bars != NULL, NULL);
	g_return_val_if_fail(sleeves->len == strategy->targets->len, NULL);

	no_dividends = g_hash_table_new(g_str_hash, g_str_equal);
	no_splits = g_hash_table_new(g_str_hash, g_str_equal);
	memset(&sim, 0, sizeof(sim));
	sim.strategy = strategy;
	sim.sleeves = sleeves;
	sim.bars = bars;
	sim.dividends = dividends != NULL ? dividends : no_dividends;
	sim.splits = splits != NULL ? splits : no_splits;
	sim.shares = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	sim.noted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	self = g_new0(TickerBacktest, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->strategy = g_strdup(strategy->name);
	self->points = g_array_new(FALSE, TRUE, sizeof(TickerBacktestPoint));
	self->issues = g_ptr_array_new_with_free_func(g_free);
	sim.issues = self->issues;

	/* the window */
	if (from == TICKER_DAY_NONE)
		from = first_tradable(&sim);
	if (to == TICKER_DAY_NONE)
		to = last_priced(&sim);
	if (from == TICKER_DAY_NONE || to == TICKER_DAY_NONE) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"strategy %s: no prices for any of its securities", strategy->name);
		goto fail;
	}
	if (from >= to) {
		g_autofree gchar *a = ticker_day_to_iso(from);
		g_autofree gchar *b = ticker_day_to_iso(to);

		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"strategy %s: nothing to replay between %s and %s", strategy->name, a, b);
		goto fail;
	}
	if (!(strategy->initial > 0) && !(strategy->monthly > 0)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"strategy %s puts nothing in: give it initial or monthly", strategy->name);
		goto fail;
	}
	self->from = from;
	self->to = to;

	/* the start: the initial money, bought by the targets */
	rebalance(&sim, strategy->initial, from);
	invested = strategy->initial;
	last_value = strategy->initial;
	memset(&point, 0, sizeof(point));
	point.day = from;
	point.value = strategy->initial;
	point.invested = invested;
	point.cash = sim.cash;
	g_array_append_val(self->points, point);

	monthly_rate = pow(1 + strategy->cash_yield, 1.0 / 12) - 1;
	previous = from;
	for (step = 1; previous < to; step++) {
		gdouble value;
		gboolean due;

		/* the next month-end after the last step (the end of the window last) */
		day = month_end(previous);
		if (day <= previous)
			day = month_end(previous + 1);
		day = MIN(day, to);
		sim.income = 0;

		/* 1. splits and dividends; 2. interest */
		apply_events(&sim, previous, day);
		if (sim.cash > 0) {
			gdouble interest = sim.cash * monthly_rate;

			sim.cash += interest;
			sim.income += interest;
		}

		/* 3. the contribution or withdrawal */
		value = sim.cash + holdings_value(&sim, day);
		if (strategy->monthly > 0) {
			sim.cash += strategy->monthly;
			invested += strategy->monthly;
		} else if (strategy->monthly < 0) {
			withdraw(&sim, -strategy->monthly, day);
			invested += strategy->monthly;
		}

		/* 4. rebalancing, or new money spread by the targets */
		point.value = sim.cash + holdings_value(&sim, day);
		switch (strategy->rebalance) {
		case TICKER_REBALANCE_MONTHLY:
			due = TRUE;
			break;
		case TICKER_REBALANCE_QUARTERLY:
			due = step % 3 == 0;
			break;
		case TICKER_REBALANCE_ANNUAL:
			due = step % 12 == 0;
			break;
		case TICKER_REBALANCE_BAND:
			due = drifted(&sim, point.value, day);
			break;
		case TICKER_REBALANCE_NEVER:
		default:
			due = FALSE;
			break;
		}
		if (due)
			rebalance(&sim, point.value, day);
		else if (strategy->monthly > 0)
			sim.cash -= spread(&sim, strategy->monthly, day);

		point.day = day;
		point.invested = invested;
		point.income = sim.income;
		point.cash = sim.cash;
		point.return_pct = last_value > 0 ? (value / last_value - 1) * 100 : 0;
		g_array_append_val(self->points, point);
		last_value = point.value;
		previous = day;
	}
	self->final_value = last_value;
	self->invested = invested;
	statistics(self);

	g_hash_table_unref(sim.shares);
	g_hash_table_unref(sim.noted);
	return g_steal_pointer(&self);

fail:
	g_hash_table_unref(sim.shares);
	g_hash_table_unref(sim.noted);
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Fetching what a backtest needs
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerStrategy *strategy;
	GPtrArray      *sleeves;
	GHashTable     *bars;
	GHashTable     *dividends;
	GHashTable     *splits;
	GPtrArray      *issues;
	TickerDay       from;
	TickerDay       to;
	guint           pending;
} FetchJob;

static void
fetch_job_free(
	gpointer data
){
	FetchJob *job = data;

	ticker_strategy_unref(job->strategy);
	g_ptr_array_unref(job->sleeves);
	g_hash_table_unref(job->bars);
	g_hash_table_unref(job->dividends);
	g_hash_table_unref(job->splits);
	g_ptr_array_unref(job->issues);
	g_free(job);
}

/* one answer in; the last one runs the backtest */
static void
fetched(
	GTask *task
){
	FetchJob *job = g_task_get_task_data(task);
	TickerBacktest *backtest;
	GError *error = NULL;
	guint i;

	if (--job->pending > 0) {
		g_object_unref(task);
		return;
	}
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	backtest = ticker_backtest_run(job->strategy, job->sleeves, job->bars, job->dividends, job->splits, job->from,
		job->to, &error);
	if (backtest == NULL)
		g_task_return_error(task, error);
	else {
		/* what could not be fetched comes first */
		for (i = 0; i < job->issues->len; i++)
			g_ptr_array_insert(backtest->issues, i, g_strdup(g_ptr_array_index(job->issues, i)));
		g_task_return_pointer(task, backtest, (GDestroyNotify)ticker_backtest_unref);
	}
	g_object_unref(task);
}

typedef struct
{
	GTask *task;
	gchar *symbol;
} SymbolCall;

static void
on_history(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	SymbolCall *call = user_data;
	FetchJob *job = g_task_get_task_data(call->task);
	g_autoptr(GError) error = NULL;
	TickerBarSeries *series;

	series = ticker_market_service_history_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (series != NULL && ticker_bar_series_get_n_bars(series) > 0)
		g_hash_table_replace(job->bars, g_strdup(call->symbol), series);
	else {
		if (series != NULL)
			ticker_bar_series_unref(series);
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_ptr_array_add(job->issues, g_strdup_printf("%s has no prices and is left out", call->symbol));
	}
	fetched(call->task);
	g_free(call->symbol);
	g_free(call);
}

static void
on_dividends(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	SymbolCall *call = user_data;
	FetchJob *job = g_task_get_task_data(call->task);
	GPtrArray *dividends;

	dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, NULL);
	if (dividends != NULL)
		g_hash_table_replace(job->dividends, g_strdup(call->symbol), dividends);
	fetched(call->task);
	g_free(call->symbol);
	g_free(call);
}

static void
on_splits(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	SymbolCall *call = user_data;
	FetchJob *job = g_task_get_task_data(call->task);
	GPtrArray *splits;

	splits = ticker_market_service_splits_finish(TICKER_MARKET_SERVICE(source), result, NULL);
	if (splits != NULL)
		g_hash_table_replace(job->splits, g_strdup(call->symbol), splits);
	fetched(call->task);
	g_free(call->symbol);
	g_free(call);
}

/**
 * ticker_backtest_async:
 * @market: the market service
 * @collections: the collections (for tag selectors)
 * @strategy: the strategy
 * @from: the first day, or %TICKER_DAY_NONE
 * @to: the last day, or %TICKER_DAY_NONE
 * @policy: how to fetch prices, dividends and splits
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Resolves the strategy's securities, fetches their prices, dividends and
 * splits, and replays it. A security without prices is left out, with an
 * issue.
 */
void
ticker_backtest_async(
	TickerMarketService *market,
	TickerCollections   *collections,
	TickerStrategy      *strategy,
	TickerDay            from,
	TickerDay            to,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GHashTable) symbols = NULL;
	GHashTableIter iter;
	gpointer key;
	FetchJob *job;
	guint i;
	guint j;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));
	g_return_if_fail(strategy != NULL);

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_backtest_async);
	job = g_new0(FetchJob, 1);
	job->strategy = ticker_strategy_ref(strategy);
	job->issues = g_ptr_array_new_with_free_func(g_free);
	job->sleeves = ticker_strategy_resolve(strategy, collections, job->issues);
	job->bars = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)ticker_bar_series_unref);
	job->dividends = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	job->splits = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	job->from = from;
	job->to = to;
	g_task_set_task_data(task, job, fetch_job_free);

	symbols = g_hash_table_new(g_str_hash, g_str_equal);
	for (i = 0; i < job->sleeves->len; i++) {
		GStrv sleeve = g_ptr_array_index(job->sleeves, i);

		for (j = 0; sleeve[j] != NULL; j++)
			g_hash_table_add(symbols, sleeve[j]);
	}
	/* three requests a symbol, and one held for the start */
	job->pending = g_hash_table_size(symbols) * 3 + 1;
	g_hash_table_iter_init(&iter, symbols);
	while (g_hash_table_iter_next(&iter, &key, NULL)) {
		SymbolCall *history_call = g_new0(SymbolCall, 1);
		SymbolCall *dividends_call = g_new0(SymbolCall, 1);
		SymbolCall *splits_call = g_new0(SymbolCall, 1);

		history_call->task = g_object_ref(task);
		history_call->symbol = g_strdup(key);
		ticker_market_service_history_async(market, key, TICKER_DAY_NONE, to, policy, cancellable, on_history,
			history_call);
		dividends_call->task = g_object_ref(task);
		dividends_call->symbol = g_strdup(key);
		ticker_market_service_dividends_async(market, key, TICKER_DAY_NONE, to, policy, cancellable, on_dividends,
			dividends_call);
		splits_call->task = g_object_ref(task);
		splits_call->symbol = g_strdup(key);
		ticker_market_service_splits_async(market, key, policy, cancellable, on_splits, splits_call);
	}
	fetched(g_steal_pointer(&task));
}

/**
 * ticker_backtest_finish:
 * @market: the market service
 * @result: the result
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the backtest
 */
TickerBacktest *
ticker_backtest_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
){
	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}
