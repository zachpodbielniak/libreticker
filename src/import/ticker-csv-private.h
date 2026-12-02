/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-csv-private.h - reading brokers' CSV exports.
 *
 * RFC 4180 and what brokers add to it: a byte-order mark, CRLF or LF line
 * ends, quoted fields with "" for a quote and line breaks inside, blank
 * lines, ragged rows, preambles and disclaimers around the table. Fields
 * are kept as text: amounts are parsed exactly by the importers, never
 * through a double. Not installed.
 */

#ifndef TICKER_CSV_PRIVATE_H
#define TICKER_CSV_PRIVATE_H

#include "ticker.h"

G_BEGIN_DECLS

/*
 * TickerCsvRow:
 * One record: its fields and the line it starts on (from 1).
 */
typedef struct
{
	GStrv fields;
	guint line;
} TickerCsvRow;

void
ticker_csv_row_free(
	TickerCsvRow *row
);

/* every record of @text (blank lines skipped); NULL with PARSE on an
 * unterminated quote or text that is not UTF-8 */
GPtrArray *
ticker_csv_parse(
	const gchar  *text,
	gsize         length,
	GError      **error
);

/* the field at @index, trimmed, or "" past the row's end */
const gchar *
ticker_csv_field(
	const TickerCsvRow *row,
	gint                index
);

/* the index of the column whose header (trimmed, case and a "($)" or
 * "(%)" suffix ignored) is one of the NULL-terminated @names; -1 if none */
gint
ticker_csv_column(
	const TickerCsvRow *header,
	const gchar        *first,
	...
) G_GNUC_NULL_TERMINATED;

/* an amount as brokers write it: "$1,234.50", "-1.5", "(12.00)", "+3",
 * "1.2E3"; "", "--" and "n/a" are zero with *present FALSE */
gboolean
ticker_csv_amount(
	const gchar   *text,
	TickerDecimal *out,
	gboolean      *present
);

/* a date written with @format: "%m/%d/%Y", "%Y-%m-%d", "%d/%m/%Y",
 * "%m-%d-%Y", "%b-%d-%Y"; TICKER_DAY_NONE when it is not one */
TickerDay
ticker_csv_date(
	const gchar *text,
	const gchar *format
);

G_END_DECLS

#endif /* TICKER_CSV_PRIVATE_H */
