/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-instruments.c - the instrument kinds libticker implements.
 *
 * Equities, cash equivalents and indices need nothing beyond the base
 * class; they exist as types so code can ask what something is, and so a
 * stored kind round-trips. Funds add their structure and expense ratio.
 */

#include <math.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerFundKind, ticker_fund_kind,
	G_DEFINE_ENUM_VALUE(TICKER_FUND_KIND_ETF, "etf"),
	G_DEFINE_ENUM_VALUE(TICKER_FUND_KIND_MUTUAL_FUND, "mutual-fund"),
	G_DEFINE_ENUM_VALUE(TICKER_FUND_KIND_CLOSED_END, "closed-end"),
	G_DEFINE_ENUM_VALUE(TICKER_FUND_KIND_OTHER, "other"))

/* ---------------------------------------------------------------------------
 * TickerEquity
 * ------------------------------------------------------------------------- */

/**
 * TickerEquity:
 *
 * A share of a company: common stock, a REIT, an MLP unit, a BDC, an ADR.
 * What kind of company it is lives in its classification tags, not in a
 * subtype, because one share can be several things at once.
 */
struct _TickerEquity
{
	TickerInstrument parent_instance;
};

G_DEFINE_FINAL_TYPE(TickerEquity, ticker_equity, TICKER_TYPE_INSTRUMENT)

static void
ticker_equity_class_init(
	TickerEquityClass *klass
){
	TICKER_INSTRUMENT_CLASS(klass)->kind = TICKER_INSTRUMENT_KIND_EQUITY;
}

static void
ticker_equity_init(
	TickerEquity *self
){
	(void)self;
}

/* ---------------------------------------------------------------------------
 * TickerFund
 * ------------------------------------------------------------------------- */

/**
 * TickerFund:
 *
 * A pooled fund: an ETF, a mutual fund or a closed-end fund.
 */
struct _TickerFund
{
	TickerInstrument parent_instance;

	TickerFundKind fund_kind;
	gdouble        expense_ratio;
};

G_DEFINE_FINAL_TYPE(TickerFund, ticker_fund, TICKER_TYPE_INSTRUMENT)

enum
{
	FUND_PROP_0,
	FUND_PROP_FUND_KIND,
	FUND_PROP_EXPENSE_RATIO,
	FUND_N_PROPS
};

static GParamSpec *fund_properties[FUND_N_PROPS];

static void
ticker_fund_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	TickerFund *self;

	self = TICKER_FUND(object);
	switch (prop_id) {
	case FUND_PROP_FUND_KIND:
		g_value_set_enum(value, self->fund_kind);
		break;
	case FUND_PROP_EXPENSE_RATIO:
		g_value_set_double(value, self->expense_ratio);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
ticker_fund_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	TickerFund *self;

	self = TICKER_FUND(object);
	switch (prop_id) {
	case FUND_PROP_FUND_KIND:
		ticker_fund_set_fund_kind(self, g_value_get_enum(value));
		break;
	case FUND_PROP_EXPENSE_RATIO:
		ticker_fund_set_expense_ratio(self, g_value_get_double(value));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
ticker_fund_class_init(
	TickerFundClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->get_property = ticker_fund_get_property;
	object_class->set_property = ticker_fund_set_property;
	TICKER_INSTRUMENT_CLASS(klass)->kind = TICKER_INSTRUMENT_KIND_FUND;

	/**
	 * TickerFund:fund-kind:
	 *
	 * The fund's structure.
	 */
	fund_properties[FUND_PROP_FUND_KIND] = g_param_spec_enum("fund-kind", "Fund kind",
		"The fund's structure", TICKER_TYPE_FUND_KIND, TICKER_FUND_KIND_ETF,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerFund:expense-ratio:
	 *
	 * The annual expense ratio as a fraction (0.0006 for 0.06%), or -1
	 * when unknown.
	 */
	fund_properties[FUND_PROP_EXPENSE_RATIO] = g_param_spec_double("expense-ratio",
		"Expense ratio", "The annual expense ratio as a fraction, -1 when unknown",
		-1.0, 1.0, -1.0,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	g_object_class_install_properties(object_class, FUND_N_PROPS, fund_properties);
}

static void
ticker_fund_init(
	TickerFund *self
){
	self->fund_kind = TICKER_FUND_KIND_ETF;
	self->expense_ratio = -1.0;
}

/**
 * ticker_fund_get_fund_kind:
 * @self: a fund
 *
 * Returns: the fund's structure
 */
TickerFundKind
ticker_fund_get_fund_kind(
	TickerFund *self
){
	g_return_val_if_fail(TICKER_IS_FUND(self), TICKER_FUND_KIND_OTHER);

	return self->fund_kind;
}

/**
 * ticker_fund_set_fund_kind:
 * @self: a fund
 * @fund_kind: the fund's structure
 *
 * Sets #TickerFund:fund-kind.
 */
void
ticker_fund_set_fund_kind(
	TickerFund     *self,
	TickerFundKind  fund_kind
){
	g_return_if_fail(TICKER_IS_FUND(self));

	if (self->fund_kind == fund_kind)
		return;
	self->fund_kind = fund_kind;
	g_object_notify_by_pspec(G_OBJECT(self), fund_properties[FUND_PROP_FUND_KIND]);
}

/**
 * ticker_fund_get_expense_ratio:
 * @self: a fund
 *
 * Returns: the expense ratio as a fraction, or -1 when unknown
 */
gdouble
ticker_fund_get_expense_ratio(
	TickerFund *self
){
	g_return_val_if_fail(TICKER_IS_FUND(self), -1.0);

	return self->expense_ratio;
}

/**
 * ticker_fund_set_expense_ratio:
 * @self: a fund
 * @expense_ratio: the expense ratio as a fraction (0 to 1), or a
 *   negative value or NaN for unknown
 *
 * Sets #TickerFund:expense-ratio.
 */
void
ticker_fund_set_expense_ratio(
	TickerFund *self,
	gdouble     expense_ratio
){
	g_return_if_fail(TICKER_IS_FUND(self));

	/* every "unknown" spelling is stored as -1 */
	if (isnan(expense_ratio) || expense_ratio < 0.0)
		expense_ratio = -1.0;
	if (expense_ratio > 1.0)
		expense_ratio = 1.0;
	if (self->expense_ratio == expense_ratio)
		return;
	self->expense_ratio = expense_ratio;
	g_object_notify_by_pspec(G_OBJECT(self), fund_properties[FUND_PROP_EXPENSE_RATIO]);
}

/* ---------------------------------------------------------------------------
 * TickerCashEquivalent
 * ------------------------------------------------------------------------- */

/**
 * TickerCashEquivalent:
 *
 * Cash and near-cash: a money-market fund, a brokerage sweep (SPAXX,
 * FDRXX), a Treasury-bill fund. Strategies count it as the cash sleeve.
 */
struct _TickerCashEquivalent
{
	TickerInstrument parent_instance;
};

G_DEFINE_FINAL_TYPE(TickerCashEquivalent, ticker_cash_equivalent, TICKER_TYPE_INSTRUMENT)

static void
ticker_cash_equivalent_class_init(
	TickerCashEquivalentClass *klass
){
	TICKER_INSTRUMENT_CLASS(klass)->kind = TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT;
}

static void
ticker_cash_equivalent_init(
	TickerCashEquivalent *self
){
	(void)self;
}

/* ---------------------------------------------------------------------------
 * TickerIndex
 * ------------------------------------------------------------------------- */

/**
 * TickerIndex:
 *
 * A market index ("^GSPC"): quoted and charted as a benchmark, never held.
 */
struct _TickerIndex
{
	TickerInstrument parent_instance;
};

G_DEFINE_FINAL_TYPE(TickerIndex, ticker_index, TICKER_TYPE_INSTRUMENT)

static void
ticker_index_class_init(
	TickerIndexClass *klass
){
	TICKER_INSTRUMENT_CLASS(klass)->kind = TICKER_INSTRUMENT_KIND_INDEX;
}

static void
ticker_index_init(
	TickerIndex *self
){
	(void)self;
}
