/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-dividends.c - the dividend module: split adjustment both ways,
 * schedule inference, merging two providers' histories, statistics and
 * projection. Pure functions over hand-made histories, so every number
 * is checked against arithmetic done here.
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

static TickerDay
day(
	const gchar *text
){
	TickerDay value = ticker_day_parse(text, NULL);

	g_assert_cmpint(value, !=, TICKER_DAY_NONE);
	return value;
}

static TickerDecimal
dec(
	const gchar *text
){
	TickerDecimal value;

	g_assert_true(ticker_decimal_parse(text, &value, NULL));
	return value;
}

static void
assert_decimal(
	const TickerDecimal *value,
	const gchar         *text
){
	TickerDecimal expected = dec(text);
	g_autofree gchar *shown = ticker_decimal_to_string(value);

	if (!ticker_decimal_equal(value, &expected))
		g_error("expected %s, got %s", text, shown);
}

/* a dividend; @provider may be NULL */
static TickerDividend *
dividend(
	const gchar             *ex,
	const gchar             *amount,
	TickerDividendKind       kind,
	TickerDividendFrequency  frequency,
	const gchar             *provider
){
	TickerDecimal value = dec(amount);
	TickerDividend *d = ticker_dividend_new("TEST", "USD", day(ex), &value);

	d->kind = kind;
	d->frequency = frequency;
	if (provider != NULL)
		ticker_dividend_set_provider(d, provider);
	return d;
}

static GPtrArray *
history(
	void
){
	return g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
}

/* quarterly regular payments of @amounts[i] in year @first + i (Mar, Jun, Sep, Dec 15) */
static GPtrArray *
quarterly(
	gint          first,
	const gchar **amounts
){
	GPtrArray *list = history();
	guint i;
	gint q;

	for (i = 0; amounts[i] != NULL; i++) {
		for (q = 0; q < 4; q++) {
			g_autofree gchar *ex = g_strdup_printf("%04d-%02d-15", first + (gint)i, 3 + q * 3);
			TickerDividend *d = dividend(ex, amounts[i], TICKER_DIVIDEND_KIND_REGULAR,
				TICKER_DIVIDEND_FREQUENCY_QUARTERLY, "test");

			d->pay_day = d->ex_day + 14;
			g_ptr_array_add(list, d);
		}
	}
	return list;
}

/* ---------------------------------------------------------------------------
 * Splits
 * ------------------------------------------------------------------------- */

static void
test_splits(
	void
){
	g_autoptr(GPtrArray) paid = history();
	g_autoptr(GPtrArray) adjusted = history();
	g_autoptr(GPtrArray) splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	g_autoptr(GError) error = NULL;

	/* a 4:1 in 2020, a 1:10 reverse in 2022 */
	g_ptr_array_add(splits, ticker_split_new("TEST", day("2020-08-31"), 4, 1));
	g_ptr_array_add(splits, ticker_split_new("TEST", day("2022-06-01"), 1, 10));

	/* as paid -> adjusted */
	g_ptr_array_add(paid, dividend("2020-08-07", "1.00", 0, 0, NULL));     /* before both: /4 *10 */
	g_ptr_array_add(paid, dividend("2020-08-31", "1.00", 0, 0, NULL));     /* on the split day: after it */
	g_ptr_array_add(paid, dividend("2021-01-01", "0.30", 0, 0, NULL));     /* before the reverse: *10 */
	g_ptr_array_add(paid, dividend("2023-01-01", "2.50", 0, 0, NULL));     /* after both */
	g_assert_true(ticker_dividends_apply_splits(paid, splits, FALSE, &error));
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 0))->adjusted_amount, "2.5");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 0))->amount, "1");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 1))->adjusted_amount, "10");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 2))->adjusted_amount, "3");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 3))->adjusted_amount, "2.5");

	/* adjusted -> as paid: the inverse */
	g_ptr_array_add(adjusted, dividend("2020-08-07", "2.5", 0, 0, NULL));
	g_ptr_array_add(adjusted, dividend("2021-01-01", "3", 0, 0, NULL));
	g_assert_true(ticker_dividends_apply_splits(adjusted, splits, TRUE, &error));
	assert_decimal(&((TickerDividend *)g_ptr_array_index(adjusted, 0))->amount, "1");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(adjusted, 0))->adjusted_amount, "2.5");
	assert_decimal(&((TickerDividend *)g_ptr_array_index(adjusted, 1))->amount, "0.3");

	/* no splits: both amounts are the same */
	g_assert_true(ticker_dividends_apply_splits(paid, NULL, FALSE, &error));
	assert_decimal(&((TickerDividend *)g_ptr_array_index(paid, 0))->adjusted_amount, "1");
}

/* ---------------------------------------------------------------------------
 * Schedules
 * ------------------------------------------------------------------------- */

static void
test_frequency(
	void
){
	g_autoptr(GPtrArray) list = history();
	static const gchar *days[] = {
		"2020-03-15", "2020-06-15", "2020-09-15", "2020-12-15",       /* quarterly */
		"2021-01-31", "2021-02-28", "2021-03-31", "2021-04-30", "2021-05-31", "2021-06-30",  /* then monthly */
		NULL
	};
	guint i;

	for (i = 0; days[i] != NULL; i++)
		g_ptr_array_add(list, dividend(days[i], "0.1", TICKER_DIVIDEND_KIND_REGULAR,
			TICKER_DIVIDEND_FREQUENCY_UNKNOWN, NULL));
	/* a special inside the schedule changes nothing; a known schedule is kept */
	g_ptr_array_add(list, dividend("2020-07-01", "1", TICKER_DIVIDEND_KIND_SPECIAL,
		TICKER_DIVIDEND_FREQUENCY_UNKNOWN, NULL));
	g_ptr_array_add(list, dividend("2019-01-01", "0.1", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_ANNUAL, NULL));
	ticker_dividends_infer_frequency(list);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, 0))->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, 1))->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, 9))->frequency, ==, TICKER_DIVIDEND_FREQUENCY_MONTHLY);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, 10))->frequency, ==, TICKER_DIVIDEND_FREQUENCY_UNKNOWN);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(list, 11))->frequency, ==, TICKER_DIVIDEND_FREQUENCY_ANNUAL);

	/* a lone payment stays unknown */
	{
		g_autoptr(GPtrArray) one = history();

		g_ptr_array_add(one, dividend("2020-01-01", "1", 0, TICKER_DIVIDEND_FREQUENCY_UNKNOWN, NULL));
		ticker_dividends_infer_frequency(one);
		g_assert_cmpint(((TickerDividend *)g_ptr_array_index(one, 0))->frequency, ==,
			TICKER_DIVIDEND_FREQUENCY_UNKNOWN);
	}
}

/* ---------------------------------------------------------------------------
 * Merging
 * ------------------------------------------------------------------------- */

static void
test_merge(
	void
){
	g_autoptr(GPtrArray) primary = history();
	g_autoptr(GPtrArray) other = history();
	g_autoptr(GPtrArray) notes = g_ptr_array_new_with_free_func(g_free);
	TickerDividend *d;
	guint added;
	guint i;

	g_ptr_array_add(primary, dividend("2024-03-14", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, "yahoo"));
	g_ptr_array_add(primary, dividend("2024-06-14", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, "yahoo"));
	g_ptr_array_add(primary, dividend("2024-09-13", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_IRREGULAR, "yahoo"));

	/* the other: dates the primary lacks, a day's disagreement on an
	 * ex-date, a different amount, a payment the primary misses, a special
	 * on a regular's day (a different payment) */
	d = dividend("2024-03-15", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL);
	d->pay_day = day("2024-04-01");
	d->declared_day = day("2024-02-15");
	g_ptr_array_add(other, d);
	g_ptr_array_add(other, dividend("2024-06-14", "0.50", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(other, dividend("2024-09-13", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(other, dividend("2024-11-29", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(other, dividend("2024-06-14", "1.00", TICKER_DIVIDEND_KIND_SPECIAL, 0, NULL));
	/* far from every primary record */
	g_ptr_array_add(other, dividend("2024-03-20", "0.485", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));

	added = ticker_dividends_merge(primary, other, "fmp", notes);
	g_assert_cmpuint(added, ==, 3);
	g_assert_cmpuint(primary->len, ==, 6);

	/* the matched payment: the primary's ex-day, the other's dates, both names */
	d = g_ptr_array_index(primary, 0);
	g_assert_cmpint(d->ex_day, ==, day("2024-03-14"));
	g_assert_cmpint(d->pay_day, ==, day("2024-04-01"));
	g_assert_cmpint(d->declared_day, ==, day("2024-02-15"));
	g_assert_cmpstr(d->provider, ==, "yahoo+fmp");

	/* the disagreement: the primary's amount kept, noted */
	g_assert_cmpuint(notes->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(notes, 0), "2024-06-14"));
	g_assert_nonnull(strstr(g_ptr_array_index(notes, 0), "kept 0.485"));
	for (i = 0; i < primary->len; i++) {
		d = g_ptr_array_index(primary, i);
		if (d->ex_day == day("2024-06-14") && d->kind == TICKER_DIVIDEND_KIND_REGULAR)
			assert_decimal(&d->amount, "0.485");
		/* an irregular guess is replaced by the other's schedule */
		if (d->ex_day == day("2024-09-13"))
			g_assert_cmpint(d->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
		if (d->ex_day == day("2024-11-29"))
			g_assert_cmpstr(d->provider, ==, "fmp");
	}

	/* merging the same again adds nothing and names nobody twice */
	g_ptr_array_set_size(notes, 0);
	{
		g_autoptr(GPtrArray) again = history();

		g_ptr_array_add(again, dividend("2024-03-14", "0.485", 0, 0, NULL));
		g_assert_cmpuint(ticker_dividends_merge(primary, again, "fmp", notes), ==, 0);
		g_assert_cmpstr(((TickerDividend *)g_ptr_array_index(primary, 0))->provider, ==, "yahoo+fmp");
	}
}

/* ---------------------------------------------------------------------------
 * Statistics
 * ------------------------------------------------------------------------- */

static void
test_stats_growth(
	void
){
	/* 2015..2025: 1.00, then +10% a year; 2026 so far two quarters */
	static const gchar *amounts[] = { "0.25", "0.275", "0.3025", "0.33275", "0.366025", "0.4026275",
		"0.44289025", "0.487179275", "0.5358972025", "0.58948692275", "0.648435615025", NULL };
	g_autoptr(GPtrArray) list = quarterly(2015, amounts);
	g_autoptr(TickerDividendStats) stats = NULL;
	TickerDecimal price = dec("50");

	stats = ticker_dividend_stats_compute("TEST", list, day("2026-02-01"), &price, 2.0);
	g_assert_cmpuint(stats->payments, ==, 44);
	g_assert_cmpint(stats->frequency, ==, TICKER_DIVIDEND_FREQUENCY_QUARTERLY);
	/* growth of the year-end rate: 10% a year */
	g_assert_cmpfloat_with_epsilon(stats->growth_1y, 0.10, 1e-5);
	g_assert_cmpfloat_with_epsilon(stats->growth_5y, 0.10, 1e-5);
	/* ten years back is 2015, the first year: its rate counts */
	g_assert_cmpfloat_with_epsilon(stats->growth_10y, 0.10, 1e-5);
	/* twenty years back there is nothing */
	g_assert_true(isnan(stats->growth_20y));
	g_assert_cmpfloat_with_epsilon(ticker_dividend_stats_get_growth(stats, 3), 0.10, 1e-5);
	g_assert_true(isnan(ticker_dividend_stats_get_growth(stats, 7)));
	/* increases 2016..2025, each over the year before */
	g_assert_cmpuint(stats->years_of_increases, ==, 10);
	g_assert_cmpuint(stats->years_without_cut, ==, 10);
	g_assert_cmpint(stats->last_cut_year, ==, 0);
	/* TTM: the four 2025 payments with ex-days after 2025-02-01 (Mar..Dec),
	 * each held to six places (0.648436) */
	assert_decimal(&stats->ttm, "2.593744");
	/* forward: the last payment times four */
	assert_decimal(&stats->forward, "2.593744");
	g_assert_cmpfloat_with_epsilon(stats->yield, ticker_decimal_to_double(&stats->forward) / 50.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(stats->payout_ratio, ticker_decimal_to_double(&stats->ttm) / 2.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(stats->chowder, 100.0 * (stats->yield + stats->growth_5y), 1e-9);
	/* the next payment, projected: three months after 2025-12-15 */
	g_assert_false(stats->next_announced);
	g_assert_cmpint(stats->next_ex_day, ==, day("2026-03-15"));
	g_assert_cmpint(stats->next_pay_day, ==, day("2026-03-29"));
	g_assert_cmpint(stats->last_ex_day, ==, day("2025-12-15"));
}

static void
test_stats_cut_and_edges(
	void
){
	/* 2018..2025 with a cut in 2021 and a freeze in 2023 */
	static const gchar *amounts[] = { "0.50", "0.55", "0.60", "0.30", "0.33", "0.33", "0.36", "0.40", NULL };
	g_autoptr(GPtrArray) list = quarterly(2018, amounts);
	g_autoptr(TickerDividendStats) stats = NULL;
	g_autoptr(TickerDividendStats) none = NULL;
	g_autoptr(GPtrArray) empty = history();

	/* an announced payment after the reference day is the next one */
	{
		TickerDividend *next = dividend("2026-03-13", "0.42", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL);

		next->pay_day = day("2026-04-01");
		g_ptr_array_add(list, next);
	}
	stats = ticker_dividend_stats_compute("TEST", list, day("2026-01-10"), NULL, NAN);
	g_assert_cmpuint(stats->years_of_increases, ==, 2);      /* 2024, 2025 */
	g_assert_cmpuint(stats->years_without_cut, ==, 4);       /* 2022..2025 (the freeze is no cut) */
	g_assert_cmpint(stats->last_cut_year, ==, 2021);
	g_assert_cmpfloat(stats->growth_3y, <, 0.10);
	g_assert_true(stats->next_announced);
	g_assert_cmpint(stats->next_ex_day, ==, day("2026-03-13"));
	assert_decimal(&stats->next_amount, "0.42");
	/* no price, no EPS: unknown, not zero */
	g_assert_true(isnan(stats->yield));
	g_assert_true(isnan(stats->payout_ratio));
	g_assert_true(isnan(stats->chowder));

	/* a payer that stopped three years ago: nothing projected */
	g_clear_pointer(&stats, ticker_dividend_stats_unref);
	g_ptr_array_set_size(list, 8);
	stats = ticker_dividend_stats_compute("TEST", list, day("2030-06-01"), NULL, NAN);
	g_assert_cmpint(stats->next_ex_day, ==, TICKER_DAY_NONE);
	assert_decimal(&stats->ttm, "0");

	/* no history at all */
	none = ticker_dividend_stats_compute("NONE", empty, day("2026-01-10"), NULL, NAN);
	g_assert_cmpuint(none->payments, ==, 0);
	g_assert_cmpint(none->last_ex_day, ==, TICKER_DAY_NONE);
	g_assert_cmpint(none->frequency, ==, TICKER_DIVIDEND_FREQUENCY_UNKNOWN);
	g_assert_true(isnan(none->growth_1y));
}

/* an ex-date slipping into January is not a cut, nor the next year an increase */
static void
test_stats_year_boundary(
	void
){
	g_autoptr(GPtrArray) list = history();
	g_autoptr(TickerDividendStats) stats = NULL;
	static const gchar *days[] = {
		"2021-03-15", "2021-06-15", "2021-09-15", "2021-12-15",
		"2022-03-15", "2022-06-15", "2022-09-15",                 /* December's slips... */
		"2023-01-03", "2023-03-15", "2023-06-15", "2023-09-15", "2023-12-15",   /* ...into January */
		"2024-03-15", "2024-06-15", "2024-09-15", "2024-12-15",
		NULL
	};
	static const gchar *amounts[] = {
		"0.40", "0.40", "0.40", "0.40", "0.42", "0.42", "0.42", "0.42", "0.44", "0.44", "0.44", "0.44",
		"0.46", "0.46", "0.46", "0.46"
	};
	guint i;

	for (i = 0; days[i] != NULL; i++)
		g_ptr_array_add(list, dividend(days[i], amounts[i], TICKER_DIVIDEND_KIND_REGULAR,
			TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	stats = ticker_dividend_stats_compute("TEST", list, day("2025-02-01"), NULL, NAN);
	/* totals would read 1.60, 1.26 (a "cut"), 2.18, 1.84 (another); rates rise each year */
	g_assert_cmpint(stats->last_cut_year, ==, 0);
	g_assert_cmpuint(stats->years_of_increases, ==, 3);
	g_assert_cmpfloat_with_epsilon(stats->growth_3y, pow(0.46 / 0.40, 1.0 / 3) - 1, 1e-6);
}

static void
test_annual_totals(
	void
){
	g_autoptr(GPtrArray) list = history();
	g_autoptr(GArray) totals = NULL;
	gint first;

	g_ptr_array_add(list, dividend("2020-06-01", "1", 0, 0, NULL));
	g_ptr_array_add(list, dividend("2022-06-01", "2", 0, 0, NULL));
	g_ptr_array_add(list, dividend("2022-07-01", "5", TICKER_DIVIDEND_KIND_SPECIAL, 0, NULL));
	totals = ticker_dividends_annual_totals(list, &first);
	g_assert_cmpint(first, ==, 2020);
	g_assert_cmpuint(totals->len, ==, 3);
	g_assert_cmpfloat(g_array_index(totals, gdouble, 1), ==, 0.0);   /* a year without */
	g_assert_cmpfloat(g_array_index(totals, gdouble, 2), ==, 2.0);   /* specials left out */
	g_clear_pointer(&totals, g_array_unref);

	g_ptr_array_set_size(list, 0);
	totals = ticker_dividends_annual_totals(list, &first);
	g_assert_cmpuint(totals->len, ==, 0);
	g_assert_cmpint(first, ==, 0);
}

/* ---------------------------------------------------------------------------
 * Projection
 * ------------------------------------------------------------------------- */

static void
test_project(
	void
){
	static const gchar *amounts[] = { "0.20", "0.21", NULL };
	g_autoptr(GPtrArray) list = quarterly(2025, amounts);
	g_autoptr(GPtrArray) window = NULL;
	TickerDividend *d;

	/* known payments in the window, then the schedule carried on */
	window = ticker_dividends_project(list, day("2026-11-01"), day("2027-07-01"));
	g_assert_cmpuint(window->len, ==, 3);
	d = g_ptr_array_index(window, 0);
	g_assert_cmpint(d->ex_day, ==, day("2026-12-15"));
	g_assert_cmpstr(d->provider, ==, "test");
	d = g_ptr_array_index(window, 1);
	g_assert_cmpint(d->ex_day, ==, day("2027-03-15"));
	g_assert_cmpint(d->pay_day, ==, day("2027-03-29"));
	g_assert_cmpstr(d->provider, ==, "projected");
	assert_decimal(&d->adjusted_amount, "0.21");
	g_clear_pointer(&window, g_ptr_array_unref);

	/* a window long after the last payment: nothing is invented */
	window = ticker_dividends_project(list, day("2031-01-01"), day("2031-12-31"));
	g_assert_cmpuint(window->len, ==, 0);
	g_clear_pointer(&window, g_ptr_array_unref);

	/* an irregular payer is not projected */
	g_ptr_array_set_size(list, 0);
	g_ptr_array_add(list, dividend("2026-01-01", "1", 0, TICKER_DIVIDEND_FREQUENCY_IRREGULAR, NULL));
	window = ticker_dividends_project(list, day("2026-02-01"), day("2027-02-01"));
	g_assert_cmpuint(window->len, ==, 0);
}

/* the kind of the payment on @ex in @dividends */
static TickerDividendKind
kind_on(
	GPtrArray   *dividends,
	const gchar *ex
){
	guint i;

	for (i = 0; i < dividends->len; i++)
		if (((TickerDividend *)g_ptr_array_index(dividends, i))->ex_day == day(ex))
			return ((TickerDividend *)g_ptr_array_index(dividends, i))->kind;
	g_error("no payment on %s", ex);
	return TICKER_DIVIDEND_KIND_REGULAR;
}

/* spin-offs a provider calls regular dividends become special; real
 * changes of schedule and size stay regular */
static void
test_mark_specials(
	void
){
	g_autoptr(GPtrArray) altria = history();
	g_autoptr(GPtrArray) annual = history();
	g_autoptr(GPtrArray) first = history();
	g_autoptr(GPtrArray) lone = history();
	g_autoptr(GPtrArray) twice = history();
	g_autoptr(GPtrArray) zeros = history();
	g_autoptr(GPtrArray) cut = history();
	const gchar *ex[] = { "2006-06-13", "2006-09-13", "2006-12-22", "2007-03-13", "2007-04-02", "2007-06-13",
		"2007-09-12", "2007-12-21", "2008-03-17", "2008-03-31", "2008-06-11", "2008-09-11", NULL };
	const gchar *amount[] = { "0.80", "0.86", "0.86", "0.86", "21.909", "0.69",
		"0.75", "0.75", "0.75", "51.06", "0.29", "0.32", NULL };
	guint i;

	/* Altria: Kraft (2007) and Philip Morris International (2008) among
	 * quarterly payments of about $0.80; the 2008 cut to $0.29 stays regular */
	for (i = 0; ex[i] != NULL; i++)
		g_ptr_array_add(altria, dividend(ex[i], amount[i], TICKER_DIVIDEND_KIND_REGULAR,
			TICKER_DIVIDEND_FREQUENCY_QUARTERLY, "yahoo"));
	g_assert_cmpuint(ticker_dividends_mark_specials(altria), ==, 2);
	g_assert_cmpint(kind_on(altria, "2007-04-02"), ==, TICKER_DIVIDEND_KIND_SPECIAL);
	g_assert_cmpint(kind_on(altria, "2008-03-31"), ==, TICKER_DIVIDEND_KIND_SPECIAL);
	g_assert_cmpint(((TickerDividend *)g_ptr_array_index(altria, 4))->frequency, ==,
		TICKER_DIVIDEND_FREQUENCY_UNKNOWN);
	g_assert_cmpint(kind_on(altria, "2008-06-11"), ==, TICKER_DIVIDEND_KIND_REGULAR);
	g_assert_cmpint(kind_on(altria, "2007-03-13"), ==, TICKER_DIVIDEND_KIND_REGULAR);
	/* marking again finds nothing more */
	g_assert_cmpuint(ticker_dividends_mark_specials(altria), ==, 0);

	/* monthly $0.10, then annual $1.20: a change of schedule, not a special */
	for (i = 1; i <= 6; i++) {
		g_autofree gchar *when = g_strdup_printf("2020-%02u-15", i);

		g_ptr_array_add(annual, dividend(when, "0.10", TICKER_DIVIDEND_KIND_REGULAR,
			TICKER_DIVIDEND_FREQUENCY_MONTHLY, NULL));
	}
	g_ptr_array_add(annual, dividend("2021-06-15", "1.20", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_ANNUAL, NULL));
	g_ptr_array_add(annual, dividend("2022-06-15", "1.25", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_ANNUAL, NULL));
	g_assert_cmpuint(ticker_dividends_mark_specials(annual), ==, 0);

	/* an outlier first or last is judged against the one side it has */
	g_ptr_array_add(first, dividend("2019-03-15", "9.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(first, dividend("2019-06-15", "0.50", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(first, dividend("2019-09-15", "0.50", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(first, dividend("2019-12-15", "4.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_assert_cmpuint(ticker_dividends_mark_specials(first), ==, 2);
	g_assert_cmpint(kind_on(first, "2019-03-15"), ==, TICKER_DIVIDEND_KIND_SPECIAL);
	g_assert_cmpint(kind_on(first, "2019-12-15"), ==, TICKER_DIVIDEND_KIND_SPECIAL);

	/* a lone payment has nothing to compare with; an empty history is fine */
	g_ptr_array_add(lone, dividend("2019-03-15", "50.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_UNKNOWN, NULL));
	g_assert_cmpuint(ticker_dividends_mark_specials(lone), ==, 0);
	g_ptr_array_set_size(lone, 0);
	g_assert_cmpuint(ticker_dividends_mark_specials(lone), ==, 0);

	/* two outliers in a row are both found (each judged on the history as
	 * it came, the median of the rest outvoting the other) */
	for (i = 1; i <= 9; i++) {
		g_autofree gchar *when = g_strdup_printf("2018-%02u-15", i);

		g_ptr_array_add(twice, dividend(when, i == 5 || i == 6 ? "10.00" : "0.20", TICKER_DIVIDEND_KIND_REGULAR,
			TICKER_DIVIDEND_FREQUENCY_MONTHLY, NULL));
	}
	g_assert_cmpuint(ticker_dividends_mark_specials(twice), ==, 2);

	/* zero neighbours never make a payment special; specials already
	 * marked are not counted as neighbours */
	g_ptr_array_add(zeros, dividend("2018-03-15", "0", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(zeros, dividend("2018-06-15", "1.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(zeros, dividend("2018-09-15", "0", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_assert_cmpuint(ticker_dividends_mark_specials(zeros), ==, 0);

	/* a payment exactly five times its neighbours is not more than five */
	g_ptr_array_add(cut, dividend("2018-03-15", "1.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(cut, dividend("2018-06-15", "5.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_ptr_array_add(cut, dividend("2018-09-15", "1.00", TICKER_DIVIDEND_KIND_REGULAR,
		TICKER_DIVIDEND_FREQUENCY_QUARTERLY, NULL));
	g_assert_cmpuint(ticker_dividends_mark_specials(cut), ==, 0);
}

/* FFO and AFFO from their inputs, and what is missing */
static void
test_ffo_compute(
	void
){
	g_autoptr(TickerFfo) ffo = NULL;
	g_autoptr(TickerFfo) bare = NULL;
	g_autoptr(TickerFfo) loss = NULL;

	/* every input: NAREIT's FFO, then AFFO, per share and the ratios */
	ffo = ticker_ffo_new("O");
	ffo->net_income = 100.0;
	ffo->depreciation = 250.0;
	ffo->impairments = 10.0;
	ffo->gains = 20.0;
	ffo->capital_improvements = 15.0;
	ffo->straight_line_rent = 5.0;
	ffo->shares = 100.0;
	ffo->eps = 1.0;
	ffo->dividends_ttm = 3.0;
	ticker_ffo_compute(ffo);
	g_assert_cmpfloat_with_epsilon(ffo->ffo, 340.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->ffo_per_share, 3.4, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->affo, 320.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->affo_per_share, 3.2, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->eps_payout_ratio, 3.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->ffo_payout_ratio, 3.0 / 3.4, 1e-9);
	g_assert_cmpfloat_with_epsilon(ffo->affo_payout_ratio, 3.0 / 3.2, 1e-9);
	g_assert_cmpuint(g_strv_length(ffo->notes), ==, 0);

	/* computing again starts the notes afresh */
	ticker_ffo_compute(ffo);
	g_assert_cmpuint(g_strv_length(ffo->notes), ==, 0);

	/* impairments, gains and the AFFO adjustments unknown: counted as
	 * none, each noted; no shares: nothing per share, no ratios */
	bare = ticker_ffo_new("X");
	bare->net_income = 50.0;
	bare->depreciation = 50.0;
	bare->dividends_ttm = 1.0;
	ticker_ffo_compute(bare);
	g_assert_cmpfloat_with_epsilon(bare->ffo, 100.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(bare->affo, 100.0, 1e-9);
	g_assert_true(isnan(bare->ffo_per_share));
	g_assert_true(isnan(bare->ffo_payout_ratio));
	g_assert_true(isnan(bare->eps_payout_ratio));
	g_assert_cmpuint(g_strv_length(bare->notes), ==, 5);

	/* no depreciation: FFO unknown; a negative FFO: no ratio, a note */
	g_clear_pointer(&bare, ticker_ffo_unref);
	bare = ticker_ffo_new("Y");
	bare->net_income = 50.0;
	bare->eps = 0.5;
	bare->dividends_ttm = 1.0;
	ticker_ffo_compute(bare);
	g_assert_true(isnan(bare->ffo));
	g_assert_cmpfloat_with_epsilon(bare->eps_payout_ratio, 2.0, 1e-9);
	g_assert_cmpstr(bare->notes[0], ==, "no depreciation reported: FFO unknown");

	loss = ticker_ffo_new("Z");
	loss->net_income = -500.0;
	loss->depreciation = 100.0;
	loss->impairments = 0.0;
	loss->gains = 0.0;
	loss->capital_improvements = 0.0;
	loss->straight_line_rent = 0.0;
	loss->shares = 100.0;
	loss->eps = -5.0;
	loss->dividends_ttm = 1.0;
	ticker_ffo_compute(loss);
	g_assert_cmpfloat_with_epsilon(loss->ffo_per_share, -4.0, 1e-9);
	g_assert_true(isnan(loss->ffo_payout_ratio));
	g_assert_true(isnan(loss->eps_payout_ratio));
	g_assert_cmpstr(loss->notes[0], ==, "FFO is negative: the dividend is not covered by it");

	/* the boxed type copies by reference */
	{
		TickerFfo *copy = g_boxed_copy(TICKER_TYPE_FFO, ffo);

		g_assert_true(copy == ffo);
		g_boxed_free(TICKER_TYPE_FFO, copy);
	}
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/dividends/splits", test_splits);
	g_test_add_func("/dividends/frequency", test_frequency);
	g_test_add_func("/dividends/merge", test_merge);
	g_test_add_func("/dividends/stats/growth", test_stats_growth);
	g_test_add_func("/dividends/stats/cut-and-edges", test_stats_cut_and_edges);
	g_test_add_func("/dividends/stats/year-boundary", test_stats_year_boundary);
	g_test_add_func("/dividends/annual-totals", test_annual_totals);
	g_test_add_func("/dividends/project", test_project);
	g_test_add_func("/dividends/ffo", test_ffo_compute);
	g_test_add_func("/dividends/mark-specials", test_mark_specials);
	return g_test_run();
}
