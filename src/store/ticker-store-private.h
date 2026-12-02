/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-store-private.h - SQL helpers for the library's own services.
 *
 * Every SQL statement in libticker goes through these: parameters are
 * always bound (never formatted into the text), and a failure is reported
 * as %TICKER_ERROR_STORE with the database's message. Not installed.
 */

#ifndef TICKER_STORE_PRIVATE_H
#define TICKER_STORE_PRIVATE_H

#include <orm.h>

#include "ticker.h"

G_BEGIN_DECLS

/*
 * The variadic helpers take OrmValue parameters, each transferred to the
 * call, ending with NULL. A NULL-able value is written with
 * ticker_store_value_*() helpers, which map absent values to SQL NULL.
 */

gboolean
ticker_store_exec(
	TickerStore  *self,
	GError      **error,
	const gchar  *sql,
	...
) G_GNUC_NULL_TERMINATED;

OrmResult *
ticker_store_query(
	TickerStore  *self,
	GError      **error,
	const gchar  *sql,
	...
) G_GNUC_NULL_TERMINATED;

gboolean
ticker_store_begin(
	TickerStore  *self,
	GError      **error
);

gboolean
ticker_store_commit(
	TickerStore  *self,
	GError      **error
);

void
ticker_store_rollback(
	TickerStore *self
);

OrmValue *
ticker_store_value_string(
	const gchar *text
);

OrmValue *
ticker_store_value_decimal(
	const TickerDecimal *value
);

OrmValue *
ticker_store_value_day(
	TickerDay day
);

OrmValue *
ticker_store_value_int(
	gint64 value
);

OrmValue *
ticker_store_value_double(
	gdouble value
);

TickerDecimal
ticker_store_row_decimal(
	OrmRow *row,
	gint    index
);

TickerDay
ticker_store_row_day(
	OrmRow *row,
	gint    index
);

const gchar *
ticker_store_row_string(
	OrmRow *row,
	gint    index
);

G_END_DECLS

#endif /* TICKER_STORE_PRIVATE_H */
