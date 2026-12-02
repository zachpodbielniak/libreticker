/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-decimal.c - exact decimal numbers for prices, quantities and money.
 *
 * Products and quotients are computed in 128-bit integers (a GCC
 * extension), rounded once, and only then checked against the 64-bit range,
 * so an intermediate value never overflows and a result that does is
 * reported rather than wrapped.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

__extension__ typedef __int128 ticker_i128;

G_DEFINE_ENUM_TYPE(TickerRoundingMode, ticker_rounding_mode,
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_HALF_EVEN, "half-even"),
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_HALF_UP, "half-up"),
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_DOWN, "down"),
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_UP, "up"),
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_FLOOR, "floor"),
	G_DEFINE_ENUM_VALUE(TICKER_ROUND_CEILING, "ceiling"))

G_DEFINE_BOXED_TYPE(TickerDecimal, ticker_decimal, ticker_decimal_copy, ticker_decimal_free)

/**
 * ticker_decimal_copy:
 * @self: a decimal
 *
 * A heap copy, for the boxed type.
 *
 * Returns: (transfer full): the copy; free with ticker_decimal_free()
 */
TickerDecimal *
ticker_decimal_copy(
	const TickerDecimal *self
){
	TickerDecimal *copy;

	g_return_val_if_fail(self != NULL, NULL);

	copy = g_new(TickerDecimal, 1);
	*copy = *self;
	return copy;
}

/**
 * ticker_decimal_free:
 * @self: (nullable): a heap decimal from ticker_decimal_copy()
 *
 * Frees a heap decimal.
 */
void
ticker_decimal_free(
	TickerDecimal *self
){
	g_free(self);
}

/*
 * round_div:
 * Divides @num by @den (which is positive) and rounds the quotient by
 * @mode. Works on the remainder, so it is exact for every input.
 */
static ticker_i128
round_div(
	ticker_i128        num,
	ticker_i128        den,
	TickerRoundingMode mode
){
	ticker_i128 q;
	ticker_i128 r;
	ticker_i128 twice;
	gint sign;
	gint half;

	q = num / den;
	r = num % den;
	if (r == 0)
		return q;

	sign = num < 0 ? -1 : 1;
	twice = (r < 0 ? -r : r) * 2;
	half = twice > den ? 1 : (twice == den ? 0 : -1);

	switch (mode) {
	case TICKER_ROUND_DOWN:
		return q;
	case TICKER_ROUND_UP:
		return q + sign;
	case TICKER_ROUND_FLOOR:
		return sign < 0 ? q - 1 : q;
	case TICKER_ROUND_CEILING:
		return sign > 0 ? q + 1 : q;
	case TICKER_ROUND_HALF_UP:
		return half >= 0 ? q + sign : q;
	case TICKER_ROUND_HALF_EVEN:
		if (half > 0)
			return q + sign;
		if (half == 0)
			return (q % 2 != 0) ? q + sign : q;
		return q;
	}
	return q;
}

/*
 * fit:
 * Stores @value in @out when it fits 64 bits, else reports an overflow
 * naming @what.
 */
static gboolean
fit(
	ticker_i128     value,
	const gchar    *what,
	TickerDecimal  *out,
	GError        **error
){
	if (value > (ticker_i128)G_MAXINT64 || value < (ticker_i128)G_MININT64) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_OVERFLOW,
			"%s is outside the range of an exact decimal (+/- 9.2 trillion)", what);
		return FALSE;
	}
	out->units = (gint64)value;
	return TRUE;
}

/**
 * ticker_decimal_from_units:
 * @units: the value in millionths
 *
 * A decimal from its raw units, e.g. 1500000 for 1.5.
 *
 * Returns: the decimal
 */
TickerDecimal
ticker_decimal_from_units(
	gint64 units
){
	TickerDecimal d;

	d.units = units;
	return d;
}

/**
 * ticker_decimal_from_int:
 * @whole: a whole number
 * @out: (out caller-allocates): the decimal
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * A decimal from a whole number.
 *
 * Returns: %FALSE when @whole is beyond +/- 9.2 trillion
 */
gboolean
ticker_decimal_from_int(
	gint64          whole,
	TickerDecimal  *out,
	GError        **error
){
	g_return_val_if_fail(out != NULL, FALSE);

	return fit((ticker_i128)whole * TICKER_DECIMAL_SCALE, "the number", out, error);
}

/**
 * ticker_decimal_from_double:
 * @value: a finite double
 * @out: (out caller-allocates): the decimal
 * @error: return location for a %TICKER_ERROR error
 *
 * The decimal nearest @value (ties to even). Use it only at a boundary
 * that gives doubles, such as a JSON payload; parse text with
 * ticker_decimal_parse() instead, which is exact.
 *
 * Returns: %FALSE for NaN, infinity or a value out of range
 */
gboolean
ticker_decimal_from_double(
	gdouble         value,
	TickerDecimal  *out,
	GError        **error
){
	gdouble scaled;

	g_return_val_if_fail(out != NULL, FALSE);

	if (!isfinite(value)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"not a finite number");
		return FALSE;
	}
	scaled = rint(value * (gdouble)TICKER_DECIMAL_SCALE);
	if (scaled >= 9223372036854775807.0 || scaled < -9223372036854775808.0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_OVERFLOW,
			"the number is outside the range of an exact decimal (+/- 9.2 trillion)");
		return FALSE;
	}
	out->units = (gint64)scaled;
	return TRUE;
}

/*
 * parse_digits:
 * The numeric core of ticker_decimal_parse(): @digits (ASCII digits, at
 * least one) times 10^@shift, rounded half-even when @shift is negative.
 */
static gboolean
parse_digits(
	const gchar    *digits,
	gint64          shift,
	gboolean        negative,
	const gchar    *text,
	TickerDecimal  *out,
	GError        **error
){
	ticker_i128 value;
	gsize length;
	gsize kept;
	gsize i;
	gint first_dropped;
	gboolean rest_nonzero;

	/* leading zeros carry nothing and would only count against the limit */
	while (digits[0] == '0' && digits[1] != '\0')
		digits++;
	length = strlen(digits);
	value = 0;

	if (shift >= 0) {
		/* exact: digits * 10^shift; 36 digits cannot overflow 128 bits */
		if (!(length == 1 && digits[0] == '0') && (gint64)length + shift > 36)
			goto overflow;
		for (i = 0; i < length; i++)
			value = value * 10 + (digits[i] - '0');
		for (i = 0; i < (gsize)shift && value != 0; i++)
			value *= 10;
	} else {
		/* keep all but the last -shift digits, then round on the dropped ones */
		gsize drop;

		drop = (gsize)(-shift);
		kept = length > drop ? length - drop : 0;
		if (kept > 36)
			goto overflow;
		for (i = 0; i < kept; i++)
			value = value * 10 + (digits[i] - '0');

		if (length < drop) {
			/* the first dropped digit is an implied leading zero */
			first_dropped = 0;
			rest_nonzero = strspn(digits, "0") != length;
		} else {
			first_dropped = digits[kept] - '0';
			rest_nonzero = strspn(digits + kept + 1, "0") != length - kept - 1;
		}
		if (first_dropped > 5 ||
		    (first_dropped == 5 && (rest_nonzero || value % 2 != 0)))
			value++;
	}

	if (negative)
		value = -value;
	if (!fit(value, "the number", out, NULL))
		goto overflow;
	return TRUE;

overflow:
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_OVERFLOW,
		"'%s' is outside the range of an exact decimal (+/- 9.2 trillion)", text);
	return FALSE;
}

/**
 * ticker_decimal_parse:
 * @text: a number as people and brokerages write it
 * @out: (out caller-allocates): the decimal
 * @error: return location for a %TICKER_ERROR error
 *
 * Parses a decimal exactly. Accepted, around optional blanks: a sign; a
 * "$" before or after the sign ("-$1.50", "$-1.50"); thousands separators
 * in the whole part ("1,234.50"); accounting negatives in parentheses
 * ("(1,234.50)"); and an exponent ("1.5e3"). More than six fractional
 * digits round half-even. An empty string, a lone sign or "N/A" is a
 * %TICKER_ERROR_PARSE error, so a caller can tell "missing" from zero.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_decimal_parse(
	const gchar    *text,
	TickerDecimal  *out,
	GError        **error
){
	g_autofree gchar *copy = NULL;
	g_autoptr(GString) digits = NULL;
	const gchar *p;
	gsize length;
	gboolean negative;
	gboolean have_sign;
	gboolean have_point;
	gboolean have_digit;
	gint64 frac_digits;
	gint64 exponent;

	g_return_val_if_fail(out != NULL, FALSE);

	if (text == NULL)
		goto bad;
	copy = g_strstrip(g_strdup(text));
	length = strlen(copy);
	negative = FALSE;
	have_sign = FALSE;

	/* accounting negative: the whole value in parentheses */
	if (length >= 2 && copy[0] == '(' && copy[length - 1] == ')') {
		copy[length - 1] = '\0';
		memmove(copy, copy + 1, length - 1);
		g_strstrip(copy);
		negative = TRUE;
		have_sign = TRUE;
	}

	p = copy;
	/* sign and currency symbol, in either order */
	while (*p == '+' || *p == '-' || *p == '$' || *p == ' ') {
		if (*p == '+' || *p == '-') {
			if (have_sign)
				goto bad;
			have_sign = TRUE;
			negative = *p == '-';
		}
		p++;
	}

	digits = g_string_new(NULL);
	have_point = FALSE;
	have_digit = FALSE;
	frac_digits = 0;
	for (; *p != '\0'; p++) {
		if (g_ascii_isdigit(*p)) {
			g_string_append_c(digits, *p);
			have_digit = TRUE;
			if (have_point)
				frac_digits++;
		} else if (*p == ',' && !have_point && have_digit) {
			continue;
		} else if (*p == '.' && !have_point) {
			have_point = TRUE;
		} else {
			break;
		}
	}
	if (!have_digit)
		goto bad;

	exponent = 0;
	if (*p == 'e' || *p == 'E') {
		gboolean exp_negative;
		gboolean exp_digit;

		p++;
		exp_negative = FALSE;
		exp_digit = FALSE;
		if (*p == '+' || *p == '-') {
			exp_negative = *p == '-';
			p++;
		}
		while (g_ascii_isdigit(*p)) {
			if (exponent < 100000)
				exponent = exponent * 10 + (*p - '0');
			exp_digit = TRUE;
			p++;
		}
		if (!exp_digit)
			goto bad;
		if (exp_negative)
			exponent = -exponent;
	}
	while (*p == ' ')
		p++;
	if (*p != '\0')
		goto bad;

	return parse_digits(digits->str, TICKER_DECIMAL_PLACES - frac_digits + exponent,
		negative, text, out, error);

bad:
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "'%s' is not a number",
		text != NULL ? text : "(null)");
	return FALSE;
}

/**
 * ticker_decimal_to_double:
 * @self: a decimal
 *
 * The nearest double, for statistics and charts; never feed it back into
 * an amount.
 *
 * Returns: the value
 */
gdouble
ticker_decimal_to_double(
	const TickerDecimal *self
){
	g_return_val_if_fail(self != NULL, 0.0);

	return (gdouble)self->units / (gdouble)TICKER_DECIMAL_SCALE;
}

/*
 * magnitude:
 * |units| as an unsigned value; G_MININT64 has no positive counterpart.
 */
static guint64
magnitude(
	gint64 units
){
	return units < 0 ? (guint64)(-(units + 1)) + 1 : (guint64)units;
}

/*
 * append_grouped:
 * Appends @whole with a comma every three digits when @group is set.
 */
static void
append_grouped(
	GString  *out,
	guint64   whole,
	gboolean  group
){
	gchar buffer[32];
	gsize length;
	gsize i;

	g_snprintf(buffer, sizeof buffer, "%" G_GUINT64_FORMAT, whole);
	length = strlen(buffer);
	for (i = 0; i < length; i++) {
		if (group && i > 0 && (length - i) % 3 == 0)
			g_string_append_c(out, ',');
		g_string_append_c(out, buffer[i]);
	}
}

/**
 * ticker_decimal_to_string:
 * @self: a decimal
 *
 * The canonical text of @self: no grouping, no trailing fractional zeros,
 * no point for a whole number ("12.5", "-0.000001", "3"). It parses back
 * to the same value.
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_decimal_to_string(
	const TickerDecimal *self
){
	GString *out;
	guint64 abs;
	guint64 frac;
	gchar buffer[16];
	gint end;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new(NULL);
	abs = magnitude(self->units);
	if (self->units < 0)
		g_string_append_c(out, '-');
	append_grouped(out, abs / (guint64)TICKER_DECIMAL_SCALE, FALSE);

	frac = abs % (guint64)TICKER_DECIMAL_SCALE;
	if (frac != 0) {
		g_snprintf(buffer, sizeof buffer, "%06" G_GUINT64_FORMAT, frac);
		end = TICKER_DECIMAL_PLACES;
		while (end > 0 && buffer[end - 1] == '0')
			end--;
		buffer[end] = '\0';
		g_string_append_c(out, '.');
		g_string_append(out, buffer);
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_decimal_format:
 * @self: a decimal
 * @places: fractional digits to show; beyond six are zero padding
 * @group: whether to separate thousands with commas
 *
 * Text for display: rounded half-even to @places and padded to exactly
 * @places digits ("1,234.50"). A negative value that rounds to zero is
 * shown without a sign. At the very edge of the range, where rounding
 * away from zero would overflow, the value is rounded toward zero.
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_decimal_format(
	const TickerDecimal *self,
	guint                places,
	gboolean             group
){
	TickerDecimal rounded;
	GString *out;
	guint64 abs;
	guint64 frac;
	gchar buffer[16];
	guint shown;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	shown = MIN(places, (guint)TICKER_DECIMAL_PLACES);
	/* rounding away from zero can overflow only at the very edge of the
	 * range; there, rounding toward zero (which cannot) is the honest
	 * fallback */
	if (!ticker_decimal_round(self, shown, TICKER_ROUND_HALF_EVEN, &rounded, NULL))
		ticker_decimal_round(self, shown, TICKER_ROUND_DOWN, &rounded, NULL);

	out = g_string_new(NULL);
	abs = magnitude(rounded.units);
	if (rounded.units < 0)
		g_string_append_c(out, '-');
	append_grouped(out, abs / (guint64)TICKER_DECIMAL_SCALE, group);

	if (places > 0) {
		frac = abs % (guint64)TICKER_DECIMAL_SCALE;
		g_snprintf(buffer, sizeof buffer, "%06" G_GUINT64_FORMAT, frac);
		buffer[shown] = '\0';
		g_string_append_c(out, '.');
		g_string_append(out, buffer);
		for (i = shown; i < places; i++)
			g_string_append_c(out, '0');
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_decimal_compare:
 * @a: a decimal
 * @b: a decimal
 *
 * Orders two decimals.
 *
 * Returns: negative, zero or positive as @a is less than, equal to or
 *   greater than @b
 */
gint
ticker_decimal_compare(
	const TickerDecimal *a,
	const TickerDecimal *b
){
	g_return_val_if_fail(a != NULL && b != NULL, 0);

	return a->units < b->units ? -1 : (a->units > b->units ? 1 : 0);
}

/**
 * ticker_decimal_equal:
 * @a: a decimal
 * @b: a decimal
 *
 * Exact equality.
 *
 * Returns: %TRUE when @a equals @b
 */
gboolean
ticker_decimal_equal(
	const TickerDecimal *a,
	const TickerDecimal *b
){
	g_return_val_if_fail(a != NULL && b != NULL, FALSE);

	return a->units == b->units;
}

/**
 * ticker_decimal_is_zero:
 * @self: a decimal
 *
 * Returns: %TRUE when @self is exactly zero
 */
gboolean
ticker_decimal_is_zero(
	const TickerDecimal *self
){
	g_return_val_if_fail(self != NULL, FALSE);

	return self->units == 0;
}

/**
 * ticker_decimal_sign:
 * @self: a decimal
 *
 * Returns: -1, 0 or 1
 */
gint
ticker_decimal_sign(
	const TickerDecimal *self
){
	g_return_val_if_fail(self != NULL, 0);

	return self->units < 0 ? -1 : (self->units > 0 ? 1 : 0);
}

/**
 * ticker_decimal_add:
 * @a: a decimal
 * @b: a decimal
 * @out: (out caller-allocates): @a + @b
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Exact addition.
 *
 * Returns: %FALSE on overflow (and @out is untouched)
 */
gboolean
ticker_decimal_add(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
){
	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	return fit((ticker_i128)a->units + b->units, "the sum", out, error);
}

/**
 * ticker_decimal_sub:
 * @a: a decimal
 * @b: a decimal
 * @out: (out caller-allocates): @a - @b
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Exact subtraction.
 *
 * Returns: %FALSE on overflow (and @out is untouched)
 */
gboolean
ticker_decimal_sub(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
){
	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	return fit((ticker_i128)a->units - b->units, "the difference", out, error);
}

/**
 * ticker_decimal_mul_round:
 * @a: a decimal
 * @b: a decimal
 * @mode: how to round the product to six places
 * @out: (out caller-allocates): @a * @b
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Multiplication, rounded once to six places by @mode.
 *
 * Returns: %FALSE on overflow (and @out is untouched)
 */
gboolean
ticker_decimal_mul_round(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
){
	ticker_i128 product;

	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	product = (ticker_i128)a->units * (ticker_i128)b->units;
	return fit(round_div(product, TICKER_DECIMAL_SCALE, mode), "the product", out, error);
}

/**
 * ticker_decimal_mul:
 * @a: a decimal
 * @b: a decimal
 * @out: (out caller-allocates): @a * @b
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Multiplication rounded half-even to six places: price times quantity.
 *
 * Returns: %FALSE on overflow (and @out is untouched)
 */
gboolean
ticker_decimal_mul(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
){
	return ticker_decimal_mul_round(a, b, TICKER_ROUND_HALF_EVEN, out, error);
}

/**
 * ticker_decimal_div_round:
 * @a: the dividend
 * @b: the divisor
 * @mode: how to round the quotient to six places
 * @out: (out caller-allocates): @a / @b
 * @error: return location for a %TICKER_ERROR error
 *
 * Division, rounded once to six places by @mode.
 *
 * Returns: %FALSE when @b is zero (%TICKER_ERROR_INVALID_ARGUMENT) or the
 *   quotient overflows
 */
gboolean
ticker_decimal_div_round(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
){
	ticker_i128 num;
	ticker_i128 den;

	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	if (b->units == 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"division by zero");
		return FALSE;
	}
	num = (ticker_i128)a->units * TICKER_DECIMAL_SCALE;
	den = b->units;
	if (den < 0) {
		num = -num;
		den = -den;
	}
	return fit(round_div(num, den, mode), "the quotient", out, error);
}

/**
 * ticker_decimal_div:
 * @a: the dividend
 * @b: the divisor
 * @out: (out caller-allocates): @a / @b
 * @error: return location for a %TICKER_ERROR error
 *
 * Division rounded half-even to six places.
 *
 * Returns: %FALSE on division by zero or overflow
 */
gboolean
ticker_decimal_div(
	const TickerDecimal  *a,
	const TickerDecimal  *b,
	TickerDecimal        *out,
	GError              **error
){
	return ticker_decimal_div_round(a, b, TICKER_ROUND_HALF_EVEN, out, error);
}

/**
 * ticker_decimal_neg:
 * @self: a decimal
 * @out: (out caller-allocates): -@self
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Negation; the most negative decimal has no positive counterpart.
 *
 * Returns: %FALSE on overflow
 */
gboolean
ticker_decimal_neg(
	const TickerDecimal  *self,
	TickerDecimal        *out,
	GError              **error
){
	g_return_val_if_fail(self != NULL && out != NULL, FALSE);

	return fit(-(ticker_i128)self->units, "the negation", out, error);
}

/**
 * ticker_decimal_abs:
 * @self: a decimal
 * @out: (out caller-allocates): |@self|
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Absolute value.
 *
 * Returns: %FALSE on overflow (only for the most negative decimal)
 */
gboolean
ticker_decimal_abs(
	const TickerDecimal  *self,
	TickerDecimal        *out,
	GError              **error
){
	g_return_val_if_fail(self != NULL && out != NULL, FALSE);

	if (self->units >= 0) {
		*out = *self;
		return TRUE;
	}
	return ticker_decimal_neg(self, out, error);
}

/**
 * ticker_decimal_round:
 * @self: a decimal
 * @places: fractional digits to keep (six or more keeps everything)
 * @mode: the rounding mode
 * @out: (out caller-allocates): the rounded value
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Rounds to @places fractional digits, e.g. to cents with 2.
 *
 * Returns: %FALSE when rounding away from zero overflows
 */
gboolean
ticker_decimal_round(
	const TickerDecimal  *self,
	guint                 places,
	TickerRoundingMode    mode,
	TickerDecimal        *out,
	GError              **error
){
	ticker_i128 factor;
	guint i;

	g_return_val_if_fail(self != NULL && out != NULL, FALSE);

	if (places >= TICKER_DECIMAL_PLACES) {
		*out = *self;
		return TRUE;
	}
	factor = 1;
	for (i = places; i < TICKER_DECIMAL_PLACES; i++)
		factor *= 10;
	return fit(round_div(self->units, factor, mode) * factor, "the rounded value", out, error);
}
