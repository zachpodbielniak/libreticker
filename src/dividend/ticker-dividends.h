/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dividends.h - dividend history: split adjustment, schedules,
 * merging providers' records, and the statistics a dividend investor
 * reads (TTM, forward rate, growth, streaks, cuts, the next payment).
 *
 * Everything here is a pure function of the records it is given, so the
 * market service, the commands and the LQL sources share one definition
 * of "five-year dividend growth" and "years of increases".
 */

#ifndef TICKER_DIVIDENDS_H
#define TICKER_DIVIDENDS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../market/ticker-market.h"

G_BEGIN_DECLS

/**
 * TICKER_DIVIDEND_MATCH_DAYS:
 *
 * How many days apart two providers' ex-dates may be and still describe
 * the same payment (providers disagree by a day around holidays).
 */
#define TICKER_DIVIDEND_MATCH_DAYS (3)

gboolean
ticker_dividends_apply_splits(
	GPtrArray  *dividends,
	GPtrArray  *splits,
	gboolean    amounts_are_adjusted,
	GError    **error
);

/**
 * TICKER_DIVIDEND_OUTLIER_FACTOR:
 *
 * How many times the regular payments around it a "regular" payment must
 * be to count as special (see ticker_dividends_mark_specials()).
 */
#define TICKER_DIVIDEND_OUTLIER_FACTOR (5.0)

/**
 * TICKER_DIVIDEND_OUTLIER_NEIGHBOURS:
 *
 * How many regular payments on each side ticker_dividends_mark_specials()
 * compares a payment with.
 */
#define TICKER_DIVIDEND_OUTLIER_NEIGHBOURS (4)

guint
ticker_dividends_mark_specials(
	GPtrArray *dividends
);

void
ticker_dividends_infer_frequency(
	GPtrArray *dividends
);

guint
ticker_dividends_merge(
	GPtrArray   *into,
	GPtrArray   *other,
	const gchar *other_provider,
	GPtrArray   *notes
);

/**
 * TickerDividendStats:
 * @symbol: the symbol
 * @currency: the dividends' currency
 * @payments: how many payments are known
 * @first_ex_day: the oldest known ex-day, or %TICKER_DAY_NONE
 * @last_ex_day: the latest ex-day on or before the reference day
 * @last_pay_day: that payment's pay day, or %TICKER_DAY_NONE
 * @last_amount: that payment's split-adjusted amount per share
 * @frequency: the current regular schedule
 * @ttm: split-adjusted cash per share with ex-days in the last twelve months
 * @forward: the last regular payment times the payments per year
 * @growth_1y: annual growth of the regular dividend rate (each year's
 *   last regular payment times its payments per year) over 1 year, a
 *   fraction; NaN when the history is too short
 * @growth_3y: over 3 years
 * @growth_5y: over 5 years
 * @growth_10y: over 10 years
 * @growth_20y: over 20 years
 * @years_of_increases: consecutive complete calendar years, ending last
 *   year, whose year-end regular dividend rate rose
 * @years_without_cut: consecutive complete years without a cut (a fall of
 *   the rate by more than 1%)
 * @last_cut_year: the latest year whose rate fell more than 1%, or 0
 * @next_ex_day: the projected (or announced) next ex-day, or %TICKER_DAY_NONE
 * @next_pay_day: the projected (or announced) next pay day, or %TICKER_DAY_NONE
 * @next_amount: the projected next amount per share
 * @next_announced: whether the next payment is announced rather than projected
 * @yield: @forward over the price given, a fraction; NaN without a price
 * @payout_ratio: @ttm over the EPS given, a fraction; NaN without one
 * @chowder: the yield plus the five-year growth, in percent points; NaN
 *   when either is unknown
 *
 * What a dividend history says about a symbol.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar                   *symbol;
	gchar                    currency[4];
	guint                    payments;
	TickerDay                first_ex_day;
	TickerDay                last_ex_day;
	TickerDay                last_pay_day;
	TickerDecimal            last_amount;
	TickerDividendFrequency  frequency;
	TickerDecimal            ttm;
	TickerDecimal            forward;
	gdouble                  growth_1y;
	gdouble                  growth_3y;
	gdouble                  growth_5y;
	gdouble                  growth_10y;
	gdouble                  growth_20y;
	guint                    years_of_increases;
	guint                    years_without_cut;
	gint                     last_cut_year;
	TickerDay                next_ex_day;
	TickerDay                next_pay_day;
	TickerDecimal            next_amount;
	gboolean                 next_announced;
	gdouble                  yield;
	gdouble                  payout_ratio;
	gdouble                  chowder;
} TickerDividendStats;

GType
ticker_dividend_stats_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DIVIDEND_STATS (ticker_dividend_stats_get_type())

TickerDividendStats *
ticker_dividend_stats_compute(
	const gchar         *symbol,
	GPtrArray           *dividends,
	TickerDay            today,
	const TickerDecimal *price,
	gdouble              eps
);

TickerDividendStats *
ticker_dividend_stats_ref(
	TickerDividendStats *self
);

void
ticker_dividend_stats_unref(
	TickerDividendStats *self
);

gdouble
ticker_dividend_stats_get_growth(
	const TickerDividendStats *self,
	guint                      years
);

GPtrArray *
ticker_dividends_project(
	GPtrArray *dividends,
	TickerDay  from,
	TickerDay  to
);

GArray *
ticker_dividends_annual_totals(
	GPtrArray *dividends,
	gint      *first_year
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerDividendStats, ticker_dividend_stats_unref)

G_END_DECLS

#endif /* TICKER_DIVIDENDS_H */
