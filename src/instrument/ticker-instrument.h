/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-instrument.h - the abstract base of every tradable instrument.
 *
 * A TickerInstrument says what a symbol *is*: its kind, where it trades,
 * its currency and identifiers. Subclasses add what their kind needs and
 * override how a position is valued (an option's contract multiplier, a
 * future's point value). New kinds register with the kind registry, so
 * code that creates instruments from stored or imported data never names
 * a concrete type.
 */

#ifndef TICKER_INSTRUMENT_H
#define TICKER_INSTRUMENT_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../value/ticker-decimal.h"

G_BEGIN_DECLS

/**
 * TickerInstrumentKind:
 * @TICKER_INSTRUMENT_KIND_UNKNOWN: not yet classified
 * @TICKER_INSTRUMENT_KIND_EQUITY: a share of a company (common, REIT, MLP unit, BDC, ADR)
 * @TICKER_INSTRUMENT_KIND_FUND: a pooled fund (ETF, mutual fund, closed-end fund)
 * @TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT: cash and near-cash (money market, sweep, T-bill fund)
 * @TICKER_INSTRUMENT_KIND_OPTION: an option contract (#TickerOption)
 * @TICKER_INSTRUMENT_KIND_FUTURE: a futures contract (#TickerFuture)
 * @TICKER_INSTRUMENT_KIND_BOND: a bond (reserved)
 * @TICKER_INSTRUMENT_KIND_CRYPTO: a crypto asset (reserved)
 * @TICKER_INSTRUMENT_KIND_INDEX: an index, quoted but not held
 *
 * What an instrument is. Reserved kinds have no implementation yet; the
 * registry reports them as unsupported until one is registered.
 */
typedef enum
{
	TICKER_INSTRUMENT_KIND_UNKNOWN = 0,
	TICKER_INSTRUMENT_KIND_EQUITY,
	TICKER_INSTRUMENT_KIND_FUND,
	TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT,
	TICKER_INSTRUMENT_KIND_OPTION,
	TICKER_INSTRUMENT_KIND_FUTURE,
	TICKER_INSTRUMENT_KIND_BOND,
	TICKER_INSTRUMENT_KIND_CRYPTO,
	TICKER_INSTRUMENT_KIND_INDEX
} TickerInstrumentKind;

GType
ticker_instrument_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_INSTRUMENT_KIND (ticker_instrument_kind_get_type())

#define TICKER_TYPE_INSTRUMENT (ticker_instrument_get_type())

G_DECLARE_DERIVABLE_TYPE(TickerInstrument, ticker_instrument, TICKER, INSTRUMENT, GObject)

/**
 * TickerInstrumentClass:
 * @parent_class: the parent class
 * @kind: the kind every instance of the class has
 * @get_display_name: a one-line name for lists; the default is
 *   "SYMBOL - Name", or the symbol alone
 * @get_multiplier: units of the underlying one quantity represents
 *   (100 for a standard equity option); the default is 1
 * @dup_underlying_symbol: the symbol a derivative is written on; the
 *   default is %NULL (not a derivative)
 *
 * The class of instruments. A subclass sets @kind in its class_init and
 * overrides the virtual functions its kind needs.
 */
struct _TickerInstrumentClass
{
	GObjectClass parent_class;

	TickerInstrumentKind kind;

	gchar *
	(*get_display_name)(
		TickerInstrument *self
	);

	void
	(*get_multiplier)(
		TickerInstrument *self,
		TickerDecimal    *multiplier
	);

	gchar *
	(*dup_underlying_symbol)(
		TickerInstrument *self
	);

	/*< private >*/
	gpointer padding[8];
};

TickerInstrumentKind
ticker_instrument_get_kind(
	TickerInstrument *self
);

const gchar *
ticker_instrument_get_symbol(
	TickerInstrument *self
);

const gchar *
ticker_instrument_get_name(
	TickerInstrument *self
);

void
ticker_instrument_set_name(
	TickerInstrument *self,
	const gchar      *name
);

const gchar *
ticker_instrument_get_exchange(
	TickerInstrument *self
);

void
ticker_instrument_set_exchange(
	TickerInstrument *self,
	const gchar      *exchange
);

const gchar *
ticker_instrument_get_currency(
	TickerInstrument *self
);

void
ticker_instrument_set_currency(
	TickerInstrument *self,
	const gchar      *currency
);

const gchar *
ticker_instrument_get_cusip(
	TickerInstrument *self
);

const gchar *
ticker_instrument_get_isin(
	TickerInstrument *self
);

const gchar *
ticker_instrument_get_cik(
	TickerInstrument *self
);

gchar *
ticker_instrument_get_display_name(
	TickerInstrument *self
);

void
ticker_instrument_get_multiplier(
	TickerInstrument *self,
	TickerDecimal    *multiplier
);

gchar *
ticker_instrument_dup_underlying_symbol(
	TickerInstrument *self
);

gboolean
ticker_instrument_value_position(
	TickerInstrument     *self,
	const TickerDecimal  *quantity,
	const TickerDecimal  *price,
	TickerDecimal        *value,
	GError              **error
);

gboolean
ticker_symbol_is_valid(
	const gchar *symbol
);

gchar *
ticker_symbol_normalize(
	const gchar *symbol
);

/* the kind registry */

gboolean
ticker_instrument_kind_register(
	TickerInstrumentKind   kind,
	GType                  type,
	GError               **error
);

GType
ticker_instrument_kind_lookup(
	TickerInstrumentKind kind
);

TickerInstrument *
ticker_instrument_new(
	TickerInstrumentKind   kind,
	const gchar           *symbol,
	GError               **error
);

G_END_DECLS

#endif /* TICKER_INSTRUMENT_H */
