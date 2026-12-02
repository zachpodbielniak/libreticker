/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-derivatives.h - options and futures: instruments written on an
 * underlying, with a contract multiplier, their symbols, and the contract
 * specifications of common futures.
 *
 * Option symbols are OCC (OSI) symbols without padding:
 *   KO261218C00070000    KO, expiring 2026-12-18, call, strike 70.000
 * Read also as padded OCC ("KO    261218C00070000") and as brokers write
 * them ("-KO261218C70", "KO261218P62.5").
 *
 * Futures symbols carry a leading '/', as most brokers write them, so they
 * are never mistaken for a stock ticker:
 *   /ESZ26    E-mini S&P 500, December 2026     (also /ESZ2026)
 * The root must be in the contract catalog (ticker_future_spec_lookup());
 * plugins and programs can add roots with ticker_future_spec_register().
 */

#ifndef TICKER_DERIVATIVES_H
#define TICKER_DERIVATIVES_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include "ticker-instrument.h"

G_BEGIN_DECLS

/**
 * TickerOptionRight:
 * @TICKER_OPTION_CALL: the right to buy the underlying at the strike
 * @TICKER_OPTION_PUT: the right to sell it at the strike
 *
 * Which right an option gives.
 */
typedef enum
{
	TICKER_OPTION_CALL = 0,
	TICKER_OPTION_PUT
} TickerOptionRight;

GType
ticker_option_right_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_OPTION_RIGHT (ticker_option_right_get_type())

/**
 * TickerOptionStyle:
 * @TICKER_OPTION_AMERICAN: exercisable any day to expiration (US equity options)
 * @TICKER_OPTION_EUROPEAN: exercisable at expiration only (most index options)
 *
 * When an option can be exercised.
 */
typedef enum
{
	TICKER_OPTION_AMERICAN = 0,
	TICKER_OPTION_EUROPEAN
} TickerOptionStyle;

GType
ticker_option_style_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_OPTION_STYLE (ticker_option_style_get_type())

#define TICKER_TYPE_OPTION (ticker_option_get_type())
G_DECLARE_FINAL_TYPE(TickerOption, ticker_option, TICKER, OPTION, TickerInstrument)

TickerOption *
ticker_option_new(
	const gchar          *underlying,
	TickerDay             expiration,
	TickerOptionRight     right,
	const TickerDecimal  *strike,
	GError              **error
);

TickerOption *
ticker_option_new_from_symbol(
	const gchar  *symbol,
	GError      **error
);

gboolean
ticker_option_symbol_is_valid(
	const gchar *symbol
);

gchar *
ticker_option_normalize_symbol(
	const gchar  *symbol,
	GError      **error
);

const gchar *
ticker_option_get_underlying(
	TickerOption *self
);

TickerDay
ticker_option_get_expiration(
	TickerOption *self
);

TickerOptionRight
ticker_option_get_right(
	TickerOption *self
);

void
ticker_option_get_strike(
	TickerOption  *self,
	TickerDecimal *strike
);

TickerOptionStyle
ticker_option_get_style(
	TickerOption *self
);

void
ticker_option_set_style(
	TickerOption      *self,
	TickerOptionStyle  style
);

gint
ticker_option_days_to_expiration(
	TickerOption *self,
	TickerDay     today
);

gboolean
ticker_option_intrinsic_value(
	TickerOption        *self,
	const TickerDecimal *spot,
	TickerDecimal       *value
);

/**
 * TickerFutureExpiry:
 * @TICKER_FUTURE_EXPIRY_UNKNOWN: no rule known: the contract month only
 * @TICKER_FUTURE_EXPIRY_THIRD_FRIDAY: the third Friday of the contract month
 *   (equity index futures)
 *
 * How a contract's last trading day is found from its month.
 */
typedef enum
{
	TICKER_FUTURE_EXPIRY_UNKNOWN = 0,
	TICKER_FUTURE_EXPIRY_THIRD_FRIDAY
} TickerFutureExpiry;

GType
ticker_future_expiry_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FUTURE_EXPIRY (ticker_future_expiry_get_type())

/**
 * TickerFutureSpec:
 * @root: the root symbol ("ES")
 * @name: the contract's name
 * @exchange: where it trades
 * @currency: its currency
 * @multiplier: currency units per point of price (50 for ES)
 * @tick_size: the smallest price step
 * @expiry: how its last trading day is found
 *
 * A futures contract's specification.
 */
typedef struct
{
	gchar              *root;
	gchar              *name;
	gchar              *exchange;
	gchar               currency[4];
	TickerDecimal       multiplier;
	TickerDecimal       tick_size;
	TickerFutureExpiry  expiry;
} TickerFutureSpec;

GType
ticker_future_spec_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FUTURE_SPEC (ticker_future_spec_get_type())

TickerFutureSpec *
ticker_future_spec_new(
	const gchar          *root,
	const gchar          *name,
	const gchar          *exchange,
	const gchar          *currency,
	const TickerDecimal  *multiplier,
	const TickerDecimal  *tick_size,
	TickerFutureExpiry    expiry
);

TickerFutureSpec *
ticker_future_spec_copy(
	const TickerFutureSpec *self
);

void
ticker_future_spec_free(
	TickerFutureSpec *self
);

const TickerFutureSpec *
ticker_future_spec_lookup(
	const gchar *root
);

gboolean
ticker_future_spec_register(
	const TickerFutureSpec  *spec,
	GError                 **error
);

GPtrArray *
ticker_future_spec_list(
	void
);

#define TICKER_TYPE_FUTURE (ticker_future_get_type())
G_DECLARE_FINAL_TYPE(TickerFuture, ticker_future, TICKER, FUTURE, TickerInstrument)

TickerFuture *
ticker_future_new(
	const gchar  *root,
	gint          year,
	gint          month,
	GError      **error
);

TickerFuture *
ticker_future_new_from_symbol(
	const gchar  *symbol,
	GError      **error
);

gboolean
ticker_future_symbol_is_valid(
	const gchar *symbol
);

const TickerFutureSpec *
ticker_future_get_spec(
	TickerFuture *self
);

const gchar *
ticker_future_get_root(
	TickerFuture *self
);

void
ticker_future_get_contract_month(
	TickerFuture *self,
	gint         *year,
	gint         *month
);

TickerDay
ticker_future_get_last_trade_day(
	TickerFuture *self
);

gboolean
ticker_future_notional(
	TickerFuture         *self,
	const TickerDecimal  *price,
	TickerDecimal        *notional,
	GError              **error
);

gboolean
ticker_symbol_get_multiplier(
	const gchar   *symbol,
	TickerDecimal *multiplier
);

gboolean
ticker_symbol_value(
	const gchar          *symbol,
	const TickerDecimal  *quantity,
	const TickerDecimal  *price,
	TickerDecimal        *value,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerFutureSpec, ticker_future_spec_free)

G_END_DECLS

#endif /* TICKER_DERIVATIVES_H */
