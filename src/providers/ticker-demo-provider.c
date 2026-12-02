/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-demo-provider.c - a deterministic synthetic market.
 *
 * Each symbol of the universe below is generated on first use from a seed
 * derived from its symbol, and cached:
 *
 *   prices     a geometric random walk over weekdays from the symbol's start
 *              year to the anchor day, rescaled to end at its current price;
 *              closes before a split are restated to the pre-split share
 *   dividends  a schedule (monthly / quarterly, a fixed raise month) whose
 *              annual rate compounds back from today's rate, with the
 *              features real histories have: ET's 2020 cut, MAIN's and
 *              HTGC's specials, JEPI's variable payouts, money-market and
 *              T-bill payouts following interest-rate regimes, SCHD's 3:1
 *              split; the next payment is announced before its ex-day
 *   adj_close  closes adjusted for splits and dividends (total return)
 *   metrics    annual EPS, revenue and dividends per share
 *
 * Nothing here is real market data; every record says "demo".
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

/* special dividend patterns */
#define DEMO_SPECIAL_NONE        (0)
#define DEMO_SPECIAL_SEMIANNUAL  (1)   /* MAIN: June and December */
#define DEMO_SPECIAL_QUARTERLY   (2)   /* HTGC: a supplemental with each payment */

/* how the dividend amount is formed */
#define DEMO_PAYOUT_GROWTH       (0)   /* a rate compounding at dividend_growth */
#define DEMO_PAYOUT_VARIABLE     (1)   /* JEPI: noisy month to month */
#define DEMO_PAYOUT_RATES        (2)   /* money market / T-bills: follows rates */

typedef struct
{
	const gchar             *symbol;
	const gchar             *name;
	TickerInstrumentKind     kind;
	TickerFundKind           fund_kind;
	const gchar             *exchange;
	const gchar             *sector;
	const gchar             *industry;
	gint                     start_year;
	const gchar             *price_now;
	gdouble                  drift;
	gdouble                  volatility;
	TickerDividendFrequency  frequency;
	gint                     payout;
	gdouble                  dividend_now;      /* annual, per current share */
	gdouble                  dividend_growth;
	gint                     raise_month;
	gint                     special;
	gint                     cut_year;          /* dividends before Oct of it were higher */
	gdouble                  cut_factor;
	gdouble                  pe;
	gdouble                  beta;
	gdouble                  shares_billions;
	gdouble                  expense_ratio;
	gint                     split_year;
	gint                     split_month;
	gint                     split_mday;
	guint32                  split_numerator;
	guint32                  split_denominator;
} DemoSpec;

#define Q TICKER_DIVIDEND_FREQUENCY_QUARTERLY
#define M TICKER_DIVIDEND_FREQUENCY_MONTHLY
#define N TICKER_DIVIDEND_FREQUENCY_UNKNOWN
#define EQ TICKER_INSTRUMENT_KIND_EQUITY
#define FD TICKER_INSTRUMENT_KIND_FUND
#define CE TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT
#define IX TICKER_INSTRUMENT_KIND_INDEX
#define ETF TICKER_FUND_KIND_ETF
#define MF TICKER_FUND_KIND_MUTUAL_FUND

static const DemoSpec demo_universe[] = {
	/* dividend kings and aristocrats */
	{ "KO", "The Coca-Cola Company", EQ, ETF, "NYSE", "Consumer Defensive", "Beverages - Non-Alcoholic",
	  2006, "70.20", 0.07, 0.17, Q, DEMO_PAYOUT_GROWTH, 2.04, 0.045, 3, 0, 0, 0, 24.0, 0.60, 4.30, -1, 0, 0, 0, 0, 0 },
	{ "JNJ", "Johnson & Johnson", EQ, ETF, "NYSE", "Healthcare", "Drug Manufacturers - General",
	  2006, "158.40", 0.06, 0.17, Q, DEMO_PAYOUT_GROWTH, 5.20, 0.055, 4, 0, 0, 0, 16.0, 0.55, 2.40, -1, 0, 0, 0, 0, 0 },
	{ "PG", "The Procter & Gamble Company", EQ, ETF, "NYSE", "Consumer Defensive", "Household & Personal Products",
	  2006, "165.10", 0.07, 0.17, Q, DEMO_PAYOUT_GROWTH, 4.23, 0.050, 4, 0, 0, 0, 24.0, 0.45, 2.35, -1, 0, 0, 0, 0, 0 },
	{ "PEP", "PepsiCo, Inc.", EQ, ETF, "NASDAQ", "Consumer Defensive", "Beverages - Non-Alcoholic",
	  2006, "151.80", 0.07, 0.18, Q, DEMO_PAYOUT_GROWTH, 5.69, 0.070, 6, 0, 0, 0, 21.0, 0.55, 1.37, -1, 0, 0, 0, 0, 0 },
	{ "ABBV", "AbbVie Inc.", EQ, ETF, "NYSE", "Healthcare", "Drug Manufacturers - General",
	  2013, "189.50", 0.14, 0.26, Q, DEMO_PAYOUT_GROWTH, 6.56, 0.100, 2, 0, 0, 0, 19.0, 0.60, 1.77, -1, 0, 0, 0, 0, 0 },
	{ "LOW", "Lowe's Companies, Inc.", EQ, ETF, "NYSE", "Consumer Cyclical", "Home Improvement Retail",
	  2006, "251.00", 0.14, 0.30, Q, DEMO_PAYOUT_GROWTH, 4.80, 0.170, 6, 0, 0, 0, 20.0, 1.00, 0.56, -1, 0, 0, 0, 0, 0 },
	{ "TGT", "Target Corporation", EQ, ETF, "NYSE", "Consumer Defensive", "Discount Stores",
	  2006, "98.30", 0.06, 0.30, Q, DEMO_PAYOUT_GROWTH, 4.56, 0.090, 6, 0, 0, 0, 12.0, 1.10, 0.46, -1, 0, 0, 0, 0, 0 },
	{ "ITW", "Illinois Tool Works Inc.", EQ, ETF, "NYSE", "Industrials", "Specialty Industrial Machinery",
	  2006, "260.40", 0.11, 0.23, Q, DEMO_PAYOUT_GROWTH, 6.24, 0.100, 9, 0, 0, 0, 24.0, 1.05, 0.29, -1, 0, 0, 0, 0, 0 },

	/* REITs */
	{ "O", "Realty Income Corporation", EQ, ETF, "NYSE", "Real Estate", "REIT - Retail",
	  2006, "57.31", 0.05, 0.21, M, DEMO_PAYOUT_GROWTH, 3.234, 0.045, 1, 0, 0, 0, 52.0, 0.80, 0.89, -1, 0, 0, 0, 0, 0 },
	{ "VICI", "VICI Properties Inc.", EQ, ETF, "NYSE", "Real Estate", "REIT - Diversified",
	  2018, "32.40", 0.07, 0.22, Q, DEMO_PAYOUT_GROWTH, 1.80, 0.070, 9, 0, 0, 0, 12.0, 0.80, 1.06, -1, 0, 0, 0, 0, 0 },
	{ "STAG", "STAG Industrial, Inc.", EQ, ETF, "NYSE", "Real Estate", "REIT - Industrial",
	  2011, "36.90", 0.06, 0.25, M, DEMO_PAYOUT_GROWTH, 1.50, 0.015, 1, 0, 0, 0, 30.0, 1.00, 0.18, -1, 0, 0, 0, 0, 0 },

	/* MLPs */
	{ "EPD", "Enterprise Products Partners L.P.", EQ, ETF, "NYSE", "Energy", "Oil & Gas Midstream",
	  2006, "32.10", 0.07, 0.22, Q, DEMO_PAYOUT_GROWTH, 2.18, 0.035, 1, 0, 0, 0, 12.0, 0.90, 2.17, -1, 0, 0, 0, 0, 0 },
	{ "ET", "Energy Transfer LP", EQ, ETF, "NYSE", "Energy", "Oil & Gas Midstream",
	  2006, "17.60", 0.06, 0.38, Q, DEMO_PAYOUT_GROWTH, 1.32, 0.030, 1, 0, 2020, 2.0, 13.0, 1.30, 3.40, -1, 0, 0, 0, 0, 0 },

	/* BDCs */
	{ "MAIN", "Main Street Capital Corporation", EQ, ETF, "NYSE", "Financial Services", "Asset Management",
	  2008, "58.70", 0.12, 0.25, M, DEMO_PAYOUT_GROWTH, 3.12, 0.050, 1, DEMO_SPECIAL_SEMIANNUAL, 0, 0, 10.0, 1.00, 0.09, -1, 0, 0, 0, 0, 0 },
	{ "ARCC", "Ares Capital Corporation", EQ, ETF, "NASDAQ", "Financial Services", "Asset Management",
	  2006, "21.30", 0.06, 0.22, Q, DEMO_PAYOUT_GROWTH, 1.92, 0.020, 1, 0, 0, 0, 9.0, 0.95, 0.68, -1, 0, 0, 0, 0, 0 },
	{ "HTGC", "Hercules Capital, Inc.", EQ, ETF, "NYSE", "Financial Services", "Asset Management",
	  2006, "19.10", 0.07, 0.28, Q, DEMO_PAYOUT_GROWTH, 1.60, 0.040, 1, DEMO_SPECIAL_QUARTERLY, 0, 0, 9.0, 1.20, 0.17, -1, 0, 0, 0, 0, 0 },

	/* ETFs */
	{ "SCHD", "Schwab US Dividend Equity ETF", FD, ETF, "NYSE Arca", "Fund", "Large Value",
	  2011, "27.25", 0.09, 0.16, Q, DEMO_PAYOUT_GROWTH, 1.04, 0.110, 3, 0, 0, 0, 0, 0.80, 0, 0.0006, 2024, 10, 11, 3, 1 },
	{ "VYM", "Vanguard High Dividend Yield ETF", FD, ETF, "NYSE Arca", "Fund", "Large Value",
	  2007, "132.40", 0.07, 0.16, Q, DEMO_PAYOUT_GROWTH, 3.72, 0.060, 3, 0, 0, 0, 0, 0.85, 0, 0.0006, 0, 0, 0, 0, 0 },
	{ "VIG", "Vanguard Dividend Appreciation ETF", FD, ETF, "NYSE Arca", "Fund", "Large Blend",
	  2006, "203.50", 0.09, 0.15, Q, DEMO_PAYOUT_GROWTH, 3.44, 0.080, 3, 0, 0, 0, 0, 0.85, 0, 0.0005, 0, 0, 0, 0, 0 },
	{ "VOO", "Vanguard S&P 500 ETF", FD, ETF, "NYSE Arca", "Fund", "Large Blend",
	  2010, "620.80", 0.11, 0.17, Q, DEMO_PAYOUT_GROWTH, 7.10, 0.060, 3, 0, 0, 0, 0, 1.00, 0, 0.0003, 0, 0, 0, 0, 0 },
	{ "JEPI", "JPMorgan Equity Premium Income ETF", FD, ETF, "NYSE Arca", "Fund", "Derivative Income",
	  2020, "57.90", 0.04, 0.12, M, DEMO_PAYOUT_VARIABLE, 4.60, 0.0, 1, 0, 0, 0, 0, 0.60, 0, 0.0035, 0, 0, 0, 0, 0 },

	/* cash and cash equivalents */
	{ "SPAXX", "Fidelity Government Money Market Fund", CE, MF, "NASDAQ", "Cash", "Money Market",
	  2006, "1.00", 0.0, 0.0, M, DEMO_PAYOUT_RATES, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0.0042, 0, 0, 0, 0, 0 },
	{ "SGOV", "iShares 0-3 Month Treasury Bond ETF", FD, ETF, "NYSE Arca", "Cash", "Ultrashort Bond",
	  2020, "100.45", 0.0, 0.002, M, DEMO_PAYOUT_RATES, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0.0009, 0, 0, 0, 0, 0 },

	/* a benchmark */
	{ "^GSPC", "S&P 500", IX, ETF, "INDEX", "Index", "Benchmark",
	  2006, "6820.00", 0.09, 0.18, N, DEMO_PAYOUT_GROWTH, 0, 0, 1, 0, 0, 0, 0, 1.00, 0, -1, 0, 0, 0, 0, 0 }
};

#undef Q
#undef M
#undef N
#undef EQ
#undef FD
#undef CE
#undef IX
#undef ETF
#undef MF

typedef struct
{
	TickerProfile      *profile;
	TickerBarSeries    *bars;
	TickerQuote        *quote;
	GPtrArray          *dividends;
	GPtrArray          *splits;
	TickerFundamentals *fundamentals;
	GHashTable         *metrics;
} DemoData;

struct _TickerDemoProvider
{
	TickerLocalProvider parent_instance;

	TickerDay   anchor;
	GHashTable *cache;   /* SYMBOL -> DemoData */
};

G_DEFINE_FINAL_TYPE(TickerDemoProvider, ticker_demo_provider, TICKER_TYPE_LOCAL_PROVIDER)

static void
demo_data_free(
	gpointer data
){
	DemoData *demo;

	demo = data;
	ticker_profile_unref(demo->profile);
	g_clear_pointer(&demo->bars, ticker_bar_series_unref);
	g_clear_pointer(&demo->quote, ticker_quote_unref);
	g_ptr_array_unref(demo->dividends);
	g_ptr_array_unref(demo->splits);
	g_clear_pointer(&demo->fundamentals, ticker_fundamentals_unref);
	g_hash_table_unref(demo->metrics);
	g_free(demo);
}

/* ---------------------------------------------------------------------------
 * Calendar and numeric helpers
 * ------------------------------------------------------------------------- */

/* the weekday on or before @day */
static TickerDay
weekday_on_or_before(
	TickerDay day
){
	while (ticker_day_get_weekday(day) > 5)
		day--;
	return day;
}

/* the weekday on or after @day */
static TickerDay
weekday_on_or_after(
	TickerDay day
){
	while (ticker_day_get_weekday(day) > 5)
		day++;
	return day;
}

/* @n weekdays after @day */
static TickerDay
add_weekdays(
	TickerDay day,
	gint      n
){
	while (n > 0) {
		day++;
		if (ticker_day_get_weekday(day) <= 5)
			n--;
	}
	return day;
}

/* a standard normal draw (Box-Muller) from a seeded generator */
static gdouble
normal(
	GRand *rand
){
	gdouble u1;
	gdouble u2;

	u1 = g_rand_double(rand);
	u2 = g_rand_double(rand);
	if (u1 < 1e-300)
		u1 = 1e-300;
	return sqrt(-2.0 * log(u1)) * cos(2.0 * G_PI * u2);
}

/* @value rounded half-even to @places as a decimal (0 on failure) */
static TickerDecimal
to_decimal(
	gdouble value,
	guint   places
){
	TickerDecimal d;
	TickerDecimal rounded;

	if (!ticker_decimal_from_double(value, &d, NULL))
		d.units = 0;
	if (!ticker_decimal_round(&d, places, TICKER_ROUND_HALF_EVEN, &rounded, NULL))
		return d;
	return rounded;
}

/*
 * cash_yield:
 * A stylised short-term interest rate for a calendar year: what money
 * markets and T-bill funds paid, regime by regime.
 */
static gdouble
cash_yield(
	gint year
){
	static const struct {
		gint    year;
		gdouble rate;
	} regimes[] = {
		{ 2007, 0.048 }, { 2008, 0.020 }, { 2015, 0.0001 }, { 2016, 0.003 },
		{ 2017, 0.008 }, { 2018, 0.017 }, { 2019, 0.021 }, { 2020, 0.003 },
		{ 2021, 0.0001 }, { 2022, 0.015 }, { 2023, 0.049 }, { 2024, 0.050 },
		{ 2025, 0.043 }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(regimes); i++)
		if (year <= regimes[i].year)
			return regimes[i].rate;
	return 0.038;
}

/* ---------------------------------------------------------------------------
 * Generation
 * ------------------------------------------------------------------------- */

/*
 * split_day:
 * The first split-adjusted day of @spec's split, or TICKER_DAY_NONE.
 */
static TickerDay
split_day(
	const DemoSpec *spec
){
	if (spec->split_year == 0)
		return TICKER_DAY_NONE;
	return ticker_day_from_ymd(spec->split_year, spec->split_month, spec->split_mday);
}

/*
 * split_factor_on:
 * How many pre-split shares one current share was on @day: the factor a
 * current-basis price is multiplied by to give the price traded that day.
 */
static gdouble
split_factor_on(
	const DemoSpec *spec,
	TickerDay       day
){
	TickerDay split;

	split = split_day(spec);
	if (split == TICKER_DAY_NONE || day >= split)
		return 1.0;
	return (gdouble)spec->split_numerator / (gdouble)spec->split_denominator;
}

/*
 * generate_prices:
 * Current-basis closes for each weekday from the start year to @last.
 * Returns the days and closes as parallel arrays.
 */
static void
generate_prices(
	const DemoSpec *spec,
	GRand          *rand,
	TickerDay       last,
	GArray         *days,
	GArray         *closes
){
	gdouble price_now;
	gdouble x;
	gdouble step_drift;
	gdouble step_vol;
	gdouble final;
	TickerDay day;
	guint i;

	price_now = g_ascii_strtod(spec->price_now, NULL);
	step_drift = (spec->drift - spec->volatility * spec->volatility / 2.0) / 252.0;
	step_vol = spec->volatility / sqrt(252.0);

	/* a log-price walk; rescaled afterwards so it ends at price_now */
	x = 0.0;
	for (day = weekday_on_or_after(ticker_day_from_ymd(spec->start_year, 1, 2)); day <= last; day++) {
		if (ticker_day_get_weekday(day) > 5)
			continue;
		x += step_drift + step_vol * normal(rand);
		g_array_append_val(days, day);
		g_array_append_val(closes, x);
	}
	if (closes->len == 0)
		return;
	final = g_array_index(closes, gdouble, closes->len - 1);
	for (i = 0; i < closes->len; i++)
		g_array_index(closes, gdouble, i) = price_now * exp(g_array_index(closes, gdouble, i) - final);
}

/*
 * dividend_rate_on:
 * The annual regular dividend per current share in force on @day.
 */
static gdouble
dividend_rate_on(
	const DemoSpec *spec,
	TickerDay       day,
	TickerDay       anchor
){
	gint year;
	gint month;
	gint anchor_year;
	gint anchor_month;
	gint raises_back;
	gdouble rate;

	ticker_day_get_ymd(day, &year, &month, NULL);
	ticker_day_get_ymd(anchor, &anchor_year, &anchor_month, NULL);

	/* the number of raise months between @day and the anchor */
	raises_back = (anchor_year - year) +
		(anchor_month >= spec->raise_month ? 0 : -1) - (month >= spec->raise_month ? 0 : -1);
	if (raises_back < 0)
		raises_back = 0;
	rate = spec->dividend_now / pow(1.0 + spec->dividend_growth, raises_back);

	/* before a cut the payout was higher */
	if (spec->cut_year != 0 && day < ticker_day_from_ymd(spec->cut_year, 10, 1))
		rate *= spec->cut_factor;
	return rate;
}

/*
 * ex_days:
 * The ex-days of the regular schedule from @first to @last.
 */
static GArray *
ex_days(
	const DemoSpec *spec,
	TickerDay       first,
	TickerDay       last
){
	GArray *days;
	gint year;
	gint month;
	gint first_year;

	days = g_array_new(FALSE, FALSE, sizeof(TickerDay));
	ticker_day_get_ymd(first, &first_year, NULL, NULL);
	for (year = first_year; ; year++) {
		for (month = 1; month <= 12; month++) {
			TickerDay day;

			if (spec->frequency == TICKER_DIVIDEND_FREQUENCY_QUARTERLY &&
			    (month - spec->raise_month + 12) % 3 != 0)
				continue;
			if (spec->frequency == TICKER_DIVIDEND_FREQUENCY_MONTHLY)
				/* the last weekday of the month */
				day = weekday_on_or_before(ticker_day_add_months(ticker_day_from_ymd(year, month, 1), 1) - 1);
			else
				day = weekday_on_or_before(ticker_day_from_ymd(year, month, 15));
			if (day > last)
				return days;
			if (day >= first)
				g_array_append_val(days, day);
		}
	}
}

/*
 * make_dividend:
 * A dividend of @adjusted per current share on @ex, with its other days
 * laid out the way US issuers schedule them.
 */
static TickerDividend *
make_dividend(
	const DemoSpec     *spec,
	TickerDay           ex,
	gdouble             adjusted,
	TickerDividendKind  kind
){
	TickerDividend *dividend;
	TickerDecimal raw;
	gint year;
	gint month;

	raw = to_decimal(adjusted * split_factor_on(spec, ex), 4);
	dividend = ticker_dividend_new(spec->symbol, "USD", ex, &raw);
	dividend->adjusted_amount = to_decimal(adjusted, 6);
	dividend->kind = kind;
	dividend->frequency = kind == TICKER_DIVIDEND_KIND_REGULAR ?
		spec->frequency : TICKER_DIVIDEND_FREQUENCY_IRREGULAR;
	dividend->declared_day = weekday_on_or_before(ex - 28);
	/* T+1 settlement from 2024-05-28 makes the record day the ex-day */
	dividend->record_day = ex >= ticker_day_from_ymd(2024, 5, 28) ? ex : add_weekdays(ex, 1);
	if (spec->frequency == TICKER_DIVIDEND_FREQUENCY_MONTHLY) {
		ticker_day_get_ymd(ex, &year, &month, NULL);
		dividend->pay_day = weekday_on_or_after(ticker_day_add_months(ticker_day_from_ymd(year, month, 15), 1));
	} else {
		dividend->pay_day = weekday_on_or_after(ex + 14);
	}
	ticker_dividend_set_provider(dividend, "demo");
	return dividend;
}

/*
 * generate_dividends:
 * The regular schedule, specials, and one announced payment after the
 * anchor (declared on or before it), in ex-day order.
 */
static GPtrArray *
generate_dividends(
	const DemoSpec *spec,
	GRand          *rand,
	TickerDay       first,
	TickerDay       anchor,
	GArray         *days,
	GArray         *closes
){
	g_autoptr(GArray) schedule = NULL;
	GPtrArray *dividends;
	guint per_year;
	guint i;

	dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	per_year = ticker_dividend_frequency_per_year(spec->frequency);
	if (per_year == 0)
		return dividends;

	schedule = ex_days(spec, first, anchor + 45);
	for (i = 0; i < schedule->len; i++) {
		TickerDay ex;
		gdouble amount;
		gint year;
		gint month;

		ex = g_array_index(schedule, TickerDay, i);
		/* a future payment exists only once it has been declared */
		if (ex > anchor && weekday_on_or_before(ex - 28) > anchor)
			break;
		ticker_day_get_ymd(ex, &year, &month, NULL);

		switch (spec->payout) {
		case DEMO_PAYOUT_VARIABLE:
			amount = spec->dividend_now / per_year * (1.0 + 0.12 * normal(rand));
			break;
		case DEMO_PAYOUT_RATES: {
			gdouble price;
			guint index;

			/* the fund's price that month times the month's rate */
			index = 0;
			while (index + 1 < days->len && g_array_index(days, TickerDay, index + 1) <= ex)
				index++;
			price = closes->len > 0 ? g_array_index(closes, gdouble, index) : 1.0;
			amount = price * cash_yield(year) / per_year;
			break;
		}
		default:
			amount = dividend_rate_on(spec, ex, anchor) / per_year;
			break;
		}
		if (amount <= 0.0)
			continue;
		g_ptr_array_add(dividends, make_dividend(spec, ex, amount, TICKER_DIVIDEND_KIND_REGULAR));

		/* specials ride along with some regular payments */
		if (spec->special == DEMO_SPECIAL_SEMIANNUAL && (month == 6 || month == 12) &&
		    year >= 2010 && (year < 2020 || year > 2021))
			g_ptr_array_add(dividends, make_dividend(spec, ex, 0.30, TICKER_DIVIDEND_KIND_SPECIAL));
		if (spec->special == DEMO_SPECIAL_QUARTERLY && year >= 2022)
			g_ptr_array_add(dividends, make_dividend(spec, ex, 0.08, TICKER_DIVIDEND_KIND_SPECIAL));
	}
	g_ptr_array_sort_values(dividends, (GCompareFunc)ticker_dividend_compare);
	return dividends;
}

/*
 * build_bars:
 * Bars from the current-basis closes: traded prices restated to the
 * pre-split share before a split, adj_close adjusted for splits and
 * dividends (walking back from today, each ex-day scales earlier closes
 * by 1 - dividend / previous close).
 */
static TickerBarSeries *
build_bars(
	const DemoSpec *spec,
	GRand          *rand,
	GArray         *days,
	GArray         *closes,
	GPtrArray      *dividends
){
	g_autoptr(GHashTable) paid = NULL;
	g_autofree gdouble *factors = NULL;
	TickerBarSeries *series;
	gdouble factor;
	gdouble base_volume;
	guint i;

	/* the adjusted cash paid per ex-day */
	paid = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *dividend;
		gdouble *total;

		dividend = g_ptr_array_index(dividends, i);
		total = g_hash_table_lookup(paid, GINT_TO_POINTER(dividend->ex_day));
		if (total == NULL) {
			total = g_new0(gdouble, 1);
			g_hash_table_insert(paid, GINT_TO_POINTER(dividend->ex_day), total);
		}
		*total += ticker_decimal_to_double(&dividend->adjusted_amount);
	}

	factors = g_new(gdouble, days->len + 1);
	factor = 1.0;
	for (i = days->len; i > 0; i--) {
		gdouble *cash;

		factors[i - 1] = factor;
		cash = g_hash_table_lookup(paid, GINT_TO_POINTER(g_array_index(days, TickerDay, i - 1)));
		if (cash != NULL && i >= 2)
			factor *= 1.0 - *cash / g_array_index(closes, gdouble, i - 2);
	}

	series = ticker_bar_series_new(spec->symbol, "USD", TICKER_BAR_INTERVAL_DAY);
	ticker_bar_series_set_provider(series, "demo");
	base_volume = spec->shares_billions > 0 ? spec->shares_billions * 4e6 : 3e6;
	for (i = 0; i < days->len; i++) {
		TickerBar bar;
		gdouble close;
		gdouble open;
		gdouble wiggle;
		gdouble split;

		memset(&bar, 0, sizeof bar);
		split = split_factor_on(spec, g_array_index(days, TickerDay, i));
		close = g_array_index(closes, gdouble, i);
		open = i > 0 ? g_array_index(closes, gdouble, i - 1) : close;
		wiggle = fabs(normal(rand)) * spec->volatility / sqrt(252.0) * 0.6;

		bar.day = g_array_index(days, TickerDay, i);
		bar.open = to_decimal(open * split, 2);
		bar.close = to_decimal(close * split, 2);
		bar.high = to_decimal(MAX(open, close) * (1.0 + wiggle) * split, 2);
		bar.low = to_decimal(MIN(open, close) * (1.0 - wiggle) * split, 2);
		bar.adj_close = to_decimal(close * factors[i], 4);
		bar.volume = (gint64)(base_volume * exp(0.35 * normal(rand)));
		ticker_bar_series_add(series, &bar);
	}
	return series;
}

/*
 * add_metric:
 * Appends an annual FY point to the series named @name.
 */
static void
add_metric(
	DemoData    *demo,
	const gchar *name,
	const gchar *unit,
	gint         year,
	gdouble      value
){
	TickerMetricSeries *series;
	TickerMetricPoint point;

	series = g_hash_table_lookup(demo->metrics, name);
	if (series == NULL) {
		series = ticker_metric_series_new(demo->profile->symbol, name, unit);
		ticker_metric_series_set_provider(series, "demo");
		g_hash_table_insert(demo->metrics, g_strdup(name), series);
	}
	memset(&point, 0, sizeof point);
	point.period_end = ticker_day_from_ymd(year, 12, 31);
	point.fiscal_year = year;
	g_strlcpy(point.fiscal_period, "FY", sizeof point.fiscal_period);
	point.value = value;
	point.filed = weekday_on_or_after(ticker_day_from_ymd(year + 1, 2, 20));
	ticker_metric_series_add(series, &point);
}

/* how much of a REIT's net income its depreciation adds back: a triple-net
 * landlord owning its buildings (O) much, one leasing land under financing
 * leases (VICI) almost nothing */
static gdouble
reit_depreciation_factor(
	const gchar *symbol
){
	static const struct {
		const gchar *symbol;
		gdouble      factor;
	} factors[] = {
		{ "O", 2.6 },
		{ "VICI", 0.05 },
		{ "STAG", 0.95 },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(factors); i++)
		if (strcmp(factors[i].symbol, symbol) == 0)
			return factors[i].factor;
	return 1.0;
}

/* a REIT's inputs to FFO and AFFO for @year (see ticker-ffo.c), from that
 * year's EPS: net income to common, depreciation, impairments, gains on
 * sales, diluted shares, capital improvements and straight-line rent */
static void
add_reit_metrics(
	DemoData       *demo,
	const DemoSpec *spec,
	gint            year,
	gdouble         eps
){
	gdouble shares;
	gdouble net_income;
	gdouble depreciation;
	gdouble ffo;

	shares = spec->shares_billions * 1e9;
	net_income = eps * shares;
	depreciation = net_income * reit_depreciation_factor(spec->symbol);
	ffo = net_income + depreciation + net_income * 0.10 - net_income * 0.05;
	add_metric(demo, "net_income_common", "USD", year, net_income);
	add_metric(demo, "depreciation_amortization", "USD", year, depreciation);
	add_metric(demo, "real_estate_impairment", "USD", year, net_income * 0.10);
	add_metric(demo, "gain_on_real_estate_sales", "USD", year, net_income * 0.05);
	add_metric(demo, "diluted_shares", "shares", year, shares);
	add_metric(demo, "capital_improvements", "USD", year, ffo * 0.03);
	add_metric(demo, "straight_line_rent", "USD", year, ffo * 0.04);
}

/*
 * generate:
 * Everything for one symbol of the universe.
 */
static DemoData *
generate(
	const DemoSpec *spec,
	TickerDay       anchor
){
	g_autoptr(GArray) days = NULL;
	g_autoptr(GArray) closes = NULL;
	DemoData *demo;
	GRand *rand;
	TickerDay last;
	TickerDay first;
	gdouble price;
	gdouble high;
	gdouble low;
	gdouble forward;
	gdouble eps;
	gint anchor_year;
	gint year;
	guint n;
	guint i;

	rand = g_rand_new_with_seed(g_str_hash(spec->symbol) ^ 0x5eedU);
	demo = g_new0(DemoData, 1);
	demo->metrics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)ticker_metric_series_unref);

	/* profile */
	demo->profile = ticker_profile_new(spec->symbol, spec->kind);
	demo->profile->fund_kind = spec->fund_kind;
	ticker_profile_set_string(demo->profile, "name", spec->name);
	ticker_profile_set_string(demo->profile, "exchange", spec->exchange);
	ticker_profile_set_string(demo->profile, "sector", spec->sector);
	ticker_profile_set_string(demo->profile, "industry", spec->industry);
	ticker_profile_set_string(demo->profile, "country", "US");
	ticker_profile_set_string(demo->profile, "description",
		"Synthetic demo data generated by libreticker; not real market data.");
	ticker_profile_set_string(demo->profile, "provider", "demo");

	/* prices, dividends, bars */
	days = g_array_new(FALSE, FALSE, sizeof(TickerDay));
	closes = g_array_new(FALSE, FALSE, sizeof(gdouble));
	last = weekday_on_or_before(anchor);
	generate_prices(spec, rand, last, days, closes);
	first = days->len > 0 ? g_array_index(days, TickerDay, 0) : last;
	demo->dividends = generate_dividends(spec, rand, first, anchor, days, closes);
	demo->bars = build_bars(spec, rand, days, closes, demo->dividends);

	demo->splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	if (split_day(spec) != TICKER_DAY_NONE && split_day(spec) <= anchor) {
		TickerSplit *split;

		split = ticker_split_new(spec->symbol, split_day(spec), spec->split_numerator,
			spec->split_denominator);
		ticker_split_set_provider(split, "demo");
		g_ptr_array_add(demo->splits, split);
	}

	/* the quote is the last bar */
	n = ticker_bar_series_get_n_bars(demo->bars);
	if (n > 0) {
		const TickerBar *bar;

		bar = ticker_bar_series_get_bar(demo->bars, n - 1);
		demo->quote = ticker_quote_new(spec->symbol, "USD", &bar->close);
		demo->quote->open = bar->open;
		demo->quote->high = bar->high;
		demo->quote->low = bar->low;
		demo->quote->has_range = TRUE;
		demo->quote->volume = bar->volume;
		demo->quote->market_time = ticker_day_to_unix_usec(bar->day) + G_GINT64_CONSTANT(75600000000);
		if (n > 1) {
			demo->quote->previous_close = ticker_bar_series_get_bar(demo->bars, n - 2)->close;
			demo->quote->has_previous_close = TRUE;
		}
		ticker_quote_set_provider(demo->quote, "demo");
	}

	/* fundamentals */
	price = days->len > 0 ? g_array_index(closes, gdouble, days->len - 1) : 0.0;
	high = price;
	low = price;
	for (i = days->len; i > 0 && g_array_index(days, TickerDay, i - 1) > last - 365; i--) {
		high = MAX(high, g_array_index(closes, gdouble, i - 1));
		low = MIN(low, g_array_index(closes, gdouble, i - 1));
	}
	forward = 0.0;
	for (i = demo->dividends->len; i > 0; i--) {
		TickerDividend *dividend;

		dividend = g_ptr_array_index(demo->dividends, i - 1);
		if (dividend->ex_day <= last - 365)
			break;
		if (dividend->kind == TICKER_DIVIDEND_KIND_REGULAR && dividend->ex_day <= last)
			forward += ticker_decimal_to_double(&dividend->adjusted_amount);
	}
	demo->fundamentals = ticker_fundamentals_new(spec->symbol);
	demo->fundamentals->as_of = last;
	ticker_fundamentals_set_provider(demo->fundamentals, "demo");
	ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_HIGH_52W, high);
	ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_LOW_52W, low);
	if (spec->beta > 0)
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_BETA, spec->beta);
	if (forward > 0 && price > 0) {
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_DIVIDEND_RATE, forward);
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_DIVIDEND_YIELD, forward / price);
	}
	if (spec->expense_ratio >= 0)
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_EXPENSE_RATIO, spec->expense_ratio);
	eps = spec->pe > 0 && price > 0 ? price / spec->pe : 0.0;
	if (eps > 0) {
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_EPS_TTM, eps);
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_PE_TTM, spec->pe);
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_FORWARD_EPS, eps * 1.06);
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_FORWARD_PE, spec->pe / 1.06);
		if (forward > 0)
			ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_PAYOUT_RATIO, forward / eps);
	}
	if (spec->shares_billions > 0) {
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_SHARES_OUTSTANDING,
			spec->shares_billions * 1e9);
		ticker_fundamentals_set(demo->fundamentals, TICKER_METRIC_MARKET_CAP,
			spec->shares_billions * 1e9 * price);
	}

	/* annual metric histories: EPS and revenue walk back from today's,
	 * dividends per share are the year's regular payments */
	ticker_day_get_ymd(last, &anchor_year, NULL, NULL);
	for (year = spec->start_year; year < anchor_year; year++) {
		gdouble paid;

		if (eps > 0) {
			gdouble past;

			past = eps / pow(1.0 + spec->drift * 0.8, anchor_year - year) *
				(1.0 + 0.07 * normal(rand));
			add_metric(demo, "eps_diluted", "USD/shares", year, past);
			add_metric(demo, "revenue", "USD", year,
				past * spec->shares_billions * 1e9 * (6.0 + 0.3 * normal(rand)));
			if (g_strcmp0(spec->sector, "Real Estate") == 0)
				add_reit_metrics(demo, spec, year, past);
		}
		paid = 0.0;
		for (i = 0; i < demo->dividends->len; i++) {
			TickerDividend *dividend;
			gint ex_year;

			dividend = g_ptr_array_index(demo->dividends, i);
			ticker_day_get_ymd(dividend->ex_day, &ex_year, NULL, NULL);
			if (ex_year == year && dividend->kind == TICKER_DIVIDEND_KIND_REGULAR)
				paid += ticker_decimal_to_double(&dividend->adjusted_amount);
		}
		if (paid > 0)
			add_metric(demo, "dividends_per_share", "USD/shares", year, paid);
	}

	g_rand_free(rand);
	return demo;
}

/* ---------------------------------------------------------------------------
 * Lookups
 * ------------------------------------------------------------------------- */

static const DemoSpec *
find_spec(
	const gchar *symbol
){
	guint i;

	for (i = 0; i < G_N_ELEMENTS(demo_universe); i++)
		if (g_strcmp0(demo_universe[i].symbol, symbol) == 0)
			return &demo_universe[i];
	return NULL;
}

/*
 * lookup_data:
 * The generated data of @symbol, generating it on first use.
 */
static DemoData *
lookup_data(
	TickerDemoProvider  *self,
	const gchar         *symbol,
	GError             **error
){
	g_autofree gchar *normal_symbol = NULL;
	const DemoSpec *spec;
	DemoData *demo;

	normal_symbol = ticker_symbol_normalize(symbol);
	demo = g_hash_table_lookup(self->cache, normal_symbol);
	if (demo != NULL)
		return demo;
	spec = find_spec(normal_symbol);
	if (spec == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"'%s' is not in the demo universe", normal_symbol);
		return NULL;
	}
	demo = generate(spec, self->anchor);
	g_hash_table_insert(self->cache, g_strdup(spec->symbol), demo);
	return demo;
}

static gboolean
in_range(
	TickerDay day,
	TickerDay from,
	TickerDay to
){
	return (from == TICKER_DAY_NONE || day >= from) && (to == TICKER_DAY_NONE || day <= to);
}

static TickerQuote *
demo_lookup_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	if (demo->quote == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "'%s' has no prices yet", symbol);
		return NULL;
	}
	return ticker_quote_ref(demo->quote);
}

static TickerBarSeries *
demo_lookup_history(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	TickerBarSeries *series;
	DemoData *demo;
	guint i;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	series = ticker_bar_series_new(demo->bars->symbol, demo->bars->currency, TICKER_BAR_INTERVAL_DAY);
	ticker_bar_series_set_provider(series, "demo");
	for (i = 0; i < ticker_bar_series_get_n_bars(demo->bars); i++) {
		const TickerBar *bar;

		bar = ticker_bar_series_get_bar(demo->bars, i);
		if (in_range(bar->day, from, to))
			ticker_bar_series_add(series, bar);
	}
	return series;
}

/* the members of @all within [from, to] by @day_of */
static GPtrArray *
filter_by_day(
	GPtrArray      *all,
	TickerDay       from,
	TickerDay       to,
	gboolean        dividends,
	GDestroyNotify  free_func,
	GBoxedCopyFunc  ref_func
){
	GPtrArray *result;
	guint i;

	result = g_ptr_array_new_with_free_func(free_func);
	for (i = 0; i < all->len; i++) {
		TickerDay day;

		day = dividends ? ((TickerDividend *)g_ptr_array_index(all, i))->ex_day :
			((TickerSplit *)g_ptr_array_index(all, i))->day;
		if (in_range(day, from, to))
			g_ptr_array_add(result, ref_func(g_ptr_array_index(all, i)));
	}
	return result;
}

static GPtrArray *
demo_lookup_dividends(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	return filter_by_day(demo->dividends, from, to, TRUE,
		(GDestroyNotify)ticker_dividend_unref, (GBoxedCopyFunc)ticker_dividend_ref);
}

static GPtrArray *
demo_lookup_splits(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	return filter_by_day(demo->splits, from, to, FALSE,
		(GDestroyNotify)ticker_split_unref, (GBoxedCopyFunc)ticker_split_ref);
}

static TickerFundamentals *
demo_lookup_fundamentals(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	return ticker_fundamentals_ref(demo->fundamentals);
}

static TickerMetricSeries *
demo_lookup_metric(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	const gchar          *metric,
	GError              **error
){
	TickerMetricSeries *series;
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	series = g_hash_table_lookup(demo->metrics, metric);
	if (series == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"the demo has no '%s' history for '%s'", metric, symbol);
		return NULL;
	}
	return ticker_metric_series_ref(series);
}

static TickerProfile *
demo_lookup_profile(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	DemoData *demo;

	demo = lookup_data(TICKER_DEMO_PROVIDER(provider), symbol, error);
	if (demo == NULL)
		return NULL;
	return ticker_profile_ref(demo->profile);
}

/*
 * demo_search:
 * Matches the static universe without generating anything: an exact
 * symbol scores 1, a symbol prefix 0.8, a name containing the query 0.5.
 */
static GPtrArray *
demo_search(
	TickerLocalProvider  *provider,
	const gchar          *query,
	guint                 limit,
	GError              **error
){
	g_autofree gchar *needle = NULL;
	g_autofree gchar *upper = NULL;
	GPtrArray *hits;
	guint i;

	(void)provider;
	(void)error;
	needle = g_utf8_casefold(query, -1);
	upper = ticker_symbol_normalize(query);
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	for (i = 0; i < G_N_ELEMENTS(demo_universe); i++) {
		g_autofree gchar *folded = NULL;
		const DemoSpec *spec;
		TickerSearchHit *hit;
		gdouble score;

		spec = &demo_universe[i];
		folded = g_utf8_casefold(spec->name, -1);
		if (strcmp(spec->symbol, upper) == 0)
			score = 1.0;
		else if (*upper != '\0' && g_str_has_prefix(spec->symbol, upper))
			score = 0.8;
		else if (*needle != '\0' && strstr(folded, needle) != NULL)
			score = 0.5;
		else
			continue;
		hit = ticker_search_hit_new(spec->symbol, spec->name, spec->kind, score);
		hit->exchange = g_strdup(spec->exchange);
		hit->provider = g_strdup("demo");
		g_ptr_array_add(hits, hit);
	}
	/* stable: score, then the universe's order */
	for (i = 1; i < hits->len; i++) {
		guint j;

		for (j = i; j > 0 &&
		     ((TickerSearchHit *)g_ptr_array_index(hits, j))->score >
		     ((TickerSearchHit *)g_ptr_array_index(hits, j - 1))->score; j--) {
			gpointer swap;

			swap = hits->pdata[j];
			hits->pdata[j] = hits->pdata[j - 1];
			hits->pdata[j - 1] = swap;
		}
	}
	if (limit > 0 && hits->len > limit)
		g_ptr_array_set_size(hits, limit);
	return hits;
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_demo_provider_finalize(
	GObject *object
){
	g_hash_table_unref(TICKER_DEMO_PROVIDER(object)->cache);

	G_OBJECT_CLASS(ticker_demo_provider_parent_class)->finalize(object);
}

/* every number the demo serves is made up */
static gboolean
demo_is_synthetic(
	TickerLocalProvider *self
){
	(void)self;
	return TRUE;
}

static void
ticker_demo_provider_class_init(
	TickerDemoProviderClass *klass
){
	TickerLocalProviderClass *local_class;

	G_OBJECT_CLASS(klass)->finalize = ticker_demo_provider_finalize;

	local_class = TICKER_LOCAL_PROVIDER_CLASS(klass);
	local_class->lookup_quote = demo_lookup_quote;
	local_class->lookup_history = demo_lookup_history;
	local_class->lookup_dividends = demo_lookup_dividends;
	local_class->lookup_splits = demo_lookup_splits;
	local_class->lookup_fundamentals = demo_lookup_fundamentals;
	local_class->lookup_metric = demo_lookup_metric;
	local_class->lookup_profile = demo_lookup_profile;
	local_class->search = demo_search;
	local_class->is_synthetic = demo_is_synthetic;
}

static void
ticker_demo_provider_init(
	TickerDemoProvider *self
){
	self->cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, demo_data_free);
}

/**
 * ticker_demo_provider_new:
 * @anchor: the day the synthetic market ends ("today"), or
 *   %TICKER_DAY_NONE for the real today
 *
 * A provider named "demo" serving the synthetic universe. A fixed @anchor
 * gives byte-identical data on every run.
 *
 * Returns: (transfer full): the provider
 */
TickerDemoProvider *
ticker_demo_provider_new(
	TickerDay anchor
){
	TickerDemoProvider *self;

	self = g_object_new(TICKER_TYPE_DEMO_PROVIDER, "name", "demo",
		"label", "Demo (synthetic data)", NULL);
	self->anchor = ticker_day_is_valid(anchor) ? anchor : ticker_day_today();
	return self;
}

/**
 * ticker_demo_provider_get_anchor:
 * @self: a demo provider
 *
 * Returns: the day its market ends
 */
TickerDay
ticker_demo_provider_get_anchor(
	TickerDemoProvider *self
){
	g_return_val_if_fail(TICKER_IS_DEMO_PROVIDER(self), TICKER_DAY_NONE);

	return self->anchor;
}

/**
 * ticker_demo_provider_list_symbols:
 * @self: a demo provider
 *
 * Returns: (transfer full): every symbol of the demo universe
 */
GStrv
ticker_demo_provider_list_symbols(
	TickerDemoProvider *self
){
	GStrvBuilder *builder;
	GStrv symbols;
	guint i;

	g_return_val_if_fail(TICKER_IS_DEMO_PROVIDER(self), NULL);

	builder = g_strv_builder_new();
	for (i = 0; i < G_N_ELEMENTS(demo_universe); i++)
		g_strv_builder_add(builder, demo_universe[i].symbol);
	symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return symbols;
}
