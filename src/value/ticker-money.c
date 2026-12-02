/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-money.c - an exact amount in a currency.
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_BOXED_TYPE(TickerMoney, ticker_money, ticker_money_copy, ticker_money_free)

/**
 * ticker_money_copy:
 * @self: an amount
 *
 * A heap copy, for the boxed type.
 *
 * Returns: (transfer full): the copy; free with ticker_money_free()
 */
TickerMoney *
ticker_money_copy(
	const TickerMoney *self
){
	TickerMoney *copy;

	g_return_val_if_fail(self != NULL, NULL);

	copy = g_new(TickerMoney, 1);
	*copy = *self;
	return copy;
}

/**
 * ticker_money_free:
 * @self: (nullable): a heap amount from ticker_money_copy()
 *
 * Frees a heap amount.
 */
void
ticker_money_free(
	TickerMoney *self
){
	g_free(self);
}

/**
 * ticker_currency_is_valid:
 * @code: (nullable): a currency code
 *
 * Whether @code has the shape of an ISO 4217 code: three upper-case ASCII
 * letters. It does not check the code is assigned, so a new currency or a
 * private unit ("XAU") still works.
 *
 * Returns: %TRUE for a well-formed code
 */
gboolean
ticker_currency_is_valid(
	const gchar *code
){
	gint i;

	if (code == NULL)
		return FALSE;
	for (i = 0; i < 3; i++)
		if (!g_ascii_isupper(code[i]))
			return FALSE;
	return code[3] == '\0';
}

/**
 * ticker_money_init:
 * @self: (out caller-allocates): the amount to set
 * @amount: the amount
 * @currency: an ISO 4217 code such as "USD"
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Sets @self to @amount of @currency.
 *
 * Returns: %FALSE for a malformed currency code
 */
gboolean
ticker_money_init(
	TickerMoney          *self,
	const TickerDecimal  *amount,
	const gchar          *currency,
	GError              **error
){
	g_return_val_if_fail(self != NULL && amount != NULL, FALSE);

	if (!ticker_currency_is_valid(currency)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a currency code (three capital letters, e.g. USD)",
			currency != NULL ? currency : "(null)");
		return FALSE;
	}
	self->amount = *amount;
	memcpy(self->currency, currency, 4);
	return TRUE;
}

/**
 * ticker_money_parse:
 * @self: (out caller-allocates): the amount to set
 * @text: the amount as text, see ticker_decimal_parse()
 * @currency: an ISO 4217 code
 * @error: return location for a %TICKER_ERROR error
 *
 * Parses an amount of @currency.
 *
 * Returns: %TRUE on success
 */
gboolean
ticker_money_parse(
	TickerMoney  *self,
	const gchar  *text,
	const gchar  *currency,
	GError      **error
){
	TickerDecimal amount;

	g_return_val_if_fail(self != NULL, FALSE);

	if (!ticker_decimal_parse(text, &amount, error))
		return FALSE;
	return ticker_money_init(self, &amount, currency, error);
}

/*
 * same_currency:
 * Reports a currency mismatch between @a and @b.
 */
static gboolean
same_currency(
	const TickerMoney  *a,
	const TickerMoney  *b,
	GError            **error
){
	if (strcmp(a->currency, b->currency) == 0)
		return TRUE;
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_CURRENCY_MISMATCH,
		"cannot combine %s with %s without an exchange rate", a->currency, b->currency);
	return FALSE;
}

/**
 * ticker_money_add:
 * @a: an amount
 * @b: an amount in the same currency
 * @out: (out caller-allocates): @a + @b
 * @error: return location for a %TICKER_ERROR error
 *
 * Adds two amounts of one currency.
 *
 * Returns: %FALSE on a currency mismatch or overflow
 */
gboolean
ticker_money_add(
	const TickerMoney  *a,
	const TickerMoney  *b,
	TickerMoney        *out,
	GError            **error
){
	TickerDecimal sum;

	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	if (!same_currency(a, b, error) || !ticker_decimal_add(&a->amount, &b->amount, &sum, error))
		return FALSE;
	out->amount = sum;
	memcpy(out->currency, a->currency, 4);
	return TRUE;
}

/**
 * ticker_money_sub:
 * @a: an amount
 * @b: an amount in the same currency
 * @out: (out caller-allocates): @a - @b
 * @error: return location for a %TICKER_ERROR error
 *
 * Subtracts two amounts of one currency.
 *
 * Returns: %FALSE on a currency mismatch or overflow
 */
gboolean
ticker_money_sub(
	const TickerMoney  *a,
	const TickerMoney  *b,
	TickerMoney        *out,
	GError            **error
){
	TickerDecimal difference;

	g_return_val_if_fail(a != NULL && b != NULL && out != NULL, FALSE);

	if (!same_currency(a, b, error) ||
	    !ticker_decimal_sub(&a->amount, &b->amount, &difference, error))
		return FALSE;
	out->amount = difference;
	memcpy(out->currency, a->currency, 4);
	return TRUE;
}

/**
 * ticker_money_scale:
 * @self: an amount, e.g. a price per share
 * @factor: a plain number, e.g. a share quantity
 * @out: (out caller-allocates): @self * @factor in the same currency
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Multiplies an amount by a number, rounding half-even to six places.
 *
 * Returns: %FALSE on overflow
 */
gboolean
ticker_money_scale(
	const TickerMoney    *self,
	const TickerDecimal  *factor,
	TickerMoney          *out,
	GError              **error
){
	TickerDecimal product;

	g_return_val_if_fail(self != NULL && factor != NULL && out != NULL, FALSE);

	if (!ticker_decimal_mul(&self->amount, factor, &product, error))
		return FALSE;
	out->amount = product;
	memcpy(out->currency, self->currency, 4);
	return TRUE;
}

/**
 * ticker_money_compare:
 * @a: an amount
 * @b: an amount
 * @error: return location for a %TICKER_ERROR_CURRENCY_MISMATCH error
 *
 * Orders two amounts of one currency. Amounts of different currencies
 * have no order; that is reported and 0 returned.
 *
 * Returns: negative, zero or positive
 */
gint
ticker_money_compare(
	const TickerMoney  *a,
	const TickerMoney  *b,
	GError            **error
){
	g_return_val_if_fail(a != NULL && b != NULL, 0);

	if (!same_currency(a, b, error))
		return 0;
	return ticker_decimal_compare(&a->amount, &b->amount);
}

/**
 * ticker_currency_symbol:
 * @code: a currency code
 *
 * The usual symbol of a currency, for display.
 *
 * Returns: (transfer none) (nullable): the symbol, or %NULL when there is
 *   no unambiguous one (the code is shown instead)
 */
const gchar *
ticker_currency_symbol(
	const gchar *code
){
	static const struct {
		const gchar *code;
		const gchar *symbol;
	} symbols[] = {
		{ "USD", "$" }, { "EUR", "€" }, { "GBP", "£" }, { "JPY", "¥" },
		{ "INR", "₹" }, { "KRW", "₩" }, { "CHF", "CHF " }, { "CAD", "C$" },
		{ "AUD", "A$" }
	};
	guint i;

	if (code == NULL)
		return NULL;
	for (i = 0; i < G_N_ELEMENTS(symbols); i++)
		if (strcmp(symbols[i].code, code) == 0)
			return symbols[i].symbol;
	return NULL;
}

/**
 * ticker_money_format:
 * @self: an amount
 * @places: fractional digits to show
 *
 * Text for display with grouping and the currency's symbol: "$1,234.50",
 * "-$12.00"; a currency without a symbol is written after the number,
 * "1,234.50 SEK".
 *
 * Returns: (transfer full): the text
 */
gchar *
ticker_money_format(
	const TickerMoney *self,
	guint              places
){
	g_autofree gchar *number = NULL;
	const gchar *symbol;

	g_return_val_if_fail(self != NULL, NULL);

	number = ticker_decimal_format(&self->amount, places, TRUE);
	symbol = ticker_currency_symbol(self->currency);
	if (symbol == NULL)
		return g_strdup_printf("%s %s", number, self->currency);
	if (number[0] == '-')
		return g_strdup_printf("-%s%s", symbol, number + 1);
	return g_strdup_printf("%s%s", symbol, number);
}
