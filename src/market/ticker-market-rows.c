/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-market-rows.c - market records as LQL rows.
 *
 * Amounts become LQL doubles and days midnight-UTC timestamps: values
 * LQL can filter, sort, summarize and chart. The exact values stay in
 * the store; these rows are for querying and presentation.
 */

#include <math.h>

#include "ticker-market-rows-private.h"
#include "../config/ticker-yaml-private.h"

LqlValue *
ticker_rows_decimal(
	const TickerDecimal *value
){
	return lql_value_new_double(ticker_decimal_to_double(value));
}

LqlValue *
ticker_rows_day(
	TickerDay day
){
	if (!ticker_day_is_valid(day))
		return lql_value_new_null();
	return lql_value_new_timestamp(ticker_day_to_unix_usec(day));
}

LqlValue *
ticker_rows_string(
	const gchar *text
){
	return text != NULL ? lql_value_new_string(text) : lql_value_new_null();
}

/* ---------------------------------------------------------------------------
 * Quotes
 * ------------------------------------------------------------------------- */

void
ticker_rows_quote_columns(
	LqlTable *table
){
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "change", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "change_pct", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "previous_close", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "open", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "high", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "low", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "volume", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "currency", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "time", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_quote(
	const TickerQuote *quote
){
	LqlRecord *row;
	TickerDecimal change;
	gdouble percent;
	gboolean have_change;

	have_change = ticker_quote_get_change(quote, &change, &percent);
	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string(quote->symbol));
	lql_record_take(row, "price", ticker_rows_decimal(&quote->price));
	lql_record_take(row, "change", have_change ? ticker_rows_decimal(&change) : lql_value_new_null());
	/* a percentage rounded to hundredths, as people read it */
	lql_record_take(row, "change_pct", have_change ?
		lql_value_new_double(round(percent * 10000.0) / 100.0) : lql_value_new_null());
	lql_record_take(row, "previous_close", quote->has_previous_close ?
		ticker_rows_decimal(&quote->previous_close) : lql_value_new_null());
	lql_record_take(row, "open", quote->has_range ? ticker_rows_decimal(&quote->open) :
		lql_value_new_null());
	lql_record_take(row, "high", quote->has_range ? ticker_rows_decimal(&quote->high) :
		lql_value_new_null());
	lql_record_take(row, "low", quote->has_range ? ticker_rows_decimal(&quote->low) :
		lql_value_new_null());
	lql_record_take(row, "volume", quote->volume >= 0 ? lql_value_new_int(quote->volume) :
		lql_value_new_null());
	lql_record_take(row, "currency", lql_value_new_string(quote->currency));
	lql_record_take(row, "time", quote->market_time != 0 ?
		lql_value_new_timestamp(quote->market_time) : lql_value_new_null());
	lql_record_take(row, "provider", ticker_rows_string(quote->provider));
	return row;
}

/* ---------------------------------------------------------------------------
 * Bars
 * ------------------------------------------------------------------------- */

void
ticker_rows_bar_columns(
	LqlTable *table,
	gboolean  with_symbol
){
	if (with_symbol)
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "open", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "high", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "low", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "close", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "adj_close", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "volume", LQL_VALUE_TYPE_INT);
}

LqlRecord *
ticker_rows_bar(
	const gchar     *symbol,
	const TickerBar *bar
){
	LqlRecord *row;

	row = lql_record_new();
	if (symbol != NULL)
		lql_record_take(row, "symbol", lql_value_new_string(symbol));
	lql_record_take(row, "date", ticker_rows_day(bar->day));
	lql_record_take(row, "open", ticker_rows_decimal(&bar->open));
	lql_record_take(row, "high", ticker_rows_decimal(&bar->high));
	lql_record_take(row, "low", ticker_rows_decimal(&bar->low));
	lql_record_take(row, "close", ticker_rows_decimal(&bar->close));
	lql_record_take(row, "adj_close", ticker_rows_decimal(&bar->adj_close));
	lql_record_take(row, "volume", bar->volume >= 0 ? lql_value_new_int(bar->volume) :
		lql_value_new_null());
	return row;
}

/* ---------------------------------------------------------------------------
 * Dividends
 * ------------------------------------------------------------------------- */

void
ticker_rows_dividend_columns(
	LqlTable *table,
	gboolean  with_symbol
){
	if (with_symbol)
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "ex_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "pay_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "amount", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "adjusted", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "frequency", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "record_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "declared_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_dividend(
	const TickerDividend *d,
	gboolean              with_symbol
){
	LqlRecord *row;

	row = lql_record_new();
	if (with_symbol)
		lql_record_take(row, "symbol", lql_value_new_string(d->symbol));
	lql_record_take(row, "ex_date", ticker_rows_day(d->ex_day));
	lql_record_take(row, "pay_date", ticker_rows_day(d->pay_day));
	lql_record_take(row, "amount", ticker_rows_decimal(&d->amount));
	lql_record_take(row, "adjusted", ticker_rows_decimal(&d->adjusted_amount));
	lql_record_take(row, "kind", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_DIVIDEND_KIND, d->kind)));
	lql_record_take(row, "frequency", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_DIVIDEND_FREQUENCY, d->frequency)));
	lql_record_take(row, "record_date", ticker_rows_day(d->record_day));
	lql_record_take(row, "declared_date", ticker_rows_day(d->declared_day));
	lql_record_take(row, "provider", ticker_rows_string(d->provider));
	return row;
}

/* ---------------------------------------------------------------------------
 * Splits
 * ------------------------------------------------------------------------- */

void
ticker_rows_split_columns(
	LqlTable *table,
	gboolean  with_symbol
){
	if (with_symbol)
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "ratio", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "factor", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_split(
	const TickerSplit *split,
	gboolean           with_symbol
){
	LqlRecord *row;

	row = lql_record_new();
	if (with_symbol)
		lql_record_take(row, "symbol", lql_value_new_string(split->symbol));
	lql_record_take(row, "date", ticker_rows_day(split->day));
	lql_record_take(row, "ratio", lql_value_new_string_take(g_strdup_printf("%u:%u",
		split->numerator, split->denominator)));
	lql_record_take(row, "factor", lql_value_new_double((gdouble)split->numerator /
		(gdouble)split->denominator));
	lql_record_take(row, "provider", ticker_rows_string(split->provider));
	return row;
}

/* ---------------------------------------------------------------------------
 * Metric histories
 * ------------------------------------------------------------------------- */

void
ticker_rows_metric_columns(
	LqlTable *table,
	gboolean  with_symbol
){
	if (with_symbol) {
		lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "metric", LQL_VALUE_TYPE_STRING);
	}
	lql_table_add_column(table, "period_end", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "fiscal_year", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "period", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "unit", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "filed", LQL_VALUE_TYPE_TIMESTAMP);
}

LqlRecord *
ticker_rows_metric(
	const TickerMetricSeries *series,
	const TickerMetricPoint  *point,
	gboolean                  with_symbol
){
	LqlRecord *row;

	row = lql_record_new();
	if (with_symbol) {
		lql_record_take(row, "symbol", lql_value_new_string(series->symbol));
		lql_record_take(row, "metric", lql_value_new_string(series->metric));
	}
	lql_record_take(row, "period_end", ticker_rows_day(point->period_end));
	lql_record_take(row, "fiscal_year", point->fiscal_year != 0 ?
		lql_value_new_int(point->fiscal_year) : lql_value_new_null());
	lql_record_take(row, "period", lql_value_new_string(point->fiscal_period));
	lql_record_take(row, "value", lql_value_new_double(point->value));
	lql_record_take(row, "unit", ticker_rows_string(series->unit));
	lql_record_take(row, "filed", ticker_rows_day(point->filed));
	return row;
}

/* ---------------------------------------------------------------------------
 * Fundamentals and profiles
 * ------------------------------------------------------------------------- */

LqlRecord *
ticker_rows_fundamentals(
	const TickerFundamentals *fundamentals
){
	g_auto(GStrv) metrics = NULL;
	LqlRecord *row;
	guint i;

	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string(fundamentals->symbol));
	lql_record_take(row, "as_of", ticker_rows_day(fundamentals->as_of));
	metrics = ticker_fundamentals_list_metrics(fundamentals);
	for (i = 0; metrics[i] != NULL; i++) {
		gdouble value;

		ticker_fundamentals_get(fundamentals, metrics[i], &value);
		lql_record_take(row, metrics[i], lql_value_new_double(value));
	}
	lql_record_take(row, "provider", ticker_rows_string(fundamentals->provider));
	return row;
}

void
ticker_rows_profile_columns(
	LqlTable *table
){
	static const gchar *names[] = {
		"symbol", "name", "kind", "fund_kind", "exchange", "currency", "sector", "industry",
		"country", "cik", "cusip", "isin", "website", "description", "provider"
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(names); i++)
		lql_table_add_column(table, names[i], LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_profile(
	const TickerProfile *profile
){
	LqlRecord *row;

	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string(profile->symbol));
	lql_record_take(row, "name", ticker_rows_string(profile->name));
	lql_record_take(row, "kind", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_INSTRUMENT_KIND, profile->kind)));
	lql_record_take(row, "fund_kind", profile->kind == TICKER_INSTRUMENT_KIND_FUND ?
		lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_FUND_KIND, profile->fund_kind)) :
		lql_value_new_null());
	lql_record_take(row, "exchange", ticker_rows_string(profile->exchange));
	lql_record_take(row, "currency", lql_value_new_string(profile->currency));
	lql_record_take(row, "sector", ticker_rows_string(profile->sector));
	lql_record_take(row, "industry", ticker_rows_string(profile->industry));
	lql_record_take(row, "country", ticker_rows_string(profile->country));
	lql_record_take(row, "cik", ticker_rows_string(profile->cik));
	lql_record_take(row, "cusip", ticker_rows_string(profile->cusip));
	lql_record_take(row, "isin", ticker_rows_string(profile->isin));
	lql_record_take(row, "website", ticker_rows_string(profile->website));
	lql_record_take(row, "description", ticker_rows_string(profile->description));
	lql_record_take(row, "provider", ticker_rows_string(profile->provider));
	return row;
}

/* ---------------------------------------------------------------------------
 * Dividend statistics
 * ------------------------------------------------------------------------- */

/* a fraction or NULL when unknown */
static LqlValue *
maybe(
	gdouble value
){
	return isfinite(value) ? lql_value_new_double(value) : lql_value_new_null();
}

void
ticker_rows_dividend_stats_columns(
	LqlTable *table
){
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "frequency", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "ttm", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "forward", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "yield", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "growth_1y", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "growth_3y", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "growth_5y", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "growth_10y", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "growth_20y", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "years_of_increases", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "years_without_cut", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "last_cut_year", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "payout_ratio", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "chowder", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "last_ex_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "last_pay_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "last_amount", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "next_ex_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "next_pay_date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "next_amount", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "next_announced", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "payments", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "first_ex_date", LQL_VALUE_TYPE_TIMESTAMP);
}

LqlRecord *
ticker_rows_dividend_stats(
	const TickerDividendStats *stats
){
	LqlRecord *row;
	gboolean paid;

	paid = stats->payments > 0;
	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string(stats->symbol));
	lql_record_take(row, "frequency", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_DIVIDEND_FREQUENCY, stats->frequency)));
	lql_record_take(row, "ttm", ticker_rows_decimal(&stats->ttm));
	lql_record_take(row, "forward", ticker_rows_decimal(&stats->forward));
	lql_record_take(row, "yield", maybe(stats->yield));
	lql_record_take(row, "growth_1y", maybe(stats->growth_1y));
	lql_record_take(row, "growth_3y", maybe(stats->growth_3y));
	lql_record_take(row, "growth_5y", maybe(stats->growth_5y));
	lql_record_take(row, "growth_10y", maybe(stats->growth_10y));
	lql_record_take(row, "growth_20y", maybe(stats->growth_20y));
	lql_record_take(row, "years_of_increases", lql_value_new_int(stats->years_of_increases));
	lql_record_take(row, "years_without_cut", lql_value_new_int(stats->years_without_cut));
	lql_record_take(row, "last_cut_year", stats->last_cut_year != 0 ? lql_value_new_int(stats->last_cut_year) :
		lql_value_new_null());
	lql_record_take(row, "payout_ratio", maybe(stats->payout_ratio));
	lql_record_take(row, "chowder", maybe(stats->chowder));
	lql_record_take(row, "last_ex_date", ticker_rows_day(stats->last_ex_day));
	lql_record_take(row, "last_pay_date", ticker_rows_day(stats->last_pay_day));
	lql_record_take(row, "last_amount", paid ? ticker_rows_decimal(&stats->last_amount) : lql_value_new_null());
	lql_record_take(row, "next_ex_date", ticker_rows_day(stats->next_ex_day));
	lql_record_take(row, "next_pay_date", ticker_rows_day(stats->next_pay_day));
	lql_record_take(row, "next_amount", ticker_day_is_valid(stats->next_ex_day) ?
		ticker_rows_decimal(&stats->next_amount) : lql_value_new_null());
	lql_record_take(row, "next_announced", lql_value_new_boolean(stats->next_announced));
	lql_record_take(row, "payments", lql_value_new_int(stats->payments));
	lql_record_take(row, "first_ex_date", ticker_rows_day(stats->first_ex_day));
	return row;
}

void
ticker_rows_ffo_columns(
	LqlTable *table
){
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "as_of", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "dividends_ttm", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "eps", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "ffo_per_share", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "affo_per_share", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "eps_payout_ratio", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "ffo_payout_ratio", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "affo_payout_ratio", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "net_income", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "depreciation", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "impairments", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "gains", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "ffo", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "capital_improvements", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "straight_line_rent", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "affo", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "shares", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "notes", LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_ffo(
	const TickerFfo *ffo
){
	g_autofree gchar *notes = NULL;
	LqlRecord *row;

	notes = g_strjoinv("; ", ffo->notes);
	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string(ffo->symbol));
	lql_record_take(row, "as_of", ticker_rows_day(ffo->as_of));
	lql_record_take(row, "dividends_ttm", maybe(ffo->dividends_ttm));
	lql_record_take(row, "eps", maybe(ffo->eps));
	lql_record_take(row, "ffo_per_share", maybe(ffo->ffo_per_share));
	lql_record_take(row, "affo_per_share", maybe(ffo->affo_per_share));
	lql_record_take(row, "eps_payout_ratio", maybe(ffo->eps_payout_ratio));
	lql_record_take(row, "ffo_payout_ratio", maybe(ffo->ffo_payout_ratio));
	lql_record_take(row, "affo_payout_ratio", maybe(ffo->affo_payout_ratio));
	lql_record_take(row, "net_income", maybe(ffo->net_income));
	lql_record_take(row, "depreciation", maybe(ffo->depreciation));
	lql_record_take(row, "impairments", maybe(ffo->impairments));
	lql_record_take(row, "gains", maybe(ffo->gains));
	lql_record_take(row, "ffo", maybe(ffo->ffo));
	lql_record_take(row, "capital_improvements", maybe(ffo->capital_improvements));
	lql_record_take(row, "straight_line_rent", maybe(ffo->straight_line_rent));
	lql_record_take(row, "affo", maybe(ffo->affo));
	lql_record_take(row, "shares", maybe(ffo->shares));
	lql_record_take(row, "notes", *notes != '\0' ? lql_value_new_string(notes) : lql_value_new_null());
	return row;
}
