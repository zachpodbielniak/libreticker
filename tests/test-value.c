/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-value.c - TickerDecimal, TickerMoney and TickerDay, with the edge
 * cases that matter for money: range limits, rounding ties, brokerage
 * number formats, currency mismatch and calendar boundaries.
 */

#include <math.h>

#include <ticker.h>

/* parse @text and compare its canonical string */
static void
assert_parses(
	const gchar *text,
	const gchar *expected
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *canonical = NULL;
	TickerDecimal d;

	if (!ticker_decimal_parse(text, &d, &error))
		g_error("'%s' failed to parse: %s", text, error->message);
	canonical = ticker_decimal_to_string(&d);
	g_assert_cmpstr(canonical, ==, expected);
}

/* parse @text and expect error @code */
static void
assert_rejects(
	const gchar *text,
	gint         code
){
	g_autoptr(GError) error = NULL;
	TickerDecimal d;

	d.units = 42;
	g_assert_false(ticker_decimal_parse(text, &d, &error));
	g_assert_error(error, TICKER_ERROR, code);
	g_assert_cmpint(d.units, ==, 42);
}

static void
test_decimal_parse(
	void
){
	assert_parses("0", "0");
	assert_parses("12.5", "12.5");
	assert_parses("  -3.250000 ", "-3.25");
	assert_parses("+7", "7");
	assert_parses("1,234,567.89", "1234567.89");
	assert_parses("$1,234.50", "1234.5");
	assert_parses("-$12.00", "-12");
	assert_parses("$-12.00", "-12");
	assert_parses("(1,234.50)", "-1234.5");
	assert_parses("($0.07)", "-0.07");
	assert_parses("$-0.00", "0");
	assert_parses("1e3", "1000");
	assert_parses("1.5E-2", "0.015");
	assert_parses(".5", "0.5");
	assert_parses("5.", "5");
	assert_parses("000123.4500", "123.45");
	assert_parses("0.000001", "0.000001");
	/* more than six places round half-even */
	assert_parses("0.0000005", "0");
	assert_parses("0.0000015", "0.000002");
	assert_parses("0.00000050001", "0.000001");
	assert_parses("-0.0000025", "-0.000002");
	assert_parses("1e-40", "0");
	/* the extremes of the range */
	assert_parses("9223372036854.775807", "9223372036854.775807");
	assert_parses("-9223372036854.775808", "-9223372036854.775808");

	assert_rejects("", TICKER_ERROR_PARSE);
	assert_rejects("   ", TICKER_ERROR_PARSE);
	assert_rejects("-", TICKER_ERROR_PARSE);
	assert_rejects("$", TICKER_ERROR_PARSE);
	assert_rejects("N/A", TICKER_ERROR_PARSE);
	assert_rejects("--5", TICKER_ERROR_PARSE);
	assert_rejects("1.2.3", TICKER_ERROR_PARSE);
	assert_rejects("12abc", TICKER_ERROR_PARSE);
	assert_rejects("1e", TICKER_ERROR_PARSE);
	assert_rejects(",5", TICKER_ERROR_PARSE);
	assert_rejects("1.5,0", TICKER_ERROR_PARSE);
	assert_rejects(NULL, TICKER_ERROR_PARSE);
	assert_rejects("9223372036854.775808", TICKER_ERROR_OVERFLOW);
	assert_rejects("1e20", TICKER_ERROR_OVERFLOW);
	assert_rejects("123456789012345678901234567890123456789", TICKER_ERROR_OVERFLOW);
}

static void
test_decimal_arithmetic(
	void
){
	g_autoptr(GError) error = NULL;
	TickerDecimal a;
	TickerDecimal b;
	TickerDecimal r;
	TickerDecimal max = TICKER_DECIMAL_INIT(G_MAXINT64);
	TickerDecimal min = TICKER_DECIMAL_INIT(G_MININT64);
	TickerDecimal one = TICKER_DECIMAL_INIT(1000000);
	TickerDecimal zero = TICKER_DECIMAL_INIT(0);
	TickerDecimal tiny = TICKER_DECIMAL_INIT(1);

	g_assert_true(ticker_decimal_parse("0.1", &a, NULL));
	g_assert_true(ticker_decimal_parse("0.2", &b, NULL));
	g_assert_true(ticker_decimal_add(&a, &b, &r, NULL));
	g_assert_cmpint(r.units, ==, 300000);   /* no 0.30000000000000004 */

	/* price x fractional quantity */
	g_assert_true(ticker_decimal_parse("123.456789", &a, NULL));
	g_assert_true(ticker_decimal_parse("10.5", &b, NULL));
	g_assert_true(ticker_decimal_mul(&a, &b, &r, NULL));
	g_assert_cmpint(r.units, ==, 1296296284);  /* 1296.2962845 is a tie: half-even keeps 4 */

	/* division and rounding */
	g_assert_true(ticker_decimal_div(&one, &(TickerDecimal){ 3000000 }, &r, NULL));
	g_assert_cmpint(r.units, ==, 333333);
	g_assert_true(ticker_decimal_div(&(TickerDecimal){ -2000000 }, &(TickerDecimal){ 3000000 }, &r, NULL));
	g_assert_cmpint(r.units, ==, -666667);
	g_assert_true(ticker_decimal_div(&one, &(TickerDecimal){ -8000000 }, &r, NULL));
	g_assert_cmpint(r.units, ==, -125000);

	g_assert_false(ticker_decimal_div(&one, &zero, &r, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* overflow at both edges, never wrapping */
	r.units = 7;
	g_assert_false(ticker_decimal_add(&max, &tiny, &r, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_OVERFLOW);
	g_assert_cmpint(r.units, ==, 7);
	g_clear_error(&error);
	g_assert_false(ticker_decimal_sub(&min, &tiny, &r, NULL));
	g_assert_false(ticker_decimal_neg(&min, &r, NULL));
	g_assert_false(ticker_decimal_abs(&min, &r, NULL));
	g_assert_true(ticker_decimal_neg(&max, &r, NULL));
	g_assert_cmpint(r.units, ==, -G_MAXINT64);
	g_assert_false(ticker_decimal_mul(&max, &(TickerDecimal){ 2000000 }, &r, NULL));
	g_assert_true(ticker_decimal_mul(&max, &one, &r, NULL));
	g_assert_cmpint(r.units, ==, G_MAXINT64);
	g_assert_false(ticker_decimal_div(&max, &tiny, &r, NULL));
	g_assert_false(ticker_decimal_from_int(G_GINT64_CONSTANT(10000000000000), &r, NULL));
	g_assert_true(ticker_decimal_from_int(-42, &r, NULL));
	g_assert_cmpint(r.units, ==, -42000000);

	g_assert_cmpint(ticker_decimal_compare(&min, &max), <, 0);
	g_assert_cmpint(ticker_decimal_sign(&min), ==, -1);
	g_assert_true(ticker_decimal_is_zero(&zero));
}

static void
test_decimal_rounding(
	void
){
	static const struct {
		const gchar *in;
		TickerRoundingMode mode;
		const gchar *out;
	} cases[] = {
		{ "2.345", TICKER_ROUND_HALF_EVEN, "2.34" },
		{ "2.355", TICKER_ROUND_HALF_EVEN, "2.36" },
		{ "-2.345", TICKER_ROUND_HALF_EVEN, "-2.34" },
		{ "2.345", TICKER_ROUND_HALF_UP, "2.35" },
		{ "-2.345", TICKER_ROUND_HALF_UP, "-2.35" },
		{ "2.349", TICKER_ROUND_DOWN, "2.34" },
		{ "-2.349", TICKER_ROUND_DOWN, "-2.34" },
		{ "2.341", TICKER_ROUND_UP, "2.35" },
		{ "-2.341", TICKER_ROUND_FLOOR, "-2.35" },
		{ "2.341", TICKER_ROUND_FLOOR, "2.34" },
		{ "-2.349", TICKER_ROUND_CEILING, "-2.34" },
		{ "2.341", TICKER_ROUND_CEILING, "2.35" },
		{ "2.34", TICKER_ROUND_UP, "2.34" }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *text = NULL;
		TickerDecimal d;
		TickerDecimal r;

		g_assert_true(ticker_decimal_parse(cases[i].in, &d, NULL));
		g_assert_true(ticker_decimal_round(&d, 2, cases[i].mode, &r, NULL));
		text = ticker_decimal_to_string(&r);
		g_assert_cmpstr(text, ==, cases[i].out);
	}
}

static void
test_decimal_format(
	void
){
	TickerDecimal d;
	gchar *text;

	g_assert_true(ticker_decimal_parse("1234567.891", &d, NULL));
	text = ticker_decimal_format(&d, 2, TRUE);
	g_assert_cmpstr(text, ==, "1,234,567.89");
	g_free(text);
	text = ticker_decimal_format(&d, 0, FALSE);
	g_assert_cmpstr(text, ==, "1234568");
	g_free(text);
	text = ticker_decimal_format(&d, 8, FALSE);
	g_assert_cmpstr(text, ==, "1234567.89100000");
	g_free(text);

	/* a negative that rounds to zero shows no sign */
	g_assert_true(ticker_decimal_parse("-0.001", &d, NULL));
	text = ticker_decimal_format(&d, 2, TRUE);
	g_assert_cmpstr(text, ==, "0.00");
	g_free(text);

	d.units = G_MININT64;
	text = ticker_decimal_to_string(&d);
	g_assert_cmpstr(text, ==, "-9223372036854.775808");
	g_free(text);
	text = ticker_decimal_format(&d, 2, TRUE);   /* half-even would overflow: toward zero */
	g_assert_cmpstr(text, ==, "-9,223,372,036,854.77");
	g_free(text);
}

static void
test_decimal_double(
	void
){
	g_autoptr(GError) error = NULL;
	TickerDecimal d;

	g_assert_true(ticker_decimal_from_double(0.1 + 0.2, &d, NULL));
	g_assert_cmpint(d.units, ==, 300000);
	g_assert_true(ticker_decimal_from_double(-1.25, &d, NULL));
	g_assert_cmpint(d.units, ==, -1250000);
	g_assert_cmpfloat_with_epsilon(ticker_decimal_to_double(&d), -1.25, 1e-12);
	g_assert_false(ticker_decimal_from_double(NAN, &d, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_decimal_from_double(INFINITY, &d, NULL));
	g_assert_false(ticker_decimal_from_double(1e14, &d, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_OVERFLOW);
}

static void
test_decimal_boxed(
	void
){
	TickerDecimal d = TICKER_DECIMAL_INIT(5);
	g_autoptr(TickerDecimal) copy = NULL;
	GValue value = G_VALUE_INIT;

	copy = ticker_decimal_copy(&d);
	g_assert_cmpint(copy->units, ==, 5);
	g_value_init(&value, TICKER_TYPE_DECIMAL);
	g_value_set_boxed(&value, &d);
	g_assert_cmpint(((TickerDecimal *)g_value_get_boxed(&value))->units, ==, 5);
	g_assert_true(g_value_get_boxed(&value) != &d);
	g_value_unset(&value);
}

static void
test_money(
	void
){
	g_autoptr(GError) error = NULL;
	TickerMoney usd;
	TickerMoney usd2;
	TickerMoney eur;
	TickerMoney sum;
	TickerDecimal qty;
	gchar *text;

	g_assert_true(ticker_money_parse(&usd, "$1,234.50", "USD", NULL));
	g_assert_true(ticker_money_parse(&usd2, "0.5", "USD", NULL));
	g_assert_true(ticker_money_parse(&eur, "10", "EUR", NULL));

	g_assert_true(ticker_money_add(&usd, &usd2, &sum, NULL));
	text = ticker_money_format(&sum, 2);
	g_assert_cmpstr(text, ==, "$1,235.00");
	g_free(text);

	sum.amount.units = 7;
	g_assert_false(ticker_money_add(&usd, &eur, &sum, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CURRENCY_MISMATCH);
	g_assert_cmpint(sum.amount.units, ==, 7);
	g_clear_error(&error);
	g_assert_cmpint(ticker_money_compare(&usd, &eur, &error), ==, 0);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CURRENCY_MISMATCH);
	g_clear_error(&error);

	g_assert_true(ticker_decimal_parse("2.5", &qty, NULL));
	g_assert_true(ticker_money_scale(&usd, &qty, &sum, NULL));
	g_assert_true(ticker_money_sub(&usd2, &sum, &sum, NULL));
	text = ticker_money_format(&sum, 2);
	g_assert_cmpstr(text, ==, "-$3,085.75");
	g_free(text);

	g_assert_true(ticker_money_parse(&eur, "1234.5", "SEK", NULL));
	text = ticker_money_format(&eur, 2);
	g_assert_cmpstr(text, ==, "1,234.50 SEK");
	g_free(text);

	g_assert_false(ticker_money_parse(&usd, "1", "usd", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_money_parse(&usd, "1", "USDX", NULL));
	g_assert_false(ticker_money_parse(&usd, "1", NULL, NULL));
	g_assert_false(ticker_money_parse(&usd, "abc", "USD", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
}

static void
test_day(
	void
){
	g_autoptr(GError) error = NULL;
	TickerDay day;
	gint y;
	gint m;
	gint d;
	gchar *iso;

	g_assert_cmpint(ticker_day_from_ymd(1970, 1, 1), ==, 0);
	g_assert_cmpint(ticker_day_from_ymd(1969, 12, 31), ==, -1);
	g_assert_cmpint(ticker_day_from_ymd(2000, 3, 1) - ticker_day_from_ymd(2000, 2, 28), ==, 2);
	g_assert_cmpint(ticker_day_from_ymd(1900, 3, 1) - ticker_day_from_ymd(1900, 2, 28), ==, 1);
	g_assert_cmpint(ticker_day_from_ymd(2025, 2, 29), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_from_ymd(2025, 13, 1), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_from_ymd(0, 1, 1), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_from_ymd(1, 1, 1), ==, TICKER_DAY_MIN);
	g_assert_cmpint(ticker_day_from_ymd(9999, 12, 31), ==, TICKER_DAY_MAX);
	g_assert_false(ticker_day_is_valid(TICKER_DAY_NONE));
	g_assert_null(ticker_day_to_iso(TICKER_DAY_NONE));

	day = ticker_day_parse("2026-03-15", NULL);
	g_assert_true(ticker_day_get_ymd(day, &y, &m, &d));
	g_assert_cmpint(y, ==, 2026);
	g_assert_cmpint(m, ==, 3);
	g_assert_cmpint(d, ==, 15);
	g_assert_cmpint(ticker_day_parse("03/15/2026", NULL), ==, day);
	g_assert_cmpint(ticker_day_parse("3/15/26", NULL), ==, day);
	g_assert_cmpint(ticker_day_parse("20260315", NULL), ==, day);
	g_assert_cmpint(ticker_day_parse(" 2026-03-15T09:30:00Z ", NULL), ==, day);
	g_assert_cmpint(ticker_day_parse("1/2/99", NULL), ==, ticker_day_from_ymd(1999, 1, 2));
	g_assert_cmpint(ticker_day_parse("2024-02-29", NULL), ==, ticker_day_from_ymd(2024, 2, 29));

	g_assert_cmpint(ticker_day_parse("2025-02-29", &error), ==, TICKER_DAY_NONE);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
	g_assert_cmpint(ticker_day_parse("", NULL), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_parse("Processing", NULL), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_parse("2026-3", NULL), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_parse("13/01/2026", NULL), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_parse("1/2/123", NULL), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_parse(NULL, NULL), ==, TICKER_DAY_NONE);

	iso = ticker_day_to_iso(ticker_day_from_ymd(2026, 1, 2));
	g_assert_cmpstr(iso, ==, "2026-01-02");
	g_free(iso);

	/* unix time, including before the epoch */
	g_assert_cmpint(ticker_day_to_unix_usec(1), ==, G_GINT64_CONSTANT(86400000000));
	g_assert_cmpint(ticker_day_from_unix_usec(-1), ==, -1);
	g_assert_cmpint(ticker_day_from_unix_usec(G_GINT64_CONSTANT(86400000000) - 1), ==, 0);

	/* weekdays: 1970-01-01 was a Thursday, 1969-12-28 a Sunday */
	g_assert_cmpint(ticker_day_get_weekday(0), ==, 4);
	g_assert_cmpint(ticker_day_get_weekday(-4), ==, 7);
	g_assert_cmpint(ticker_day_get_weekday(ticker_day_from_ymd(2026, 12, 7)), ==, 1);

	/* month arithmetic clamps to the month's end */
	g_assert_cmpint(ticker_day_add_months(ticker_day_from_ymd(2026, 1, 31), 1), ==,
		ticker_day_from_ymd(2026, 2, 28));
	g_assert_cmpint(ticker_day_add_months(ticker_day_from_ymd(2024, 1, 31), 1), ==,
		ticker_day_from_ymd(2024, 2, 29));
	g_assert_cmpint(ticker_day_add_months(ticker_day_from_ymd(2026, 3, 15), -15), ==,
		ticker_day_from_ymd(2024, 12, 15));
	g_assert_cmpint(ticker_day_add_years(ticker_day_from_ymd(2024, 2, 29), 1), ==,
		ticker_day_from_ymd(2025, 2, 28));
	g_assert_cmpint(ticker_day_add_months(TICKER_DAY_MAX, 1), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_day_add_years(0, G_MAXINT), ==, TICKER_DAY_NONE);
	g_assert_true(ticker_day_is_valid(ticker_day_today()));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/decimal/parse", test_decimal_parse);
	g_test_add_func("/decimal/arithmetic", test_decimal_arithmetic);
	g_test_add_func("/decimal/rounding", test_decimal_rounding);
	g_test_add_func("/decimal/format", test_decimal_format);
	g_test_add_func("/decimal/double", test_decimal_double);
	g_test_add_func("/decimal/boxed", test_decimal_boxed);
	g_test_add_func("/money/arithmetic", test_money);
	g_test_add_func("/day/calendar", test_day);

	return g_test_run();
}
