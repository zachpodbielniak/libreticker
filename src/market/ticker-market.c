/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market.c - market data records.
 *
 * The records are boxed with atomic reference counts, so a provider, the
 * store cache and several views can share one without copying.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerBarInterval, ticker_bar_interval,
	G_DEFINE_ENUM_VALUE(TICKER_BAR_INTERVAL_DAY, "day"),
	G_DEFINE_ENUM_VALUE(TICKER_BAR_INTERVAL_WEEK, "week"),
	G_DEFINE_ENUM_VALUE(TICKER_BAR_INTERVAL_MONTH, "month"))

G_DEFINE_ENUM_TYPE(TickerDividendFrequency, ticker_dividend_frequency,
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_UNKNOWN, "unknown"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_WEEKLY, "weekly"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_MONTHLY, "monthly"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_QUARTERLY, "quarterly"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL, "semi-annual"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_ANNUAL, "annual"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_FREQUENCY_IRREGULAR, "irregular"))

G_DEFINE_ENUM_TYPE(TickerDividendKind, ticker_dividend_kind,
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_KIND_REGULAR, "regular"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_KIND_SPECIAL, "special"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_KIND_RETURN_OF_CAPITAL, "return-of-capital"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_KIND_CAPITAL_GAIN, "capital-gain"),
	G_DEFINE_ENUM_VALUE(TICKER_DIVIDEND_KIND_LIQUIDATING, "liquidating"))

/*
 * set_currency:
 * Copies a currency code into a 4-byte field; anything malformed becomes
 * "USD" with a warning, since records are built by trusted code.
 */
static void
set_currency(
	gchar       *field,
	const gchar *currency
){
	if (currency == NULL)
		currency = "USD";
	if (!ticker_currency_is_valid(currency)) {
		g_warning("ignoring malformed currency code '%s'", currency);
		currency = "USD";
	}
	memcpy(field, currency, 4);
}

/**
 * ticker_dividend_frequency_per_year:
 * @frequency: a frequency
 *
 * Payments a year on the schedule.
 *
 * Returns: 52, 12, 4, 2 or 1, or 0 for an unknown or irregular schedule
 */
guint
ticker_dividend_frequency_per_year(
	TickerDividendFrequency frequency
){
	switch (frequency) {
	case TICKER_DIVIDEND_FREQUENCY_WEEKLY:
		return 52;
	case TICKER_DIVIDEND_FREQUENCY_MONTHLY:
		return 12;
	case TICKER_DIVIDEND_FREQUENCY_QUARTERLY:
		return 4;
	case TICKER_DIVIDEND_FREQUENCY_SEMI_ANNUAL:
		return 2;
	case TICKER_DIVIDEND_FREQUENCY_ANNUAL:
		return 1;
	case TICKER_DIVIDEND_FREQUENCY_UNKNOWN:
	case TICKER_DIVIDEND_FREQUENCY_IRREGULAR:
		return 0;
	}
	return 0;
}

/* ---------------------------------------------------------------------------
 * TickerQuote
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerQuote, ticker_quote, ticker_quote_ref, ticker_quote_unref)

/**
 * ticker_quote_new:
 * @symbol: the symbol
 * @currency: (nullable): the quote currency; %NULL means "USD"
 * @price: the last price
 *
 * A quote with only its price known; fill the other fields before sharing
 * it. @fetched_at is set to now.
 *
 * Returns: (transfer full): the quote
 */
TickerQuote *
ticker_quote_new(
	const gchar         *symbol,
	const gchar         *currency,
	const TickerDecimal *price
){
	TickerQuote *self;

	g_return_val_if_fail(symbol != NULL && price != NULL, NULL);

	self = g_new0(TickerQuote, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	set_currency(self->currency, currency);
	self->price = *price;
	self->volume = -1;
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_quote_ref:
 * @self: a quote
 *
 * Returns: (transfer full): @self
 */
TickerQuote *
ticker_quote_ref(
	TickerQuote *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_quote_unref:
 * @self: (transfer full) (nullable): a quote
 *
 * Drops a reference.
 */
void
ticker_quote_unref(
	TickerQuote *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_quote_set_provider:
 * @self: a quote
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the quote.
 */
void
ticker_quote_set_provider(
	TickerQuote *self,
	const gchar *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/**
 * ticker_quote_get_change:
 * @self: a quote
 * @change: (out caller-allocates) (optional): price minus previous close
 * @percent: (out) (optional): the change as a fraction of the previous close
 *
 * The session's change.
 *
 * Returns: %FALSE when the previous close is unknown or zero
 */
gboolean
ticker_quote_get_change(
	const TickerQuote *self,
	TickerDecimal     *change,
	gdouble           *percent
){
	TickerDecimal delta;

	g_return_val_if_fail(self != NULL, FALSE);

	if (!self->has_previous_close || self->previous_close.units == 0)
		return FALSE;
	if (!ticker_decimal_sub(&self->price, &self->previous_close, &delta, NULL))
		return FALSE;
	if (change != NULL)
		*change = delta;
	if (percent != NULL)
		*percent = (gdouble)delta.units / (gdouble)self->previous_close.units;
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * TickerBar and TickerBarSeries
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerBar, ticker_bar, ticker_bar_copy, ticker_bar_free)

/**
 * ticker_bar_copy:
 * @self: a bar
 *
 * Returns: (transfer full): a heap copy
 */
TickerBar *
ticker_bar_copy(
	const TickerBar *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return g_memdup2(self, sizeof *self);
}

/**
 * ticker_bar_free:
 * @self: (nullable): a heap bar
 *
 * Frees a heap bar.
 */
void
ticker_bar_free(
	TickerBar *self
){
	g_free(self);
}

G_DEFINE_BOXED_TYPE(TickerBarSeries, ticker_bar_series, ticker_bar_series_ref,
	ticker_bar_series_unref)

/**
 * ticker_bar_series_new:
 * @symbol: the symbol
 * @currency: (nullable): the price currency; %NULL means "USD"
 * @interval: the period of each bar
 *
 * An empty price history.
 *
 * Returns: (transfer full): the series
 */
TickerBarSeries *
ticker_bar_series_new(
	const gchar       *symbol,
	const gchar       *currency,
	TickerBarInterval  interval
){
	TickerBarSeries *self;

	g_return_val_if_fail(symbol != NULL, NULL);

	self = g_new0(TickerBarSeries, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->bars = g_array_new(FALSE, FALSE, sizeof(TickerBar));
	self->symbol = g_strdup(symbol);
	set_currency(self->currency, currency);
	self->interval = interval;
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_bar_series_ref:
 * @self: a series
 *
 * Returns: (transfer full): @self
 */
TickerBarSeries *
ticker_bar_series_ref(
	TickerBarSeries *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_bar_series_unref:
 * @self: (transfer full) (nullable): a series
 *
 * Drops a reference.
 */
void
ticker_bar_series_unref(
	TickerBarSeries *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_array_unref(self->bars);
	g_free(self->symbol);
	g_free(self->provider);
	g_free(self);
}

/*
 * bar_search:
 * The index of the first bar on or after @day (a lower bound).
 */
static guint
bar_search(
	const TickerBarSeries *self,
	TickerDay              day
){
	guint low;
	guint high;

	low = 0;
	high = self->bars->len;
	while (low < high) {
		guint mid;

		mid = low + (high - low) / 2;
		if (g_array_index(self->bars, TickerBar, mid).day < day)
			low = mid + 1;
		else
			high = mid;
	}
	return low;
}

/**
 * ticker_bar_series_add:
 * @self: a series
 * @bar: a bar with a valid day
 *
 * Adds a bar in day order. A bar for a day already present replaces it,
 * so merging a refreshed tail into a cached history needs no dedupe.
 */
void
ticker_bar_series_add(
	TickerBarSeries *self,
	const TickerBar *bar
){
	guint index;

	g_return_if_fail(self != NULL && bar != NULL);
	g_return_if_fail(ticker_day_is_valid(bar->day));

	/* the common case, appending in order, is O(1) */
	if (self->bars->len == 0 ||
	    g_array_index(self->bars, TickerBar, self->bars->len - 1).day < bar->day) {
		g_array_append_val(self->bars, *bar);
		return;
	}
	index = bar_search(self, bar->day);
	if (index < self->bars->len && g_array_index(self->bars, TickerBar, index).day == bar->day)
		g_array_index(self->bars, TickerBar, index) = *bar;
	else
		g_array_insert_val(self->bars, index, *bar);
}

/**
 * ticker_bar_series_get_n_bars:
 * @self: a series
 *
 * Returns: the number of bars
 */
guint
ticker_bar_series_get_n_bars(
	const TickerBarSeries *self
){
	g_return_val_if_fail(self != NULL, 0);

	return self->bars->len;
}

/**
 * ticker_bar_series_get_bar:
 * @self: a series
 * @index: an index below ticker_bar_series_get_n_bars()
 *
 * Returns: (transfer none): the bar, owned by the series
 */
const TickerBar *
ticker_bar_series_get_bar(
	const TickerBarSeries *self,
	guint                  index
){
	g_return_val_if_fail(self != NULL, NULL);
	g_return_val_if_fail(index < self->bars->len, NULL);

	return &g_array_index(self->bars, TickerBar, index);
}

/**
 * ticker_bar_series_find:
 * @self: a series
 * @day: a day
 * @on_or_before: when no bar has @day exactly, return the latest bar
 *   before it (the price "as of" a weekend or holiday)
 *
 * Looks up the bar for @day.
 *
 * Returns: (transfer none) (nullable): the bar, or %NULL
 */
const TickerBar *
ticker_bar_series_find(
	const TickerBarSeries *self,
	TickerDay              day,
	gboolean               on_or_before
){
	guint index;

	g_return_val_if_fail(self != NULL, NULL);

	index = bar_search(self, day);
	if (index < self->bars->len && g_array_index(self->bars, TickerBar, index).day == day)
		return &g_array_index(self->bars, TickerBar, index);
	if (on_or_before && index > 0)
		return &g_array_index(self->bars, TickerBar, index - 1);
	return NULL;
}

/**
 * ticker_bar_series_set_provider:
 * @self: a series
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the series.
 */
void
ticker_bar_series_set_provider(
	TickerBarSeries *self,
	const gchar     *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/* ---------------------------------------------------------------------------
 * TickerDividend
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerDividend, ticker_dividend, ticker_dividend_ref, ticker_dividend_unref)

/**
 * ticker_dividend_new:
 * @symbol: the symbol
 * @currency: (nullable): the payment currency; %NULL means "USD"
 * @ex_day: the ex-dividend day
 * @amount: cash per share
 *
 * A regular dividend with only its ex-day and amount known; the adjusted
 * amount starts equal to @amount and the other days absent.
 *
 * Returns: (transfer full): the dividend
 */
TickerDividend *
ticker_dividend_new(
	const gchar         *symbol,
	const gchar         *currency,
	TickerDay            ex_day,
	const TickerDecimal *amount
){
	TickerDividend *self;

	g_return_val_if_fail(symbol != NULL && amount != NULL, NULL);

	self = g_new0(TickerDividend, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	set_currency(self->currency, currency);
	self->amount = *amount;
	self->adjusted_amount = *amount;
	self->declared_day = TICKER_DAY_NONE;
	self->ex_day = ex_day;
	self->record_day = TICKER_DAY_NONE;
	self->pay_day = TICKER_DAY_NONE;
	self->frequency = TICKER_DIVIDEND_FREQUENCY_UNKNOWN;
	self->kind = TICKER_DIVIDEND_KIND_REGULAR;
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_dividend_ref:
 * @self: a dividend
 *
 * Returns: (transfer full): @self
 */
TickerDividend *
ticker_dividend_ref(
	TickerDividend *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_dividend_unref:
 * @self: (transfer full) (nullable): a dividend
 *
 * Drops a reference.
 */
void
ticker_dividend_unref(
	TickerDividend *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_dividend_dup:
 * @self: a dividend
 *
 * An unshared copy, to change (a merge filling in missing days).
 *
 * Returns: (transfer full): the copy
 */
TickerDividend *
ticker_dividend_dup(
	const TickerDividend *self
){
	TickerDividend *copy;

	g_return_val_if_fail(self != NULL, NULL);

	copy = g_memdup2(self, sizeof *self);
	g_atomic_ref_count_init(&copy->ref_count);
	copy->symbol = g_strdup(self->symbol);
	copy->provider = g_strdup(self->provider);
	return copy;
}

/**
 * ticker_dividend_set_provider:
 * @self: a dividend
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the dividend.
 */
void
ticker_dividend_set_provider(
	TickerDividend *self,
	const gchar    *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/**
 * ticker_dividend_compare:
 * @a: a dividend
 * @b: a dividend
 *
 * Orders dividends by ex-day, then kind, so a regular and a special
 * dividend on one day have a stable order.
 *
 * Returns: negative, zero or positive
 */
gint
ticker_dividend_compare(
	const TickerDividend *a,
	const TickerDividend *b
){
	g_return_val_if_fail(a != NULL && b != NULL, 0);

	if (a->ex_day != b->ex_day)
		return a->ex_day < b->ex_day ? -1 : 1;
	if (a->kind != b->kind)
		return a->kind < b->kind ? -1 : 1;
	return 0;
}

/* ---------------------------------------------------------------------------
 * TickerSplit
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerSplit, ticker_split, ticker_split_ref, ticker_split_unref)

/**
 * ticker_split_new:
 * @symbol: the symbol
 * @day: the first split-adjusted trading day
 * @numerator: shares after (4 in a 4-for-1 split)
 * @denominator: shares before (1 in a 4-for-1 split)
 *
 * A split. Both sides must be positive.
 *
 * Returns: (transfer full): the split
 */
TickerSplit *
ticker_split_new(
	const gchar *symbol,
	TickerDay    day,
	guint32      numerator,
	guint32      denominator
){
	TickerSplit *self;

	g_return_val_if_fail(symbol != NULL, NULL);
	g_return_val_if_fail(numerator > 0 && denominator > 0, NULL);

	self = g_new0(TickerSplit, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->day = day;
	self->numerator = numerator;
	self->denominator = denominator;
	return self;
}

/**
 * ticker_split_ref:
 * @self: a split
 *
 * Returns: (transfer full): @self
 */
TickerSplit *
ticker_split_ref(
	TickerSplit *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_split_unref:
 * @self: (transfer full) (nullable): a split
 *
 * Drops a reference.
 */
void
ticker_split_unref(
	TickerSplit *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_split_set_provider:
 * @self: a split
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the split.
 */
void
ticker_split_set_provider(
	TickerSplit *self,
	const gchar *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/**
 * ticker_split_adjust_per_share:
 * @self: a split
 * @amount: a per-share amount (a price, a dividend) from before the split
 * @adjusted: (out caller-allocates): the amount restated per post-split share
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Restates a pre-split per-share amount: a $1.00 dividend before a 4-for-1
 * split is $0.25 per post-split share; before a 1-for-10 reverse split it
 * is $10.00.
 *
 * Returns: %FALSE on overflow
 */
gboolean
ticker_split_adjust_per_share(
	const TickerSplit    *self,
	const TickerDecimal  *amount,
	TickerDecimal        *adjusted,
	GError              **error
){
	TickerDecimal numerator;
	TickerDecimal denominator;
	TickerDecimal scaled;

	g_return_val_if_fail(self != NULL && amount != NULL && adjusted != NULL, FALSE);

	/* amount * denominator / numerator, rounded once at the end */
	if (!ticker_decimal_from_int(self->numerator, &numerator, error) ||
	    !ticker_decimal_from_int(self->denominator, &denominator, error))
		return FALSE;
	if (!ticker_decimal_mul(amount, &denominator, &scaled, error))
		return FALSE;
	return ticker_decimal_div(&scaled, &numerator, adjusted, error);
}

/* ---------------------------------------------------------------------------
 * TickerFundamentals
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerFundamentals, ticker_fundamentals, ticker_fundamentals_ref,
	ticker_fundamentals_unref)

/**
 * ticker_fundamentals_new:
 * @symbol: the symbol
 *
 * An empty snapshot.
 *
 * Returns: (transfer full): the snapshot
 */
TickerFundamentals *
ticker_fundamentals_new(
	const gchar *symbol
){
	TickerFundamentals *self;

	g_return_val_if_fail(symbol != NULL, NULL);

	self = g_new0(TickerFundamentals, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->metrics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->symbol = g_strdup(symbol);
	self->as_of = TICKER_DAY_NONE;
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_fundamentals_ref:
 * @self: a snapshot
 *
 * Returns: (transfer full): @self
 */
TickerFundamentals *
ticker_fundamentals_ref(
	TickerFundamentals *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_fundamentals_unref:
 * @self: (transfer full) (nullable): a snapshot
 *
 * Drops a reference.
 */
void
ticker_fundamentals_unref(
	TickerFundamentals *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_hash_table_unref(self->metrics);
	g_free(self->symbol);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_fundamentals_set:
 * @self: a snapshot
 * @metric: a metric name
 * @value: its value; NaN removes it, so "unknown" is never stored
 *
 * Sets one metric.
 */
void
ticker_fundamentals_set(
	TickerFundamentals *self,
	const gchar        *metric,
	gdouble             value
){
	g_return_if_fail(self != NULL && metric != NULL);

	if (!isfinite(value)) {
		g_hash_table_remove(self->metrics, metric);
		return;
	}
	g_hash_table_insert(self->metrics, g_strdup(metric), g_memdup2(&value, sizeof value));
}

/**
 * ticker_fundamentals_get:
 * @self: a snapshot
 * @metric: a metric name
 * @value: (out) (optional): its value
 *
 * Looks up one metric.
 *
 * Returns: %FALSE when the snapshot does not have it
 */
gboolean
ticker_fundamentals_get(
	const TickerFundamentals *self,
	const gchar              *metric,
	gdouble                  *value
){
	gdouble *found;

	g_return_val_if_fail(self != NULL && metric != NULL, FALSE);

	found = g_hash_table_lookup(self->metrics, metric);
	if (found == NULL)
		return FALSE;
	if (value != NULL)
		*value = *found;
	return TRUE;
}

/**
 * ticker_fundamentals_list_metrics:
 * @self: a snapshot
 *
 * The metrics present, sorted by name.
 *
 * Returns: (transfer full): the names
 */
GStrv
ticker_fundamentals_list_metrics(
	const TickerFundamentals *self
){
	g_autoptr(GPtrArray) names = NULL;
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(self != NULL, NULL);

	names = g_ptr_array_new();
	g_hash_table_iter_init(&iter, self->metrics);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup(key));
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(names, NULL);
	return (GStrv)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

/**
 * ticker_fundamentals_set_provider:
 * @self: a snapshot
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the snapshot.
 */
void
ticker_fundamentals_set_provider(
	TickerFundamentals *self,
	const gchar        *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/* ---------------------------------------------------------------------------
 * TickerMetricSeries
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerMetricSeries, ticker_metric_series, ticker_metric_series_ref,
	ticker_metric_series_unref)

/**
 * ticker_metric_series_new:
 * @symbol: the symbol
 * @metric: the metric name
 * @unit: (nullable): the unit
 *
 * An empty metric history.
 *
 * Returns: (transfer full): the series
 */
TickerMetricSeries *
ticker_metric_series_new(
	const gchar *symbol,
	const gchar *metric,
	const gchar *unit
){
	TickerMetricSeries *self;

	g_return_val_if_fail(symbol != NULL && metric != NULL, NULL);

	self = g_new0(TickerMetricSeries, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->points = g_array_new(FALSE, FALSE, sizeof(TickerMetricPoint));
	self->symbol = g_strdup(symbol);
	self->metric = g_strdup(metric);
	self->unit = g_strdup(unit);
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_metric_series_ref:
 * @self: a series
 *
 * Returns: (transfer full): @self
 */
TickerMetricSeries *
ticker_metric_series_ref(
	TickerMetricSeries *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_metric_series_unref:
 * @self: (transfer full) (nullable): a series
 *
 * Drops a reference.
 */
void
ticker_metric_series_unref(
	TickerMetricSeries *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_array_unref(self->points);
	g_free(self->symbol);
	g_free(self->metric);
	g_free(self->unit);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_metric_series_add:
 * @self: a series
 * @point: a point with a valid period end
 *
 * Adds a point in period order. A point for a period already present (same
 * end and fiscal period) replaces it: a later filing restates a value.
 */
void
ticker_metric_series_add(
	TickerMetricSeries      *self,
	const TickerMetricPoint *point
){
	guint i;

	g_return_if_fail(self != NULL && point != NULL);
	g_return_if_fail(ticker_day_is_valid(point->period_end));

	for (i = self->points->len; i > 0; i--) {
		TickerMetricPoint *existing;

		existing = &g_array_index(self->points, TickerMetricPoint, i - 1);
		if (existing->period_end == point->period_end &&
		    strcmp(existing->fiscal_period, point->fiscal_period) == 0) {
			*existing = *point;
			return;
		}
		if (existing->period_end < point->period_end ||
		    (existing->period_end == point->period_end &&
		     strcmp(existing->fiscal_period, point->fiscal_period) < 0))
			break;
	}
	g_array_insert_val(self->points, i, *point);
}

/**
 * ticker_metric_series_get_n_points:
 * @self: a series
 *
 * Returns: the number of points
 */
guint
ticker_metric_series_get_n_points(
	const TickerMetricSeries *self
){
	g_return_val_if_fail(self != NULL, 0);

	return self->points->len;
}

/**
 * ticker_metric_series_get_point:
 * @self: a series
 * @index: an index below ticker_metric_series_get_n_points()
 *
 * Returns: (transfer none): the point, owned by the series
 */
const TickerMetricPoint *
ticker_metric_series_get_point(
	const TickerMetricSeries *self,
	guint                     index
){
	g_return_val_if_fail(self != NULL, NULL);
	g_return_val_if_fail(index < self->points->len, NULL);

	return &g_array_index(self->points, TickerMetricPoint, index);
}

/**
 * ticker_metric_series_set_provider:
 * @self: a series
 * @provider: (nullable): the provider name
 *
 * Records which provider supplied the series.
 */
void
ticker_metric_series_set_provider(
	TickerMetricSeries *self,
	const gchar        *provider
){
	g_return_if_fail(self != NULL);

	g_free(self->provider);
	self->provider = g_strdup(provider);
}

/* ---------------------------------------------------------------------------
 * TickerProfile
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerProfile, ticker_profile, ticker_profile_ref, ticker_profile_unref)

/**
 * ticker_profile_new:
 * @symbol: the symbol
 * @kind: what the instrument is
 *
 * A profile with only the symbol and kind known; currency "USD".
 *
 * Returns: (transfer full): the profile
 */
TickerProfile *
ticker_profile_new(
	const gchar          *symbol,
	TickerInstrumentKind  kind
){
	TickerProfile *self;

	g_return_val_if_fail(symbol != NULL, NULL);

	self = g_new0(TickerProfile, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->kind = kind;
	self->fund_kind = TICKER_FUND_KIND_ETF;
	set_currency(self->currency, "USD");
	self->fetched_at = g_get_real_time();
	return self;
}

/**
 * ticker_profile_ref:
 * @self: a profile
 *
 * Returns: (transfer full): @self
 */
TickerProfile *
ticker_profile_ref(
	TickerProfile *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_profile_unref:
 * @self: (transfer full) (nullable): a profile
 *
 * Drops a reference.
 */
void
ticker_profile_unref(
	TickerProfile *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->name);
	g_free(self->exchange);
	g_free(self->sector);
	g_free(self->industry);
	g_free(self->country);
	g_free(self->description);
	g_free(self->website);
	g_free(self->cik);
	g_free(self->cusip);
	g_free(self->isin);
	g_free(self->provider);
	g_free(self);
}

/**
 * ticker_profile_set_string:
 * @self: a profile
 * @field: a string field: "name", "exchange", "currency", "sector",
 *   "industry", "country", "description", "website", "cik", "cusip",
 *   "isin" or "provider"
 * @value: (nullable): the value; an empty string is stored as %NULL
 *
 * Sets a string field by name, which keeps provider parsers table-driven.
 * An unknown field name is a programming error.
 */
void
ticker_profile_set_string(
	TickerProfile *self,
	const gchar   *field,
	const gchar   *value
){
	gchar **slot;

	g_return_if_fail(self != NULL && field != NULL);

	if (strcmp(field, "currency") == 0) {
		if (value != NULL && ticker_currency_is_valid(value))
			memcpy(self->currency, value, 4);
		return;
	}
	slot = NULL;
	if (strcmp(field, "name") == 0)
		slot = &self->name;
	else if (strcmp(field, "exchange") == 0)
		slot = &self->exchange;
	else if (strcmp(field, "sector") == 0)
		slot = &self->sector;
	else if (strcmp(field, "industry") == 0)
		slot = &self->industry;
	else if (strcmp(field, "country") == 0)
		slot = &self->country;
	else if (strcmp(field, "description") == 0)
		slot = &self->description;
	else if (strcmp(field, "website") == 0)
		slot = &self->website;
	else if (strcmp(field, "cik") == 0)
		slot = &self->cik;
	else if (strcmp(field, "cusip") == 0)
		slot = &self->cusip;
	else if (strcmp(field, "isin") == 0)
		slot = &self->isin;
	else if (strcmp(field, "provider") == 0)
		slot = &self->provider;
	g_return_if_fail(slot != NULL);

	g_free(*slot);
	*slot = (value != NULL && *value != '\0') ? g_strdup(value) : NULL;
}

/**
 * ticker_profile_to_instrument:
 * @self: a profile
 * @error: return location for a %TICKER_ERROR error
 *
 * The instrument the profile describes, of the type registered for its
 * kind, with its name, exchange, currency and identifiers set.
 *
 * Returns: (transfer full) (nullable): the instrument, or %NULL when the
 *   kind is not supported
 */
TickerInstrument *
ticker_profile_to_instrument(
	const TickerProfile  *self,
	GError              **error
){
	TickerInstrument *instrument;

	g_return_val_if_fail(self != NULL, NULL);

	instrument = ticker_instrument_new(self->kind, self->symbol, error);
	if (instrument == NULL)
		return NULL;
	g_object_set(instrument,
		"name", self->name,
		"exchange", self->exchange,
		"currency", self->currency,
		"cik", self->cik,
		"cusip", self->cusip,
		"isin", self->isin,
		NULL);
	if (TICKER_IS_FUND(instrument))
		ticker_fund_set_fund_kind(TICKER_FUND(instrument), self->fund_kind);
	return instrument;
}

/* ---------------------------------------------------------------------------
 * TickerSearchHit
 * ------------------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(TickerSearchHit, ticker_search_hit, ticker_search_hit_ref,
	ticker_search_hit_unref)

/**
 * ticker_search_hit_new:
 * @symbol: the symbol
 * @name: (nullable): the name
 * @kind: what the instrument is
 * @score: relevance, clamped to 0 to 1
 *
 * A search result.
 *
 * Returns: (transfer full): the hit
 */
TickerSearchHit *
ticker_search_hit_new(
	const gchar          *symbol,
	const gchar          *name,
	TickerInstrumentKind  kind,
	gdouble               score
){
	TickerSearchHit *self;

	g_return_val_if_fail(symbol != NULL, NULL);

	self = g_new0(TickerSearchHit, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->name = g_strdup(name);
	self->kind = kind;
	self->score = isfinite(score) ? CLAMP(score, 0.0, 1.0) : 0.0;
	return self;
}

/**
 * ticker_search_hit_ref:
 * @self: a hit
 *
 * Returns: (transfer full): @self
 */
TickerSearchHit *
ticker_search_hit_ref(
	TickerSearchHit *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_search_hit_unref:
 * @self: (transfer full) (nullable): a hit
 *
 * Drops a reference.
 */
void
ticker_search_hit_unref(
	TickerSearchHit *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_free(self->name);
	g_free(self->exchange);
	g_free(self->provider);
	g_free(self);
}
