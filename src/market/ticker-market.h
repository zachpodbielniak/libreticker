/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market.h - market data: quotes, price bars, dividends, splits,
 * fundamentals, metric histories, profiles and search hits.
 *
 * Each is a reference-counted boxed record with public fields. A record is
 * filled in by whoever creates it (a provider, the store) and is treated
 * as immutable once it has been shared: take a copy to change one. Every
 * record carries its provenance (which provider, fetched when) so a view
 * can show where a number came from.
 */

#ifndef TICKER_MARKET_H
#define TICKER_MARKET_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../value/ticker-day.h"
#include "../value/ticker-decimal.h"
#include "../instrument/ticker-instruments.h"

G_BEGIN_DECLS

/* ---------------------------------------------------------------------------
 * Enumerations
 * ------------------------------------------------------------------------- */

/**
 * TickerBarInterval:
 * @TICKER_BAR_INTERVAL_DAY: one bar per trading day
 * @TICKER_BAR_INTERVAL_WEEK: one bar per week
 * @TICKER_BAR_INTERVAL_MONTH: one bar per month
 *
 * The period one price bar covers.
 */
typedef enum
{
	TICKER_BAR_INTERVAL_DAY = 0,
	TICKER_BAR_INTERVAL_WEEK,
	TICKER_BAR_INTERVAL_MONTH
} TickerBarInterval;

GType
ticker_bar_interval_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_BAR_INTERVAL (ticker_bar_interval_get_type())

/**
 * TickerDividendFrequency:
 * @TICKER_DIVIDEND_FREQUENCY_UNKNOWN: not known yet
 * @TICKER_DIVIDEND_FREQUENCY_WEEKLY: 52 payments a year
 * @TICKER_DIVIDEND_FREQUENCY_MONTHLY: 12 payments a year
 * @TICKER_DIVIDEND_FREQUENCY_QUARTERLY: 4 payments a year
 * @TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL: 2 payments a year
 * @TICKER_DIVIDEND_FREQUENCY_ANNUAL: 1 payment a year
 * @TICKER_DIVIDEND_FREQUENCY_IRREGULAR: no fixed schedule
 *
 * How often a dividend is paid.
 */
typedef enum
{
	TICKER_DIVIDEND_FREQUENCY_UNKNOWN = 0,
	TICKER_DIVIDEND_FREQUENCY_WEEKLY,
	TICKER_DIVIDEND_FREQUENCY_MONTHLY,
	TICKER_DIVIDEND_FREQUENCY_QUARTERLY,
	TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL,
	TICKER_DIVIDEND_FREQUENCY_ANNUAL,
	TICKER_DIVIDEND_FREQUENCY_IRREGULAR
} TickerDividendFrequency;

GType
ticker_dividend_frequency_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DIVIDEND_FREQUENCY (ticker_dividend_frequency_get_type())

guint
ticker_dividend_frequency_per_year(
	TickerDividendFrequency frequency
);

/**
 * TickerDividendKind:
 * @TICKER_DIVIDEND_KIND_REGULAR: an ordinary recurring dividend
 * @TICKER_DIVIDEND_KIND_SPECIAL: a one-off special dividend
 * @TICKER_DIVIDEND_KIND_RETURN_OF_CAPITAL: a return of capital (reduces cost basis)
 * @TICKER_DIVIDEND_KIND_CAPITAL_GAIN: a capital gain distribution (funds)
 * @TICKER_DIVIDEND_KIND_LIQUIDATING: a liquidating distribution
 *
 * What a distribution is. Only regular dividends count toward growth
 * streaks and forward yield.
 */
typedef enum
{
	TICKER_DIVIDEND_KIND_REGULAR = 0,
	TICKER_DIVIDEND_KIND_SPECIAL,
	TICKER_DIVIDEND_KIND_RETURN_OF_CAPITAL,
	TICKER_DIVIDEND_KIND_CAPITAL_GAIN,
	TICKER_DIVIDEND_KIND_LIQUIDATING
} TickerDividendKind;

GType
ticker_dividend_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DIVIDEND_KIND (ticker_dividend_kind_get_type())

/* ---------------------------------------------------------------------------
 * TickerQuote
 * ------------------------------------------------------------------------- */

/**
 * TickerQuote:
 * @symbol: the symbol
 * @currency: the quote currency (ISO 4217)
 * @price: the last price
 * @previous_close: the previous session's close, when @has_previous_close
 * @has_previous_close: whether @previous_close is known
 * @open: the session open, when @has_range
 * @high: the session high, when @has_range
 * @low: the session low, when @has_range
 * @has_range: whether @open, @high and @low are known
 * @volume: shares traded this session, or -1 when unknown
 * @market_time: when @price was set, microseconds since the epoch (0 unknown)
 * @provider: the provider that supplied it
 * @fetched_at: when it was fetched, microseconds since the epoch
 *
 * The latest price of a symbol.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar         *symbol;
	gchar          currency[4];
	TickerDecimal  price;
	TickerDecimal  previous_close;
	gboolean       has_previous_close;
	TickerDecimal  open;
	TickerDecimal  high;
	TickerDecimal  low;
	gboolean       has_range;
	gint64         volume;
	gint64         market_time;
	gchar         *provider;
	gint64         fetched_at;
} TickerQuote;

GType
ticker_quote_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_QUOTE (ticker_quote_get_type())

TickerQuote *
ticker_quote_new(
	const gchar         *symbol,
	const gchar         *currency,
	const TickerDecimal *price
);

TickerQuote *
ticker_quote_ref(
	TickerQuote *self
);

void
ticker_quote_unref(
	TickerQuote *self
);

void
ticker_quote_set_provider(
	TickerQuote *self,
	const gchar *provider
);

gboolean
ticker_quote_get_change(
	const TickerQuote *self,
	TickerDecimal     *change,
	gdouble           *percent
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerQuote, ticker_quote_unref)

/* ---------------------------------------------------------------------------
 * TickerBar and TickerBarSeries
 * ------------------------------------------------------------------------- */

/**
 * TickerBar:
 * @day: the first day of the period the bar covers
 * @open: the opening price
 * @high: the high
 * @low: the low
 * @close: the closing price, as traded
 * @adj_close: the close adjusted for later splits and dividends
 * @volume: shares traded, or -1 when unknown
 *
 * One period's prices. A plain value type, held in a #TickerBarSeries.
 */
typedef struct
{
	TickerDay     day;
	TickerDecimal open;
	TickerDecimal high;
	TickerDecimal low;
	TickerDecimal close;
	TickerDecimal adj_close;
	gint64        volume;
} TickerBar;

GType
ticker_bar_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_BAR (ticker_bar_get_type())

TickerBar *
ticker_bar_copy(
	const TickerBar *self
);

void
ticker_bar_free(
	TickerBar *self
);

/**
 * TickerBarSeries:
 * @symbol: the symbol
 * @currency: the price currency
 * @interval: the period of each bar
 * @provider: the provider that supplied it
 * @fetched_at: when it was fetched, microseconds since the epoch
 *
 * A price history: bars in ascending day order, one per day.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;
	GArray         *bars;

	/*< public >*/
	gchar             *symbol;
	gchar              currency[4];
	TickerBarInterval  interval;
	gchar             *provider;
	gint64             fetched_at;
} TickerBarSeries;

GType
ticker_bar_series_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_BAR_SERIES (ticker_bar_series_get_type())

TickerBarSeries *
ticker_bar_series_new(
	const gchar       *symbol,
	const gchar       *currency,
	TickerBarInterval  interval
);

TickerBarSeries *
ticker_bar_series_ref(
	TickerBarSeries *self
);

void
ticker_bar_series_unref(
	TickerBarSeries *self
);

void
ticker_bar_series_add(
	TickerBarSeries *self,
	const TickerBar *bar
);

guint
ticker_bar_series_get_n_bars(
	const TickerBarSeries *self
);

const TickerBar *
ticker_bar_series_get_bar(
	const TickerBarSeries *self,
	guint                  index
);

const TickerBar *
ticker_bar_series_find(
	const TickerBarSeries *self,
	TickerDay              day,
	gboolean               on_or_before
);

void
ticker_bar_series_set_provider(
	TickerBarSeries *self,
	const gchar     *provider
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerBarSeries, ticker_bar_series_unref)

/* ---------------------------------------------------------------------------
 * TickerDividend
 * ------------------------------------------------------------------------- */

/**
 * TickerDividend:
 * @symbol: the symbol
 * @currency: the payment currency
 * @amount: cash per share as paid at the time
 * @adjusted_amount: @amount restated for every later split, so a history
 *   compares like with like
 * @declared_day: when it was declared, or %TICKER_DAY_NONE
 * @ex_day: the ex-dividend day: own shares before it to receive the payment
 * @record_day: the record day, or %TICKER_DAY_NONE
 * @pay_day: when it is paid, or %TICKER_DAY_NONE
 * @frequency: the payment schedule, when known
 * @kind: what the distribution is
 * @provider: the provider(s) that supplied it, "+"-separated after a merge
 * @fetched_at: when it was fetched, microseconds since the epoch
 *
 * One historical (or announced) dividend payment per share.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar                   *symbol;
	gchar                    currency[4];
	TickerDecimal            amount;
	TickerDecimal            adjusted_amount;
	TickerDay                declared_day;
	TickerDay                ex_day;
	TickerDay                record_day;
	TickerDay                pay_day;
	TickerDividendFrequency  frequency;
	TickerDividendKind       kind;
	gchar                   *provider;
	gint64                   fetched_at;
} TickerDividend;

GType
ticker_dividend_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_DIVIDEND (ticker_dividend_get_type())

TickerDividend *
ticker_dividend_new(
	const gchar         *symbol,
	const gchar         *currency,
	TickerDay            ex_day,
	const TickerDecimal *amount
);

TickerDividend *
ticker_dividend_ref(
	TickerDividend *self
);

void
ticker_dividend_unref(
	TickerDividend *self
);

TickerDividend *
ticker_dividend_dup(
	const TickerDividend *self
);

void
ticker_dividend_set_provider(
	TickerDividend *self,
	const gchar    *provider
);

gint
ticker_dividend_compare(
	const TickerDividend *a,
	const TickerDividend *b
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerDividend, ticker_dividend_unref)

/* ---------------------------------------------------------------------------
 * TickerSplit
 * ------------------------------------------------------------------------- */

/**
 * TickerSplit:
 * @symbol: the symbol
 * @day: the first day the stock trades split-adjusted
 * @numerator: shares after the split
 * @denominator: shares before the split (a 1:10 reverse split is 1/10)
 * @provider: the provider that supplied it
 *
 * A stock split: each @denominator shares become @numerator shares.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar     *symbol;
	TickerDay  day;
	guint32    numerator;
	guint32    denominator;
	gchar     *provider;
} TickerSplit;

GType
ticker_split_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_SPLIT (ticker_split_get_type())

TickerSplit *
ticker_split_new(
	const gchar *symbol,
	TickerDay    day,
	guint32      numerator,
	guint32      denominator
);

TickerSplit *
ticker_split_ref(
	TickerSplit *self
);

void
ticker_split_unref(
	TickerSplit *self
);

void
ticker_split_set_provider(
	TickerSplit *self,
	const gchar *provider
);

gboolean
ticker_split_adjust_per_share(
	const TickerSplit    *self,
	const TickerDecimal  *amount,
	TickerDecimal        *adjusted,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerSplit, ticker_split_unref)

/* ---------------------------------------------------------------------------
 * TickerFundamentals
 * ------------------------------------------------------------------------- */

#define TICKER_METRIC_MARKET_CAP          "market_cap"
#define TICKER_METRIC_SHARES_OUTSTANDING  "shares_outstanding"
#define TICKER_METRIC_PE_TTM              "pe_ttm"
#define TICKER_METRIC_FORWARD_PE          "forward_pe"
#define TICKER_METRIC_EPS_TTM             "eps_ttm"
#define TICKER_METRIC_FORWARD_EPS         "forward_eps"
#define TICKER_METRIC_REVENUE_TTM         "revenue_ttm"
#define TICKER_METRIC_NET_INCOME_TTM      "net_income_ttm"
#define TICKER_METRIC_FCF_TTM             "free_cash_flow_ttm"
#define TICKER_METRIC_DIVIDEND_RATE       "dividend_rate"
#define TICKER_METRIC_DIVIDEND_YIELD      "dividend_yield"
#define TICKER_METRIC_PAYOUT_RATIO        "payout_ratio"
#define TICKER_METRIC_BETA                "beta"
#define TICKER_METRIC_BOOK_VALUE          "book_value_per_share"
#define TICKER_METRIC_PRICE_TO_BOOK       "price_to_book"
#define TICKER_METRIC_PROFIT_MARGIN       "profit_margin"
#define TICKER_METRIC_DEBT_TO_EQUITY      "debt_to_equity"
#define TICKER_METRIC_HIGH_52W            "high_52w"
#define TICKER_METRIC_LOW_52W             "low_52w"
#define TICKER_METRIC_EXPENSE_RATIO       "expense_ratio"

/**
 * TickerFundamentals:
 * @symbol: the symbol
 * @as_of: the day the figures describe, or %TICKER_DAY_NONE
 * @provider: the provider that supplied them
 * @fetched_at: when they were fetched, microseconds since the epoch
 *
 * A snapshot of fundamental metrics, by name (see the TICKER_METRIC_*
 * names). Ratios and yields are fractions: a 3.5% yield is 0.035.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount  ref_count;
	GHashTable      *metrics;

	/*< public >*/
	gchar     *symbol;
	TickerDay  as_of;
	gchar     *provider;
	gint64     fetched_at;
} TickerFundamentals;

GType
ticker_fundamentals_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_FUNDAMENTALS (ticker_fundamentals_get_type())

TickerFundamentals *
ticker_fundamentals_new(
	const gchar *symbol
);

TickerFundamentals *
ticker_fundamentals_ref(
	TickerFundamentals *self
);

void
ticker_fundamentals_unref(
	TickerFundamentals *self
);

void
ticker_fundamentals_set(
	TickerFundamentals *self,
	const gchar        *metric,
	gdouble             value
);

gboolean
ticker_fundamentals_get(
	const TickerFundamentals *self,
	const gchar              *metric,
	gdouble                  *value
);

GStrv
ticker_fundamentals_list_metrics(
	const TickerFundamentals *self
);

void
ticker_fundamentals_set_provider(
	TickerFundamentals *self,
	const gchar        *provider
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerFundamentals, ticker_fundamentals_unref)

/* ---------------------------------------------------------------------------
 * TickerMetricSeries
 * ------------------------------------------------------------------------- */

/**
 * TickerMetricPoint:
 * @period_end: the last day of the reported period
 * @fiscal_year: the fiscal year, or 0 when unknown
 * @fiscal_period: "FY", "Q1" to "Q4", or "" when unknown
 * @value: the reported value
 * @filed: when it was filed, or %TICKER_DAY_NONE
 *
 * One reported value of a metric.
 */
typedef struct
{
	TickerDay period_end;
	gint      fiscal_year;
	gchar     fiscal_period[4];
	gdouble   value;
	TickerDay filed;
} TickerMetricPoint;

/**
 * TickerMetricSeries:
 * @symbol: the symbol
 * @metric: the metric name (a TICKER_METRIC_* name or a provider's own)
 * @unit: the unit ("USD", "USD/shares", "shares", "pure")
 * @provider: the provider that supplied it
 * @fetched_at: when it was fetched, microseconds since the epoch
 *
 * The reported history of one metric (EPS, revenue, dividends declared per
 * share), in ascending period order: what forecasts are fitted to.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;
	GArray         *points;

	/*< public >*/
	gchar  *symbol;
	gchar  *metric;
	gchar  *unit;
	gchar  *provider;
	gint64  fetched_at;
} TickerMetricSeries;

GType
ticker_metric_series_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_METRIC_SERIES (ticker_metric_series_get_type())

TickerMetricSeries *
ticker_metric_series_new(
	const gchar *symbol,
	const gchar *metric,
	const gchar *unit
);

TickerMetricSeries *
ticker_metric_series_ref(
	TickerMetricSeries *self
);

void
ticker_metric_series_unref(
	TickerMetricSeries *self
);

void
ticker_metric_series_add(
	TickerMetricSeries      *self,
	const TickerMetricPoint *point
);

guint
ticker_metric_series_get_n_points(
	const TickerMetricSeries *self
);

const TickerMetricPoint *
ticker_metric_series_get_point(
	const TickerMetricSeries *self,
	guint                     index
);

void
ticker_metric_series_set_provider(
	TickerMetricSeries *self,
	const gchar        *provider
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerMetricSeries, ticker_metric_series_unref)

/* ---------------------------------------------------------------------------
 * TickerProfile
 * ------------------------------------------------------------------------- */

/**
 * TickerProfile:
 * @symbol: the symbol
 * @name: the issuer's or fund's name
 * @kind: what the instrument is
 * @fund_kind: the fund structure, for %TICKER_INSTRUMENT_KIND_FUND
 * @exchange: the listing exchange
 * @currency: the quote currency
 * @sector: the sector ("Real Estate")
 * @industry: the industry ("REIT - Retail")
 * @country: the country of domicile
 * @description: a short business description
 * @website: the issuer's website
 * @cik: the SEC Central Index Key
 * @cusip: the CUSIP
 * @isin: the ISIN
 * @provider: the provider that supplied it
 * @fetched_at: when it was fetched, microseconds since the epoch
 *
 * What a provider knows about who issues a symbol. String fields may be
 * %NULL.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar                *symbol;
	gchar                *name;
	TickerInstrumentKind  kind;
	TickerFundKind        fund_kind;
	gchar                *exchange;
	gchar                 currency[4];
	gchar                *sector;
	gchar                *industry;
	gchar                *country;
	gchar                *description;
	gchar                *website;
	gchar                *cik;
	gchar                *cusip;
	gchar                *isin;
	gchar                *provider;
	gint64                fetched_at;
} TickerProfile;

GType
ticker_profile_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PROFILE (ticker_profile_get_type())

TickerProfile *
ticker_profile_new(
	const gchar          *symbol,
	TickerInstrumentKind  kind
);

TickerProfile *
ticker_profile_ref(
	TickerProfile *self
);

void
ticker_profile_unref(
	TickerProfile *self
);

void
ticker_profile_set_string(
	TickerProfile *self,
	const gchar   *field,
	const gchar   *value
);

TickerInstrument *
ticker_profile_to_instrument(
	const TickerProfile  *self,
	GError              **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerProfile, ticker_profile_unref)

/* ---------------------------------------------------------------------------
 * TickerSearchHit
 * ------------------------------------------------------------------------- */

/**
 * TickerSearchHit:
 * @symbol: the symbol
 * @name: the name
 * @exchange: the exchange, or %NULL
 * @kind: what the instrument is
 * @score: relevance from 0 (weak) to 1 (exact)
 * @provider: the provider that found it
 *
 * One result of a symbol search.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar                *symbol;
	gchar                *name;
	gchar                *exchange;
	TickerInstrumentKind  kind;
	gdouble               score;
	gchar                *provider;
} TickerSearchHit;

GType
ticker_search_hit_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_SEARCH_HIT (ticker_search_hit_get_type())

TickerSearchHit *
ticker_search_hit_new(
	const gchar          *symbol,
	const gchar          *name,
	TickerInstrumentKind  kind,
	gdouble               score
);

TickerSearchHit *
ticker_search_hit_ref(
	TickerSearchHit *self
);

void
ticker_search_hit_unref(
	TickerSearchHit *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerSearchHit, ticker_search_hit_unref)

G_END_DECLS

#endif /* TICKER_MARKET_H */
