/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dividends.c - dividend history: split adjustment, schedule
 * inference, merging providers, statistics and projection.
 *
 * Definitions (they are documented in docs/user/dividends.org):
 *
 *   year-end rate  a calendar year's last regular payment, split-adjusted,
 *                  times its payments per year: the annual rate the
 *                  company was paying as the year ended (specials, return
 *                  of capital and the rest are not part of the record).
 *                  Rates rather than totals: an ex-date slipping from
 *                  late December into January moves a payment between
 *                  years, which would make one year's total look like a
 *                  cut and the next an increase. A year whose schedule
 *                  is unknown uses its total;
 *   growth over N  (rate[last] / rate[last - N]) ^ (1 / N) - 1, where
 *                  "last" is the last complete calendar year;
 *   increase       a complete year whose rate exceeds the year before's;
 *   cut            a complete year whose rate is more than 1% below the
 *                  year before's;
 *   TTM            every distribution with an ex-day in the twelve months
 *                  up to the reference day, split-adjusted;
 *   forward        the last regular payment times its payments per year.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

#define CUT_TOLERANCE      (0.01)     /* a fall of more than 1% is a cut */
#define INCREASE_EPSILON   (1e-6)     /* rounding noise is not an increase */

G_DEFINE_BOXED_TYPE(TickerDividendStats, ticker_dividend_stats, ticker_dividend_stats_ref,
	ticker_dividend_stats_unref)

/* dividends sorted by ex-day, sharing the caller's records */
static GPtrArray *
sorted_copy(
	GPtrArray *dividends
){
	GPtrArray *sorted;
	guint i;

	sorted = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; dividends != NULL && i < dividends->len; i++)
		g_ptr_array_add(sorted, ticker_dividend_ref(g_ptr_array_index(dividends, i)));
	g_ptr_array_sort_values(sorted, (GCompareFunc)ticker_dividend_compare);
	return sorted;
}

/* ---------------------------------------------------------------------------
 * Splits
 * ------------------------------------------------------------------------- */

/**
 * ticker_dividends_apply_splits:
 * @dividends: (element-type TickerDividend): dividends, changed in place
 * @splits: (element-type TickerSplit) (nullable): the symbol's splits
 * @amounts_are_adjusted: %TRUE when each @amount is already restated for
 *   later splits (Yahoo reports them so): the as-paid amount is worked
 *   out; %FALSE when each @amount is as paid: the adjusted one is
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Sets both amounts of every dividend from the splits after its ex-day:
 * a $1.00 dividend before a 4-for-1 split is $0.25 adjusted.
 *
 * Returns: %FALSE on overflow (the dividends are then partly updated)
 */
gboolean
ticker_dividends_apply_splits(
	GPtrArray  *dividends,
	GPtrArray  *splits,
	gboolean    amounts_are_adjusted,
	GError    **error
){
	guint i;
	guint j;

	g_return_val_if_fail(dividends != NULL, FALSE);

	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(dividends, i);
		TickerDecimal value;

		value = dividend->amount;
		for (j = 0; splits != NULL && j < splits->len; j++) {
			TickerSplit *split = g_ptr_array_index(splits, j);
			TickerDecimal next;

			if (split->day <= dividend->ex_day)
				continue;
			if (amounts_are_adjusted) {
				/* as paid = adjusted * numerator / denominator */
				TickerDecimal numerator;
				TickerDecimal denominator;

				if (!ticker_decimal_from_int(split->numerator, &numerator, error) ||
				    !ticker_decimal_from_int(split->denominator, &denominator, error) ||
				    !ticker_decimal_mul(&value, &numerator, &next, error) ||
				    !ticker_decimal_div_round(&next, &denominator, TICKER_ROUND_HALF_EVEN, &next, error))
					return FALSE;
			} else if (!ticker_split_adjust_per_share(split, &value, &next, error)) {
				return FALSE;
			}
			value = next;
		}
		if (amounts_are_adjusted) {
			dividend->adjusted_amount = dividend->amount;
			dividend->amount = value;
		} else {
			dividend->adjusted_amount = value;
		}
	}
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Schedules
 * ------------------------------------------------------------------------- */

/* the schedule a typical gap between payments means */
static TickerDividendFrequency
frequency_of_gap(
	gint days
){
	if (days <= 0)
		return TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	if (days <= 10)
		return TICKER_DIVIDEND_FREQUENCY_WEEKLY;
	if (days >= 20 && days <= 45)
		return TICKER_DIVIDEND_FREQUENCY_MONTHLY;
	if (days >= 70 && days <= 115)
		return TICKER_DIVIDEND_FREQUENCY_QUARTERLY;
	if (days >= 150 && days <= 215)
		return TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL;
	if (days >= 320 && days <= 410)
		return TICKER_DIVIDEND_FREQUENCY_ANNUAL;
	return TICKER_DIVIDEND_FREQUENCY_IRREGULAR;
}

static gint
compare_int(
	gconstpointer a,
	gconstpointer b
){
	return *(const gint *)a - *(const gint *)b;
}

static gint
compare_double(
	gconstpointer a,
	gconstpointer b
){
	gdouble x = *(const gdouble *)a;
	gdouble y = *(const gdouble *)b;

	return x < y ? -1 : x > y ? 1 : 0;
}

/**
 * ticker_dividends_infer_frequency:
 * @dividends: (element-type TickerDividend): dividends, changed in place
 *
 * Gives every regular dividend whose schedule is unknown the schedule its
 * neighbours keep: the median gap between the regular ex-days around it
 * (two either side), so one late payment does not change the answer and
 * a change from quarterly to monthly shows where it happened. A lone
 * payment stays unknown.
 */
void
ticker_dividends_infer_frequency(
	GPtrArray *dividends
){
	g_autoptr(GPtrArray) regular = NULL;
	guint i;
	gint j;

	g_return_if_fail(dividends != NULL);

	regular = g_ptr_array_new();
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(dividends, i);

		if (dividend->kind == TICKER_DIVIDEND_KIND_REGULAR)
			g_ptr_array_add(regular, dividend);
	}
	g_ptr_array_sort_values(regular, (GCompareFunc)ticker_dividend_compare);
	for (i = 0; i < regular->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(regular, i);
		gint gaps[4];
		gint n;

		if (dividend->frequency != TICKER_DIVIDEND_FREQUENCY_UNKNOWN)
			continue;
		/* the gaps between consecutive payments in the window i-2 .. i+2 */
		n = 0;
		for (j = (gint)i - 2; j < (gint)i + 2; j++) {
			TickerDividend *a;
			TickerDividend *b;

			if (j < 0 || j + 1 >= (gint)regular->len)
				continue;
			a = g_ptr_array_index(regular, j);
			b = g_ptr_array_index(regular, j + 1);
			gaps[n++] = (gint)(b->ex_day - a->ex_day);
		}
		if (n == 0)
			continue;
		qsort(gaps, (gsize)n, sizeof gaps[0], compare_int);
		/* the lower median: two gaps of 30 and 90 (a change) read as monthly */
		dividend->frequency = frequency_of_gap(gaps[(n - 1) / 2]);
	}
}

/* the median amount of up to @want regular payments of @regular from
 * index @from stepping by @step (-1: earlier, +1: later); NaN when none */
static gdouble
neighbour_median(
	GPtrArray *regular,
	gint       from,
	gint       step,
	guint      want
){
	gdouble amounts[TICKER_DIVIDEND_OUTLIER_NEIGHBOURS];
	guint n;
	gint j;

	n = 0;
	for (j = from; j >= 0 && j < (gint)regular->len && n < MIN(want, TICKER_DIVIDEND_OUTLIER_NEIGHBOURS); j += step)
		amounts[n++] = ticker_decimal_to_double(&((TickerDividend *)g_ptr_array_index(regular, j))->amount);
	if (n == 0)
		return NAN;
	qsort(amounts, (gsize)n, sizeof amounts[0], compare_double);
	return n % 2 == 1 ? amounts[n / 2] : (amounts[n / 2 - 1] + amounts[n / 2]) / 2.0;
}

/**
 * ticker_dividends_mark_specials:
 * @dividends: (element-type TickerDividend): dividends, changed in place
 *
 * Marks as %TICKER_DIVIDEND_KIND_SPECIAL every "regular" payment far
 * larger than the regular payments around it: more than
 * %TICKER_DIVIDEND_OUTLIER_FACTOR times the median of up to
 * %TICKER_DIVIDEND_OUTLIER_NEIGHBOURS regular payments before it, and
 * more than that times the median of those after it (when there are
 * any). Providers list a spin-off's value or a one-off return of capital
 * as a dividend -- Altria's distributions of Kraft (2007, $21.91 a share)
 * and Philip Morris International (2008, $51.06) next to a regular $0.86
 * -- and counted as regular they swamp every yearly total, growth rate and
 * forecast. Asking both sides keeps a real change of schedule regular:
 * after a switch from monthly to annual payments, the payments after the
 * first annual one are as large as it. A payment at either end of the
 * history, with neighbours on one side only, must also be that many times
 * its nearest neighbour.
 *
 * Returns: how many payments were marked
 */
guint
ticker_dividends_mark_specials(
	GPtrArray *dividends
){
	g_autoptr(GPtrArray) regular = NULL;
	g_autoptr(GPtrArray) marked = NULL;
	guint i;

	g_return_val_if_fail(dividends != NULL, 0);

	regular = g_ptr_array_new();
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(dividends, i);

		if (dividend->kind == TICKER_DIVIDEND_KIND_REGULAR)
			g_ptr_array_add(regular, dividend);
	}
	g_ptr_array_sort_values(regular, (GCompareFunc)ticker_dividend_compare);

	/* judged against the history as it came, then marked: one outlier does
	 * not hide behind another */
	marked = g_ptr_array_new();
	for (i = 0; i < regular->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(regular, i);
		gdouble amount;
		gdouble before;
		gdouble after;

		amount = ticker_decimal_to_double(&dividend->amount);
		before = neighbour_median(regular, (gint)i - 1, -1, TICKER_DIVIDEND_OUTLIER_NEIGHBOURS);
		after = neighbour_median(regular, (gint)i + 1, 1, TICKER_DIVIDEND_OUTLIER_NEIGHBOURS);
		/* a lone payment, or one with nothing to compare against, stays */
		if (!isfinite(before) && !isfinite(after))
			continue;
		if (isfinite(before) && !(before > 0 && amount > TICKER_DIVIDEND_OUTLIER_FACTOR * before))
			continue;
		if (isfinite(after) && !(after > 0 && amount > TICKER_DIVIDEND_OUTLIER_FACTOR * after))
			continue;
		/* at either end of the history, the nearest payment must agree: the
		 * last of a new, larger schedule is judged mostly against the old one */
		if (!isfinite(before) || !isfinite(after)) {
			gdouble nearest;

			nearest = neighbour_median(regular, isfinite(before) ? (gint)i - 1 : (gint)i + 1,
				isfinite(before) ? -1 : 1, 1);
			if (!(amount > TICKER_DIVIDEND_OUTLIER_FACTOR * nearest))
				continue;
		}
		g_ptr_array_add(marked, dividend);
	}
	for (i = 0; i < marked->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(marked, i);

		dividend->kind = TICKER_DIVIDEND_KIND_SPECIAL;
		dividend->frequency = TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	}
	return marked->len;
}

/* ---------------------------------------------------------------------------
 * Merging providers
 * ------------------------------------------------------------------------- */

/* whether a provider name already appears in "a+b+c" */
static gboolean
has_provider(
	const gchar *providers,
	const gchar *name
){
	g_auto(GStrv) parts = NULL;

	if (providers == NULL)
		return FALSE;
	parts = g_strsplit(providers, "+", -1);
	return g_strv_contains((const gchar * const *)parts, name);
}

/* the record in @into describing the same payment as @other, or NULL */
static TickerDividend *
find_match(
	GPtrArray      *into,
	guint           count,      /* only the first @count records */
	TickerDividend *other
){
	TickerDividend *best;
	gint best_distance;
	guint i;

	best = NULL;
	best_distance = TICKER_DIVIDEND_MATCH_DAYS + 1;
	for (i = 0; i < count; i++) {
		TickerDividend *candidate = g_ptr_array_index(into, i);
		gint distance = ABS((gint)(candidate->ex_day - other->ex_day));

		if (candidate->kind != other->kind || distance >= best_distance)
			continue;
		best = candidate;
		best_distance = distance;
	}
	return best;
}

/**
 * ticker_dividends_merge:
 * @into: (element-type TickerDividend): the primary provider's dividends,
 *   completed in place
 * @other: (element-type TickerDividend): another provider's dividends
 * @other_provider: the other provider's name
 * @notes: (element-type utf8) (nullable): receives a message for every
 *   amount the two disagree on
 *
 * Completes one provider's dividend history with another's. A payment
 * both know (same kind, ex-days at most %TICKER_DIVIDEND_MATCH_DAYS apart)
 * keeps the primary's amount and ex-day and takes the dates and schedule
 * the primary lacks; an amount differing by more than 0.5% is noted. A
 * payment only @other knows is added. Merged records name every provider
 * that supplied them ("yahoo+fmp").
 *
 * Returns: how many payments were added
 */
guint
ticker_dividends_merge(
	GPtrArray   *into,
	GPtrArray   *other,
	const gchar *other_provider,
	GPtrArray   *notes
){
	guint added;
	guint original;
	guint i;

	g_return_val_if_fail(into != NULL && other != NULL && other_provider != NULL, 0);

	added = 0;
	original = into->len;
	for (i = 0; i < other->len; i++) {
		TickerDividend *theirs = g_ptr_array_index(other, i);
		TickerDividend *ours;
		gdouble a;
		gdouble b;

		/* only the primary's own records can match: two of @other's never merge */
		ours = find_match(into, original, theirs);
		if (ours == NULL) {
			TickerDividend *copy = ticker_dividend_dup(theirs);

			ticker_dividend_set_provider(copy, other_provider);
			g_ptr_array_add(into, copy);
			added++;
			continue;
		}
		if (ours->declared_day == TICKER_DAY_NONE)
			ours->declared_day = theirs->declared_day;
		if (ours->record_day == TICKER_DAY_NONE)
			ours->record_day = theirs->record_day;
		if (ours->pay_day == TICKER_DAY_NONE)
			ours->pay_day = theirs->pay_day;
		if (ours->frequency == TICKER_DIVIDEND_FREQUENCY_UNKNOWN ||
		    ours->frequency == TICKER_DIVIDEND_FREQUENCY_IRREGULAR)
			if (theirs->frequency != TICKER_DIVIDEND_FREQUENCY_UNKNOWN)
				ours->frequency = theirs->frequency;
		if (!has_provider(ours->provider, other_provider)) {
			g_autofree gchar *names = ours->provider != NULL ?
				g_strdup_printf("%s+%s", ours->provider, other_provider) : g_strdup(other_provider);

			ticker_dividend_set_provider(ours, names);
		}
		/* compare like with like: the split-adjusted amounts */
		a = ticker_decimal_to_double(&ours->adjusted_amount);
		b = ticker_decimal_to_double(&theirs->adjusted_amount);
		if (notes != NULL && fabs(a - b) > 0.005 * MAX(fabs(a), fabs(b)) && fabs(a - b) >= 0.0001) {
			g_autofree gchar *day = ticker_day_to_iso(ours->ex_day);
			g_autofree gchar *mine = ticker_decimal_to_string(&ours->adjusted_amount);
			g_autofree gchar *their = ticker_decimal_to_string(&theirs->adjusted_amount);

			g_ptr_array_add(notes, g_strdup_printf("%s ex %s: %s reports %s, %s reports %s (kept %s)",
				ours->symbol, day, ours->provider, mine, other_provider, their, mine));
		}
	}
	g_ptr_array_sort_values(into, (GCompareFunc)ticker_dividend_compare);
	return added;
}

/* ---------------------------------------------------------------------------
 * Annual totals
 * ------------------------------------------------------------------------- */

/**
 * ticker_dividends_annual_totals:
 * @dividends: (element-type TickerDividend): dividends
 * @first_year: (out): the year of the first element
 *
 * Totals the split-adjusted regular dividends by the calendar year of
 * their ex-day, every year from the first to the last (a year without a
 * payment is 0).
 *
 * Returns: (transfer full) (element-type gdouble): the totals, empty
 *   without regular dividends
 */
GArray *
ticker_dividends_annual_totals(
	GPtrArray *dividends,
	gint      *first_year
){
	GArray *totals;
	gint first;
	gint last;
	guint i;

	g_return_val_if_fail(dividends != NULL && first_year != NULL, NULL);

	totals = g_array_new(FALSE, TRUE, sizeof(gdouble));
	first = G_MAXINT;
	last = G_MININT;
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(dividends, i);
		gint year;

		if (dividend->kind != TICKER_DIVIDEND_KIND_REGULAR)
			continue;
		ticker_day_get_ymd(dividend->ex_day, &year, NULL, NULL);
		first = MIN(first, year);
		last = MAX(last, year);
	}
	*first_year = first == G_MAXINT ? 0 : first;
	if (first == G_MAXINT)
		return totals;
	g_array_set_size(totals, (guint)(last - first + 1));
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(dividends, i);
		gint year;

		if (dividend->kind != TICKER_DIVIDEND_KIND_REGULAR)
			continue;
		ticker_day_get_ymd(dividend->ex_day, &year, NULL, NULL);
		g_array_index(totals, gdouble, year - first) += ticker_decimal_to_double(&dividend->adjusted_amount);
	}
	return totals;
}

/* ---------------------------------------------------------------------------
 * Statistics
 * ------------------------------------------------------------------------- */

/*
 * year_end_rates:
 * Each calendar year's regular dividend rate as the year ended (see the
 * definitions above), from the first year with a regular payment to the
 * last; a year without one is 0.
 */
static GArray *
year_end_rates(
	GPtrArray *sorted,
	gint      *first_year
){
	g_autoptr(GArray) totals = NULL;
	GArray *rates;
	guint i;

	totals = ticker_dividends_annual_totals(sorted, first_year);
	rates = g_array_new(FALSE, TRUE, sizeof(gdouble));
	g_array_set_size(rates, totals->len);
	for (i = 0; i < sorted->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(sorted, i);
		guint per_year;
		gint year;

		if (dividend->kind != TICKER_DIVIDEND_KIND_REGULAR)
			continue;
		ticker_day_get_ymd(dividend->ex_day, &year, NULL, NULL);
		per_year = ticker_dividend_frequency_per_year(dividend->frequency);
		/* sorted by ex-day: the last regular payment of the year wins */
		g_array_index(rates, gdouble, year - *first_year) = per_year > 0 ?
			ticker_decimal_to_double(&dividend->adjusted_amount) * per_year :
			-1.0;    /* unknown schedule: the total, below */
	}
	for (i = 0; i < rates->len; i++)
		if (g_array_index(rates, gdouble, i) < 0)
			g_array_index(rates, gdouble, i) = g_array_index(totals, gdouble, i);
	return rates;
}

/* the step from one payment to the next on a schedule */
static TickerDay
next_on_schedule(
	TickerDay               day,
	TickerDividendFrequency frequency
){
	switch (frequency) {
	case TICKER_DIVIDEND_FREQUENCY_WEEKLY:
		return day + 7;
	case TICKER_DIVIDEND_FREQUENCY_MONTHLY:
		return ticker_day_add_months(day, 1);
	case TICKER_DIVIDEND_FREQUENCY_QUARTERLY:
		return ticker_day_add_months(day, 3);
	case TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL:
		return ticker_day_add_months(day, 6);
	case TICKER_DIVIDEND_FREQUENCY_ANNUAL:
		return ticker_day_add_months(day, 12);
	case TICKER_DIVIDEND_FREQUENCY_UNKNOWN:
	case TICKER_DIVIDEND_FREQUENCY_IRREGULAR:
	default:
		return TICKER_DAY_NONE;
	}
}

/* the schedule of the latest regular payment, inferred when unknown */
static TickerDividendFrequency
current_frequency(
	GPtrArray *regular   /* sorted, regular only, up to the reference day */
){
	TickerDividend *last;
	TickerDividend *before;

	if (regular->len == 0)
		return TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	last = g_ptr_array_index(regular, regular->len - 1);
	if (last->frequency != TICKER_DIVIDEND_FREQUENCY_UNKNOWN)
		return last->frequency;
	if (regular->len < 2)
		return TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	before = g_ptr_array_index(regular, regular->len - 2);
	return frequency_of_gap((gint)(last->ex_day - before->ex_day));
}

/**
 * ticker_dividend_stats_compute:
 * @symbol: the symbol
 * @dividends: (element-type TickerDividend): its dividend history
 * @today: the reference day (normally today)
 * @price: (nullable): the price, for the yield
 * @eps: the trailing earnings per share, for the payout ratio; NaN if unknown
 *
 * Reads a dividend history; see the definitions at the top of
 * ticker-dividends.c and in docs/user/dividends.org.
 *
 * Returns: (transfer full): the statistics
 */
TickerDividendStats *
ticker_dividend_stats_compute(
	const gchar         *symbol,
	GPtrArray           *dividends,
	TickerDay            today,
	const TickerDecimal *price,
	gdouble              eps
){
	g_autoptr(GPtrArray) sorted = NULL;
	g_autoptr(GPtrArray) regular = NULL;
	g_autoptr(GArray) rates = NULL;
	TickerDividendStats *self;
	TickerDividend *last_regular;
	gint first_year;
	gint this_year;
	gint last_year;
	gint year;
	guint i;

	g_return_val_if_fail(symbol != NULL && dividends != NULL, NULL);

	self = g_new0(TickerDividendStats, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->first_ex_day = TICKER_DAY_NONE;
	self->last_ex_day = TICKER_DAY_NONE;
	self->last_pay_day = TICKER_DAY_NONE;
	self->next_ex_day = TICKER_DAY_NONE;
	self->next_pay_day = TICKER_DAY_NONE;
	self->growth_1y = self->growth_3y = self->growth_5y = self->growth_10y = self->growth_20y = NAN;
	self->yield = self->payout_ratio = self->chowder = NAN;

	sorted = sorted_copy(dividends);
	self->payments = sorted->len;
	if (sorted->len == 0)
		return self;
	memcpy(self->currency, ((TickerDividend *)g_ptr_array_index(sorted, 0))->currency, 4);
	self->first_ex_day = ((TickerDividend *)g_ptr_array_index(sorted, 0))->ex_day;

	/* the past: TTM over every kind, the regular record for the rest */
	regular = g_ptr_array_new();
	for (i = 0; i < sorted->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(sorted, i);
		TickerDecimal sum;

		if (dividend->ex_day > today) {
			/* the first announced payment is the next one */
			if (self->next_ex_day == TICKER_DAY_NONE) {
				self->next_ex_day = dividend->ex_day;
				self->next_pay_day = dividend->pay_day;
				self->next_amount = dividend->adjusted_amount;
				self->next_announced = TRUE;
			}
			continue;
		}
		self->last_ex_day = dividend->ex_day;
		self->last_pay_day = dividend->pay_day;
		self->last_amount = dividend->adjusted_amount;
		if (dividend->ex_day > ticker_day_add_years(today, -1) &&
		    ticker_decimal_add(&self->ttm, &dividend->adjusted_amount, &sum, NULL))
			self->ttm = sum;
		if (dividend->kind == TICKER_DIVIDEND_KIND_REGULAR)
			g_ptr_array_add(regular, dividend);
	}

	/* the forward rate and the next payment, from the regular schedule */
	self->frequency = current_frequency(regular);
	last_regular = regular->len > 0 ? g_ptr_array_index(regular, regular->len - 1) : NULL;
	if (last_regular != NULL) {
		guint per_year = ticker_dividend_frequency_per_year(self->frequency);
		TickerDecimal times;

		self->last_amount = last_regular->adjusted_amount;
		if (per_year > 0 && ticker_decimal_from_int(per_year, &times, NULL) &&
		    ticker_decimal_mul(&last_regular->adjusted_amount, &times, &self->forward, NULL)) {
			/* forward set */
		} else {
			self->forward = self->ttm;
		}
		if (self->next_ex_day == TICKER_DAY_NONE) {
			TickerDay next = next_on_schedule(last_regular->ex_day, self->frequency);

			/* project only a schedule that is still running */
			while (next != TICKER_DAY_NONE && next <= today)
				next = next_on_schedule(next, self->frequency);
			if (next != TICKER_DAY_NONE && today - last_regular->ex_day <= 2 * 366) {
				self->next_ex_day = next;
				self->next_pay_day = last_regular->pay_day != TICKER_DAY_NONE ?
					next + (last_regular->pay_day - last_regular->ex_day) : TICKER_DAY_NONE;
				self->next_amount = last_regular->adjusted_amount;
			}
		}
	}

	/* the yearly record: growth, increases, cuts, from year-end rates */
	rates = year_end_rates(sorted, &first_year);
	ticker_day_get_ymd(today, &this_year, NULL, NULL);
	last_year = this_year - 1;
	if (rates->len > 0) {
		gint top = MIN(last_year, first_year + (gint)rates->len - 1);
		guint years[] = { 1, 3, 5, 10, 20 };
		gdouble *slots[] = { &self->growth_1y, &self->growth_3y, &self->growth_5y,
			&self->growth_10y, &self->growth_20y };

#define RATE(y) (((y) >= first_year && (y) < first_year + (gint)rates->len) ? \
	g_array_index(rates, gdouble, (y) - first_year) : 0.0)

		/* growth: both years must have a rate, and the last be complete */
		for (i = 0; i < G_N_ELEMENTS(years); i++) {
			gint from = last_year - (gint)years[i];

			if (top != last_year || from < first_year || RATE(from) <= 0 || RATE(last_year) <= 0)
				continue;
			*slots[i] = pow(RATE(last_year) / RATE(from), 1.0 / years[i]) - 1.0;
		}
		for (year = top; year - 1 >= first_year; year--) {
			if (RATE(year) > RATE(year - 1) * (1.0 + INCREASE_EPSILON) && RATE(year - 1) > 0)
				self->years_of_increases++;
			else
				break;
		}
		for (year = top; year - 1 >= first_year; year--) {
			if (RATE(year) < RATE(year - 1) * (1.0 - CUT_TOLERANCE)) {
				self->last_cut_year = year;
				break;
			}
			self->years_without_cut++;
		}
#undef RATE
	}

	/* what needs a price or earnings */
	if (price != NULL && ticker_decimal_sign(price) > 0)
		self->yield = ticker_decimal_to_double(&self->forward) / ticker_decimal_to_double(price);
	if (isfinite(eps) && eps > 0)
		self->payout_ratio = ticker_decimal_to_double(&self->ttm) / eps;
	if (isfinite(self->yield) && isfinite(self->growth_5y))
		self->chowder = 100.0 * (self->yield + self->growth_5y);
	return self;
}

/**
 * ticker_dividend_stats_ref:
 * @self: statistics
 *
 * Returns: (transfer full): @self
 */
TickerDividendStats *
ticker_dividend_stats_ref(
	TickerDividendStats *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_dividend_stats_unref:
 * @self: statistics
 *
 * Drops a reference.
 */
void
ticker_dividend_stats_unref(
	TickerDividendStats *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self);
}

/**
 * ticker_dividend_stats_get_growth:
 * @self: statistics
 * @years: 1, 3, 5, 10 or 20
 *
 * Returns: the annual growth over @years, a fraction; NaN if unknown
 */
gdouble
ticker_dividend_stats_get_growth(
	const TickerDividendStats *self,
	guint                      years
){
	g_return_val_if_fail(self != NULL, NAN);

	switch (years) {
	case 1:
		return self->growth_1y;
	case 3:
		return self->growth_3y;
	case 5:
		return self->growth_5y;
	case 10:
		return self->growth_10y;
	case 20:
		return self->growth_20y;
	default:
		return NAN;
	}
}

/* ---------------------------------------------------------------------------
 * Projection
 * ------------------------------------------------------------------------- */

/**
 * ticker_dividends_project:
 * @dividends: (element-type TickerDividend): a symbol's dividend history
 * @from: the first ex-day wanted
 * @to: the last ex-day wanted
 *
 * The payments expected between @from and @to: the announced ones (known
 * records in the range) followed by the regular schedule carried forward
 * from the latest regular payment, at its amount. Projected records have
 * the provider "projected". A schedule that stopped (no regular payment
 * in the two years before @from) is not carried forward.
 *
 * Returns: (transfer full) (element-type TickerDividend): the payments
 */
GPtrArray *
ticker_dividends_project(
	GPtrArray *dividends,
	TickerDay  from,
	TickerDay  to
){
	g_autoptr(GPtrArray) sorted = NULL;
	GPtrArray *out;
	TickerDividend *last_regular;
	TickerDividendFrequency frequency;
	TickerDay next;
	guint i;

	g_return_val_if_fail(dividends != NULL, NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	sorted = sorted_copy(dividends);
	last_regular = NULL;
	for (i = 0; i < sorted->len; i++) {
		TickerDividend *dividend = g_ptr_array_index(sorted, i);

		if (dividend->ex_day >= from && dividend->ex_day <= to)
			g_ptr_array_add(out, ticker_dividend_ref(dividend));
		if (dividend->kind == TICKER_DIVIDEND_KIND_REGULAR)
			last_regular = dividend;
	}
	if (last_regular == NULL || from - last_regular->ex_day > 2 * 366)
		return out;

	/* the schedule: the last payment's, or the one its neighbours keep */
	{
		g_autoptr(GPtrArray) regular = g_ptr_array_new();

		for (i = 0; i < sorted->len; i++)
			if (((TickerDividend *)g_ptr_array_index(sorted, i))->kind == TICKER_DIVIDEND_KIND_REGULAR)
				g_ptr_array_add(regular, g_ptr_array_index(sorted, i));
		frequency = current_frequency(regular);
	}
	for (next = next_on_schedule(last_regular->ex_day, frequency);
	     next != TICKER_DAY_NONE && next <= to;
	     next = next_on_schedule(next, frequency)) {
		TickerDividend *projected;

		if (next < from)
			continue;
		projected = ticker_dividend_dup(last_regular);
		projected->ex_day = next;
		projected->declared_day = TICKER_DAY_NONE;
		projected->record_day = TICKER_DAY_NONE;
		projected->pay_day = last_regular->pay_day != TICKER_DAY_NONE ?
			next + (last_regular->pay_day - last_regular->ex_day) : TICKER_DAY_NONE;
		projected->frequency = frequency;
		ticker_dividend_set_provider(projected, "projected");
		g_ptr_array_add(out, projected);
	}
	return out;
}
