/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-projection.c - Monte Carlo projections from a backtest.
 *
 * Each path starts at the start value and, month after month, grows by a
 * monthly return drawn at random from the backtest's own months (a
 * bootstrap: history's ups, downs and their sizes, in a new order) and
 * takes the monthly contribution (or withdrawal). A path that runs out
 * stays at zero. A year's income is the value at its start times the
 * yield of the backtest's last year. Paths are drawn from a GRand seeded
 * with @seed, so the same seed gives the same projection.
 *
 * For each year the 10th, 25th, 50th, 75th and 90th percentiles of the
 * paths' values and incomes are kept, with the share of paths depleted.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

G_DEFINE_BOXED_TYPE(TickerProjection, ticker_projection, ticker_projection_ref, ticker_projection_unref)

static const gdouble percentiles[5] = { 10, 25, 50, 75, 90 };

/**
 * ticker_projection_ref:
 * @self: a projection
 *
 * Returns: (transfer full): @self
 */
TickerProjection *
ticker_projection_ref(
	TickerProjection *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_projection_unref:
 * @self: a projection
 *
 * Drops a reference.
 */
void
ticker_projection_unref(
	TickerProjection *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->strategy);
	g_array_unref(self->years);
	g_free(self);
}

static gint
compare_doubles(
	gconstpointer a,
	gconstpointer b
){
	gdouble x = *(const gdouble *)a;
	gdouble y = *(const gdouble *)b;

	return x < y ? -1 : x > y ? 1 : 0;
}

/* the @p-th percentile of @sorted (nearest rank) */
static gdouble
percentile(
	const gdouble *sorted,
	guint          n,
	gdouble        p
){
	guint rank = (guint)ceil(p / 100 * n);

	return sorted[MIN(MAX(rank, 1), n) - 1];
}

/**
 * ticker_projection_run:
 * @history: the backtest whose months are drawn from
 * @start_value: what the paths start with
 * @monthly: what goes in every month (negative: comes out)
 * @years: how many years to project (1 to 100)
 * @paths: how many paths to draw (10 to 100000)
 * @seed: the random seed
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Returns: (transfer full) (nullable): the projection
 */
TickerProjection *
ticker_projection_run(
	const TickerBacktest  *history,
	gdouble                start_value,
	gdouble                monthly,
	guint                  years,
	guint                  paths,
	guint32                seed,
	GError               **error
){
	g_autoptr(GRand) rand = NULL;
	g_autofree gdouble *returns = NULL;
	g_autofree gdouble *values = NULL;     /* paths x years, year-end values */
	g_autofree gdouble *incomes = NULL;    /* paths x years */
	g_autofree gdouble *column = NULL;
	TickerProjection *self;
	guint months;
	guint path;
	guint year;
	guint i;

	g_return_val_if_fail(history != NULL, NULL);

	months = history->points->len > 1 ? history->points->len - 1 : 0;
	if (months < 12) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"a projection needs a year or more of history to draw from; %s has %u months", history->strategy, months);
		return NULL;
	}
	if (years < 1 || years > 100 || paths < 10 || paths > 100000 || !(start_value >= 0) || !isfinite(monthly)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"a projection takes 1 to 100 years, 10 to 100000 paths and a start value of 0 or more");
		return NULL;
	}

	returns = g_new(gdouble, months);
	for (i = 0; i < months; i++)
		returns[i] = g_array_index(history->points, TickerBacktestPoint, i + 1).return_pct / 100;
	values = g_new0(gdouble, (gsize)paths * years);
	incomes = g_new0(gdouble, (gsize)paths * years);
	rand = g_rand_new_with_seed(seed);

	/* draw the paths */
	for (path = 0; path < paths; path++) {
		gdouble value = start_value;

		for (year = 0; year < years; year++) {
			guint m;

			incomes[(gsize)path * years + year] = value * history->income_yield;
			for (m = 0; m < 12; m++) {
				value = value * (1 + returns[g_rand_int_range(rand, 0, (gint32)months)]) + monthly;
				if (value < 0)
					value = 0;
			}
			values[(gsize)path * years + year] = value;
		}
	}

	/* each year's percentiles across the paths */
	self = g_new0(TickerProjection, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->strategy = g_strdup(history->strategy);
	self->paths = paths;
	self->seed = seed;
	self->years = g_array_sized_new(FALSE, TRUE, sizeof(TickerProjectionYear), years);
	column = g_new(gdouble, paths);
	for (year = 0; year < years; year++) {
		TickerProjectionYear row;
		guint depleted = 0;

		memset(&row, 0, sizeof(row));
		row.year = year + 1;
		row.invested = start_value + monthly * 12 * (year + 1);
		for (path = 0; path < paths; path++) {
			column[path] = values[(gsize)path * years + year];
			if (column[path] <= 0)
				depleted++;
		}
		qsort(column, paths, sizeof(gdouble), compare_doubles);
		for (i = 0; i < 5; i++)
			row.value[i] = percentile(column, paths, percentiles[i]);
		for (path = 0; path < paths; path++)
			column[path] = incomes[(gsize)path * years + year];
		qsort(column, paths, sizeof(gdouble), compare_doubles);
		for (i = 0; i < 5; i++)
			row.income[i] = percentile(column, paths, percentiles[i]);
		row.depleted = (gdouble)depleted / paths;
		g_array_append_val(self->years, row);
	}
	return self;
}

/**
 * ticker_projection_year_reaching:
 * @self: a projection
 * @income: a yearly income
 * @percentile: 10, 25, 50, 75 or 90: which of the paths' incomes must reach it
 *
 * The first year whose income at @percentile reaches @income: with 50, the
 * year half the paths get there; with 10, the year nine in ten do.
 *
 * Returns: the year (1 is the coming one), or 0 when no year does
 */
guint
ticker_projection_year_reaching(
	const TickerProjection *self,
	gdouble                 income,
	guint                   percentile
){
	guint index;
	guint i;

	g_return_val_if_fail(self != NULL, 0);

	for (index = 0; index < 5 && (guint)percentiles[index] != percentile; index++)
		;
	g_return_val_if_fail(index < 5, 0);
	for (i = 0; i < self->years->len; i++)
		if (g_array_index(self->years, TickerProjectionYear, i).income[index] >= income)
			return g_array_index(self->years, TickerProjectionYear, i).year;
	return 0;
}
