/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-day.h - calendar days as exact integers.
 *
 * Financial dates (ex-dividend, pay, settlement, a daily bar) are calendar
 * days without a time or a zone. A TickerDay counts days since 1970-01-01
 * (day 0), so comparing, sorting and subtracting dates is integer
 * arithmetic, and a day survives storage and transport unchanged.
 */

#ifndef TICKER_DAY_H
#define TICKER_DAY_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * TickerDay:
 *
 * A calendar day: the number of days since 1970-01-01, which is day 0.
 * %TICKER_DAY_NONE marks an absent date.
 */
typedef gint32 TickerDay;

/**
 * TICKER_DAY_NONE:
 *
 * The absent day: a date a provider did not report.
 */
#define TICKER_DAY_NONE (G_MININT32)

/**
 * TICKER_DAY_MIN:
 *
 * The first representable day, 0001-01-01.
 */
#define TICKER_DAY_MIN (-719162)

/**
 * TICKER_DAY_MAX:
 *
 * The last representable day, 9999-12-31.
 */
#define TICKER_DAY_MAX (2932896)

gboolean
ticker_day_is_valid(
	TickerDay day
);

TickerDay
ticker_day_from_ymd(
	gint year,
	gint month,
	gint mday
);

gboolean
ticker_day_get_ymd(
	TickerDay  day,
	gint      *year,
	gint      *month,
	gint      *mday
);

TickerDay
ticker_day_parse(
	const gchar  *text,
	GError      **error
);

gchar *
ticker_day_to_iso(
	TickerDay day
);

gint64
ticker_day_to_unix_usec(
	TickerDay day
);

TickerDay
ticker_day_from_unix_usec(
	gint64 usec
);

TickerDay
ticker_day_today(
	void
);

gint
ticker_day_get_weekday(
	TickerDay day
);

TickerDay
ticker_day_add_months(
	TickerDay day,
	gint      months
);

TickerDay
ticker_day_add_years(
	TickerDay day,
	gint      years
);

G_END_DECLS

#endif /* TICKER_DAY_H */
