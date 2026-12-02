/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-decimal.h - exact decimal numbers for prices, quantities and money.
 *
 * A TickerDecimal is a signed 64-bit count of millionths (scale 10^-6), so
 * it holds +/- 9,223,372,036,854.775807 exactly: every price, share
 * quantity and dollar amount a person tracks, with fractional shares to six
 * places. Arithmetic is checked: an overflow or a division by zero is a
 * %TICKER_ERROR, never a silently wrong number. Estimates (yields, ratios,
 * forecasts) are gdouble instead; never use a double for an amount.
 */

#ifndef TICKER_DECIMAL_H
#define TICKER_DECIMAL_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * TICKER_DECIMAL_SCALE:
 *
 * Units per whole number: a TickerDecimal of 1 is 1,000,000 units.
 */
#define TICKER_DECIMAL_SCALE (G_GINT64_CONSTANT(1000000))

/**
 * TICKER_DECIMAL_PLACES:
 *
 * Fractional digits a TickerDecimal keeps.
 */
#define TICKER_DECIMAL_PLACES (6)

/**
 * TickerDecimal:
 * @units: the value in millionths
 *
 * An exact decimal: @units / %TICKER_DECIMAL_SCALE. It is a plain value
 * type: declare it on the stack, copy it by assignment.
 */
typedef struct
{
	gint64 units;
} TickerDecimal;

/**
 * TICKER_DECIMAL_INIT:
 * @u: the value in millionths
 *
 * A static initializer: `TickerDecimal one = TICKER_DECIMAL_INIT(1000000);`
 */
#define TICKER_DECIMAL_INIT(u) { (u) }

/**
 * TickerRoundingMode:
 * @TICKER_ROUND_HALF_EVEN: to nearest, ties to the even digit (banker's rounding)
 * @TICKER_ROUND_HALF_UP: to nearest, ties away from zero (school rounding)
 * @TICKER_ROUND_DOWN: toward zero (truncation)
 * @TICKER_ROUND_UP: away from zero
 * @TICKER_ROUND_FLOOR: toward negative infinity
 * @TICKER_ROUND_CEILING: toward positive infinity
 *
 * How a result that does not fit the requested places is rounded.
 */
typedef enum
{
	TICKER_ROUND_HALF_EVEN = 0,
	TICKER_ROUND_HALF_UP,
	TICKER_ROUND_DOWN,
	TICKER_ROUND_UP,
	TICKER_ROUND_FLOOR,
	TICKER_ROUND_CEILING
} TickerRoundingMode;

GType
ticker_rounding_mode_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ROUNDING_MODE (ticker_rounding_mode_get_type())

GType
ticker_decimal_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DECIMAL (ticker_decimal_get_type())

TickerDecimal *
ticker_decimal_copy(
	const TickerDecimal *self
);

void
ticker_decimal_free(
	TickerDecimal *self
);

/* construction and conversion */

TickerDecimal
ticker_decimal_from_units(
	gint64 units
);

gboolean
ticker_decimal_from_int(
	gint64          whole,
	TickerDecimal  *out,
	GError        **error
);

gboolean
ticker_decimal_from_double(
	gdouble         value,
	TickerDecimal  *out,
	GError        **error
);

gboolean
ticker_decimal_parse(
	const gchar    *text,
	TickerDecimal  *out,
	GError        **error
);

gdouble
ticker_decimal_to_double(
	const TickerDecimal *self
);

gchar *
ticker_decimal_to_string(
	const TickerDecimal *self
);

gchar *
ticker_decimal_format(
	const TickerDecimal *self,
	guint                places,
	gboolean             group
);

/* comparison */

gint
ticker_decimal_compare(
	const TickerDecimal *a,
	const TickerDecimal *b
);

gboolean
ticker_decimal_equal(
	const TickerDecimal *a,
	const TickerDecimal *b
);

gboolean
ticker_decimal_is_zero(
	const TickerDecimal *self
);

gint
ticker_decimal_sign(
	const TickerDecimal *self
);

/* checked arithmetic: each writes @out only on success */

gboolean
ticker_decimal_add(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_sub(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_mul(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_mul_round(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_div(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_div_round(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_neg(
	const TickerDecimal  *self,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_abs(
	const TickerDecimal  *self,
	TickerDecimal        *out,
	GError              **error
);

gboolean
ticker_decimal_round(
	const TickerDecimal  *self,
	guint                 places,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerDecimal, ticker_decimal_free)

G_END_DECLS

#endif /* TICKER_DECIMAL_H */
