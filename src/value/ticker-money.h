/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-money.h - an exact amount in a currency.
 *
 * Arithmetic between amounts refuses to mix currencies: converting needs
 * an exchange rate and a date, which is a decision, not an accident.
 */

#ifndef TICKER_MONEY_H
#define TICKER_MONEY_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "ticker-decimal.h"

G_BEGIN_DECLS

/**
 * TickerMoney:
 * @amount: the amount
 * @currency: the ISO 4217 code, three upper-case letters and a NUL
 *
 * An exact amount of a currency. Like #TickerDecimal it is a plain value
 * type; the boxed type exists for collections and bindings.
 */
typedef struct
{
	TickerDecimal amount;
	gchar         currency[4];
} TickerMoney;

GType
ticker_money_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_MONEY (ticker_money_get_type())

TickerMoney *
ticker_money_copy(
	const TickerMoney *self
);

void
ticker_money_free(
	TickerMoney *self
);

gboolean
ticker_currency_is_valid(
	const gchar *code
);

gboolean
ticker_money_init(
	TickerMoney          *self,
	const TickerDecimal  *amount,
	const gchar          *currency,
	GError              **error
);

gboolean
ticker_money_parse(
	TickerMoney  *self,
	const gchar  *text,
	const gchar  *currency,
	GError      **error
);

gboolean
ticker_money_add(
	const TickerMoney  *a,
	const TickerMoney  *b,
	TickerMoney        *out,
	GError            **error
);

gboolean
ticker_money_sub(
	const TickerMoney  *a,
	const TickerMoney  *b,
	TickerMoney        *out,
	GError            **error
);

gboolean
ticker_money_scale(
	const TickerMoney    *self,
	const TickerDecimal  *factor,
	TickerMoney          *out,
	GError              **error
);

gint
ticker_money_compare(
	const TickerMoney  *a,
	const TickerMoney  *b,
	GError            **error
);

gchar *
ticker_money_format(
	const TickerMoney *self,
	guint              places
);

const gchar *
ticker_currency_symbol(
	const gchar *code
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerMoney, ticker_money_free)

G_END_DECLS

#endif /* TICKER_MONEY_H */
