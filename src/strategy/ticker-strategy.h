/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-strategy.h - investment strategies, backtests and Monte Carlo
 * projections.
 *
 * A strategy is a set of target sleeves (as a portfolio's: a name, a
 * weight, a selector) with what a backtest needs besides: which securities
 * a sleeve buys, how often it rebalances, whether dividends are
 * reinvested, what goes in at the start and every month after, and what
 * cash earns. Strategies are YAML files, the "strategies" catalogue
 * (data/strategies, ~/.config/libreticker/strategies); they double as the
 * portfolio target presets.
 *
 * A backtest replays a strategy month by month over real prices,
 * dividends and splits: shares are bought at month-end closes, splits
 * change share counts, dividends go to cash or buy more shares, cash earns
 * its yield, contributions come in, and the sleeves are rebalanced as the
 * strategy says. Its figures are estimates and are doubles.
 *
 * A Monte Carlo projection resamples a backtest's monthly returns (a
 * bootstrap, seeded so a run can be repeated) to show the spread of
 * values and income over the years ahead.
 */

#ifndef TICKER_STRATEGY_H
#define TICKER_STRATEGY_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../market/ticker-market-service.h"
#include "../portfolio/ticker-collections.h"

G_BEGIN_DECLS

/**
 * TickerRebalance:
 * @TICKER_REBALANCE_NEVER: never: new money is spread by the targets
 * @TICKER_REBALANCE_MONTHLY: every month
 * @TICKER_REBALANCE_QUARTERLY: every third month
 * @TICKER_REBALANCE_ANNUAL: every twelfth month
 * @TICKER_REBALANCE_BAND: when a sleeve drifts more than the band
 *
 * When a backtest brings the sleeves back to their targets.
 */
typedef enum
{
	TICKER_REBALANCE_NEVER = 0,
	TICKER_REBALANCE_MONTHLY,
	TICKER_REBALANCE_QUARTERLY,
	TICKER_REBALANCE_ANNUAL,
	TICKER_REBALANCE_BAND
} TickerRebalance;

GType
ticker_rebalance_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_REBALANCE (ticker_rebalance_get_type())

/**
 * TickerStrategy:
 * @name: its unique name ("30-30-30-10")
 * @label: (nullable): a one-line description
 * @targets: (element-type TickerTarget): its sleeves, in order
 * @holds: (element-type GStrv): per sleeve, what a backtest buys (empty:
 *   the symbols its selector names: those tagged, or listed)
 * @rebalance: when it rebalances
 * @band: the drift, in percent points, a band rebalance allows
 * @drip: whether dividends buy more shares (else they stay cash)
 * @initial: what goes in at the start
 * @monthly: what goes in every month (negative: comes out)
 * @cash_yield: what cash earns a year, a fraction
 * @builtin: whether it ships with libreticker
 * @origin: the file it came from
 *
 * An investment strategy.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar           *name;
	gchar           *label;
	GPtrArray       *targets;
	GPtrArray       *holds;
	TickerRebalance  rebalance;
	gdouble          band;
	gboolean         drip;
	gdouble          initial;
	gdouble          monthly;
	gdouble          cash_yield;
	gboolean         builtin;
	gchar           *origin;
} TickerStrategy;

GType
ticker_strategy_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_STRATEGY (ticker_strategy_get_type())

TickerStrategy *
ticker_strategy_new(
	const gchar *name
);

TickerStrategy *
ticker_strategy_ref(
	TickerStrategy *self
);

void
ticker_strategy_unref(
	TickerStrategy *self
);

void
ticker_strategy_add_sleeve(
	TickerStrategy      *self,
	const gchar         *sleeve,
	gdouble              weight,
	const gchar         *selector,
	const gchar * const *holds
);

TickerStrategy *
ticker_strategy_new_from_yaml(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
);

gchar *
ticker_strategy_to_yaml(
	const TickerStrategy *self
);

gchar *
ticker_context_save_strategy(
	TickerContext         *context,
	const TickerStrategy  *strategy,
	gboolean               replace,
	GError               **error
);

gboolean
ticker_context_delete_strategy(
	TickerContext  *context,
	const gchar    *name,
	GError        **error
);

GPtrArray *
ticker_strategy_resolve(
	const TickerStrategy *self,
	TickerCollections    *collections,
	GPtrArray            *issues
);

/**
 * TickerBacktestPoint:
 * @day: the month-end the point is for
 * @value: what everything held is worth, cash included
 * @invested: everything put in so far, less what came out
 * @income: dividends and interest received in the month
 * @cash: the cash held
 * @return_pct: the month's return, percent (contributions aside)
 *
 * One month of a backtest.
 */
typedef struct
{
	TickerDay day;
	gdouble   value;
	gdouble   invested;
	gdouble   income;
	gdouble   cash;
	gdouble   return_pct;
} TickerBacktestPoint;

/**
 * TickerBacktest:
 * @strategy: the strategy's name
 * @points: (element-type TickerBacktestPoint): the months, oldest first
 * @from: the first month-end
 * @to: the last month-end
 * @final_value: the value at the end
 * @invested: everything put in, less what came out
 * @cagr: the time-weighted growth a year, a fraction
 * @volatility: the yearly standard deviation of monthly returns, a fraction
 * @max_drawdown: the deepest fall from a high, a fraction (0.25 is -25%)
 * @income_total: all the income received
 * @income_last_year: the income of the last twelve months
 * @income_yield: the last year's income over the final value, a fraction
 * @issues: (element-type utf8): what could not be done as written
 *
 * A strategy replayed over history.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar     *strategy;
	GArray    *points;
	TickerDay  from;
	TickerDay  to;
	gdouble    final_value;
	gdouble    invested;
	gdouble    cagr;
	gdouble    volatility;
	gdouble    max_drawdown;
	gdouble    income_total;
	gdouble    income_last_year;
	gdouble    income_yield;
	GPtrArray *issues;
} TickerBacktest;

GType
ticker_backtest_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_BACKTEST (ticker_backtest_get_type())

TickerBacktest *
ticker_backtest_ref(
	TickerBacktest *self
);

void
ticker_backtest_unref(
	TickerBacktest *self
);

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
);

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
);

TickerBacktest *
ticker_backtest_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
);

/**
 * TickerProjectionYear:
 * @year: years from now (1 is a year from now)
 * @value: (array fixed-size=5): the value's 10th, 25th, 50th, 75th and
 *   90th percentiles across paths
 * @income: (array fixed-size=5): the year's income at those percentiles
 * @invested: everything put in by then
 * @depleted: the share of paths worth nothing by then, a fraction
 *
 * One year of a Monte Carlo projection.
 */
typedef struct
{
	guint   year;
	gdouble value[5];
	gdouble income[5];
	gdouble invested;
	gdouble depleted;
} TickerProjectionYear;

/**
 * TickerProjection:
 * @strategy: the strategy's name
 * @paths: how many paths were drawn
 * @seed: the seed they were drawn with
 * @years: (element-type TickerProjectionYear): year by year
 *
 * A Monte Carlo projection of a strategy.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar   *strategy;
	guint    paths;
	guint32  seed;
	GArray  *years;
} TickerProjection;

GType
ticker_projection_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PROJECTION (ticker_projection_get_type())

TickerProjection *
ticker_projection_ref(
	TickerProjection *self
);

void
ticker_projection_unref(
	TickerProjection *self
);

TickerProjection *
ticker_projection_run(
	const TickerBacktest  *history,
	gdouble                start_value,
	gdouble                monthly,
	guint                  years,
	guint                  paths,
	guint32                seed,
	GError               **error
);

guint
ticker_projection_year_reaching(
	const TickerProjection *self,
	gdouble                 income,
	guint                   percentile
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerStrategy, ticker_strategy_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerBacktest, ticker_backtest_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerProjection, ticker_projection_unref)

G_END_DECLS

#endif /* TICKER_STRATEGY_H */
