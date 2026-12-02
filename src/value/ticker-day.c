/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-day.c - calendar days as exact integers.
 *
 * GDate does the calendar work (leap years, month lengths); a TickerDay is
 * GDate's Julian day number shifted so 1970-01-01 is zero.
 */

#include <stdlib.h>
#include <string.h>

#include "ticker.h"

/* g_date_get_julian() of 1970-01-01: Julian day 1 is 0001-01-01 */
#define TICKER_DAY_EPOCH_JULIAN (719163)

#define TICKER_USEC_PER_DAY (G_GINT64_CONSTANT(86400000000))

/**
 * ticker_day_is_valid:
 * @day: a day
 *
 * Whether @day is a real date between 0001-01-01 and 9999-12-31; in
 * particular %TICKER_DAY_NONE is not.
 *
 * Returns: %TRUE for a real date
 */
gboolean
ticker_day_is_valid(
	TickerDay day
){
	return day >= TICKER_DAY_MIN && day <= TICKER_DAY_MAX;
}

/**
 * ticker_day_from_ymd:
 * @year: the year, 1 to 9999
 * @month: the month, 1 to 12
 * @mday: the day of the month, 1 to its length
 *
 * The day for a calendar date. An impossible date (February 30th, month
 * 13) gives %TICKER_DAY_NONE rather than being normalised.
 *
 * Returns: the day, or %TICKER_DAY_NONE
 */
TickerDay
ticker_day_from_ymd(
	gint year,
	gint month,
	gint mday
){
	GDate date;

	if (year < 1 || year > 9999 || month < 1 || month > 12 || mday < 1)
		return TICKER_DAY_NONE;
	if (!g_date_valid_dmy((GDateDay)mday, (GDateMonth)month, (GDateYear)year))
		return TICKER_DAY_NONE;

	g_date_clear(&date, 1);
	g_date_set_dmy(&date, (GDateDay)mday, (GDateMonth)month, (GDateYear)year);
	return (TickerDay)((gint64)g_date_get_julian(&date) - TICKER_DAY_EPOCH_JULIAN);
}

/**
 * ticker_day_get_ymd:
 * @day: a day
 * @year: (out) (optional): the year
 * @month: (out) (optional): the month, 1 to 12
 * @mday: (out) (optional): the day of the month
 *
 * Splits a day into its calendar date.
 *
 * Returns: %FALSE (and leaves the outputs alone) for an invalid day
 */
gboolean
ticker_day_get_ymd(
	TickerDay  day,
	gint      *year,
	gint      *month,
	gint      *mday
){
	GDate date;

	if (!ticker_day_is_valid(day))
		return FALSE;

	g_date_clear(&date, 1);
	g_date_set_julian(&date, (guint32)((gint64)day + TICKER_DAY_EPOCH_JULIAN));
	if (year != NULL)
		*year = (gint)g_date_get_year(&date);
	if (month != NULL)
		*month = (gint)g_date_get_month(&date);
	if (mday != NULL)
		*mday = (gint)g_date_get_day(&date);
	return TRUE;
}

/*
 * read_number:
 * Reads 1 to @max_digits ASCII digits at *@p, advancing it. Returns -1
 * when there is no digit.
 */
static gint
read_number(
	const gchar **p,
	guint         max_digits,
	guint        *n_digits
){
	gint value;
	guint count;

	value = 0;
	count = 0;
	while (count < max_digits && g_ascii_isdigit(**p)) {
		value = value * 10 + (**p - '0');
		(*p)++;
		count++;
	}
	if (n_digits != NULL)
		*n_digits = count;
	return count == 0 ? -1 : value;
}

/**
 * ticker_day_parse:
 * @text: a date
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Parses the date formats data providers and brokerage exports use:
 * ISO 8601 "2026-03-15" (optionally followed by a time, which is ignored),
 * US "03/15/2026" and "3/15/26" (two-digit years are 2000 to 2068 below
 * 69, else 1900s), and compact "20260315". Surrounding blanks are ignored.
 *
 * Returns: the day, or %TICKER_DAY_NONE with @error set
 */
TickerDay
ticker_day_parse(
	const gchar  *text,
	GError      **error
){
	g_autofree gchar *copy = NULL;
	const gchar *p;
	gint year;
	gint month;
	gint mday;
	guint n_digits;
	TickerDay day;

	if (text == NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "no date");
		return TICKER_DAY_NONE;
	}

	copy = g_strstrip(g_strdup(text));
	p = copy;
	year = -1;
	month = -1;
	mday = -1;

	if (strlen(copy) == 8 && strspn(copy, "0123456789") == 8) {
		/* compact YYYYMMDD */
		year = (gint)g_ascii_strtoll(copy, NULL, 10) / 10000;
		month = ((gint)g_ascii_strtoll(copy, NULL, 10) / 100) % 100;
		mday = (gint)g_ascii_strtoll(copy, NULL, 10) % 100;
		p = copy + 8;
	} else {
		gint first;

		first = read_number(&p, 4, &n_digits);
		if (first >= 0 && n_digits == 4 && *p == '-') {
			/* ISO: YYYY-MM-DD, then an optional time we ignore */
			year = first;
			p++;
			month = read_number(&p, 2, NULL);
			if (*p == '-') {
				p++;
				mday = read_number(&p, 2, NULL);
			}
			if (*p == 'T' || *p == ' ' || *p == 't')
				p += strlen(p);
		} else if (first >= 0 && n_digits <= 2 && *p == '/') {
			/* US: MM/DD/YYYY or MM/DD/YY */
			month = first;
			p++;
			mday = read_number(&p, 2, NULL);
			if (*p == '/') {
				p++;
				year = read_number(&p, 4, &n_digits);
				if (year >= 0 && n_digits == 2)
					year += year < 69 ? 2000 : 1900;
				else if (n_digits != 4)
					year = -1;
			}
		}
	}

	day = TICKER_DAY_NONE;
	if (*p == '\0' && year > 0)
		day = ticker_day_from_ymd(year, month, mday);
	if (day == TICKER_DAY_NONE)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"'%s' is not a date (expected YYYY-MM-DD or MM/DD/YYYY)", copy);
	return day;
}

/**
 * ticker_day_to_iso:
 * @day: a day
 *
 * Formats a day as ISO 8601, "2026-03-15".
 *
 * Returns: (transfer full) (nullable): the date, or %NULL for an invalid day
 */
gchar *
ticker_day_to_iso(
	TickerDay day
){
	gint year;
	gint month;
	gint mday;

	if (!ticker_day_get_ymd(day, &year, &month, &mday))
		return NULL;
	return g_strdup_printf("%04d-%02d-%02d", year, month, mday);
}

/**
 * ticker_day_to_unix_usec:
 * @day: a valid day
 *
 * Midnight UTC at the start of @day, in microseconds since the UNIX epoch:
 * the timestamp LQL uses for a date.
 *
 * Returns: the timestamp
 */
gint64
ticker_day_to_unix_usec(
	TickerDay day
){
	return (gint64)day * TICKER_USEC_PER_DAY;
}

/**
 * ticker_day_from_unix_usec:
 * @usec: microseconds since the UNIX epoch
 *
 * The UTC calendar day containing @usec. Negative timestamps round toward
 * the earlier day, so one microsecond before the epoch is 1969-12-31.
 *
 * Returns: the day
 */
TickerDay
ticker_day_from_unix_usec(
	gint64 usec
){
	gint64 days;

	days = usec / TICKER_USEC_PER_DAY;
	if (usec % TICKER_USEC_PER_DAY < 0)
		days--;
	return (TickerDay)days;
}

/**
 * ticker_day_today:
 *
 * Today in the local time zone: the day a person at this machine would
 * call today.
 *
 * Returns: the day
 */
TickerDay
ticker_day_today(
	void
){
	g_autoptr(GDateTime) now = NULL;

	now = g_date_time_new_now_local();
	return ticker_day_from_ymd(g_date_time_get_year(now),
		g_date_time_get_month(now), g_date_time_get_day_of_month(now));
}

/**
 * ticker_day_get_weekday:
 * @day: a valid day
 *
 * The ISO weekday of @day.
 *
 * Returns: 1 (Monday) to 7 (Sunday), or 0 for an invalid day
 */
gint
ticker_day_get_weekday(
	TickerDay day
){
	gint64 shifted;

	if (!ticker_day_is_valid(day))
		return 0;
	/* 1970-01-01 was a Thursday (4) */
	shifted = ((gint64)day + 3) % 7;
	if (shifted < 0)
		shifted += 7;
	return (gint)shifted + 1;
}

/**
 * ticker_day_add_months:
 * @day: a valid day
 * @months: months to add (negative to go back)
 *
 * Moves @day by whole months, keeping the day of the month and clamping
 * it to the target month's length: January 31st plus one month is
 * February 28th (or 29th).
 *
 * Returns: the moved day, or %TICKER_DAY_NONE when it leaves the range
 */
TickerDay
ticker_day_add_months(
	TickerDay day,
	gint      months
){
	gint year;
	gint month;
	gint mday;
	gint64 index;
	guint8 length;

	if (!ticker_day_get_ymd(day, &year, &month, &mday))
		return TICKER_DAY_NONE;

	index = (gint64)year * 12 + (month - 1) + months;
	if (index < 12 || index > (gint64)9999 * 12 + 11)
		return TICKER_DAY_NONE;
	year = (gint)(index / 12);
	month = (gint)(index % 12) + 1;

	length = g_date_get_days_in_month((GDateMonth)month, (GDateYear)year);
	if (mday > length)
		mday = length;
	return ticker_day_from_ymd(year, month, mday);
}

/**
 * ticker_day_add_years:
 * @day: a valid day
 * @years: years to add (negative to go back)
 *
 * Moves @day by whole years; February 29th becomes February 28th in a
 * year that is not a leap year.
 *
 * Returns: the moved day, or %TICKER_DAY_NONE when it leaves the range
 */
TickerDay
ticker_day_add_years(
	TickerDay day,
	gint      years
){
	if ((gint64)years * 12 > G_MAXINT || (gint64)years * 12 < G_MININT)
		return TICKER_DAY_NONE;
	return ticker_day_add_months(day, years * 12);
}
