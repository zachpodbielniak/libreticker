/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-derivatives.c - options and futures: option.describe,
 * option.price, option.implied, option.payoff, future.describe,
 * future.specs.
 *
 * Pricing needs the underlying's price, volatility and dividend yield.
 * What is not given is looked up, in that order, through the market
 * service: the price from its quote, the volatility from a year of daily
 * history, the yield from its dividend record. Each estimate is named in
 * the result ("volatility_source") and in a warning, so a value never
 * rests on an input nobody saw.
 */

#include <math.h>
#include <string.h>

#include "ticker-commands-private.h"
#include "../market/ticker-market-rows-private.h"

#define DEFAULT_RATE (0.04)

/* ---------------------------------------------------------------------------
 * The option a command names
 * ------------------------------------------------------------------------- */

/* from the positional symbol, or from --underlying/--expiration/--strike/--right */
static TickerOption *
option_of(
	TickerCommandInvocation  *invocation,
	GError                  **error
){
	const gchar *symbol = ticker_command_invocation_get_string(invocation, "option");
	const gchar *underlying = ticker_command_invocation_get_string(invocation, "underlying");
	TickerDecimal strike;
	TickerOption *option;

	if (symbol != NULL && *symbol != '\0') {
		option = ticker_option_new_from_symbol(symbol, error);
	} else if (underlying != NULL && ticker_command_invocation_get_decimal(invocation, "strike", &strike) &&
	           ticker_command_invocation_get_day(invocation, "expiration") != TICKER_DAY_NONE) {
		option = ticker_option_new(underlying, ticker_command_invocation_get_day(invocation, "expiration"),
			(TickerOptionRight)ticker_command_invocation_get_enum(invocation, "right"), &strike, error);
	} else {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"name the option by its symbol (KO261218C00070000), or by --underlying, --expiration, --strike "
			"and --right");
		return NULL;
	}
	if (option != NULL && ticker_command_invocation_has_arg(invocation, "style"))
		ticker_option_set_style(option, (TickerOptionStyle)ticker_command_invocation_get_enum(invocation, "style"));
	return option;
}

static void
add_terms(
	LqlRecord    *row,
	TickerOption *option,
	TickerDay     today
){
	TickerDecimal strike;

	ticker_option_get_strike(option, &strike);
	lql_record_take(row, "option", lql_value_new_string(ticker_instrument_get_symbol(TICKER_INSTRUMENT(option))));
	lql_record_take(row, "underlying", lql_value_new_string(ticker_option_get_underlying(option)));
	lql_record_take(row, "right", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_OPTION_RIGHT,
		ticker_option_get_right(option))));
	lql_record_take(row, "strike", ticker_rows_decimal(&strike));
	lql_record_take(row, "expiration", ticker_rows_day(ticker_option_get_expiration(option)));
	lql_record_take(row, "days", lql_value_new_int(ticker_option_days_to_expiration(option, today)));
	lql_record_take(row, "style", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_OPTION_STYLE,
		ticker_option_get_style(option))));
}

static TickerDay
today_of(
	TickerCommandInvocation *invocation
){
	TickerDay today = ticker_command_invocation_get_day(invocation, "today");

	return today != TICKER_DAY_NONE ? today : ticker_day_today();
}

static void
option_describe_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerOption) option = NULL;
	g_autofree gchar *display = NULL;
	TickerDecimal multiplier;
	LqlRecord *row;
	GError *error = NULL;

	(void)user_data;
	option = option_of(invocation, &error);
	if (option == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	row = lql_record_new();
	add_terms(row, option, today_of(invocation));
	ticker_instrument_get_multiplier(TICKER_INSTRUMENT(option), &multiplier);
	lql_record_take(row, "multiplier", ticker_rows_decimal(&multiplier));
	display = ticker_instrument_get_display_name(TICKER_INSTRUMENT(option));
	lql_record_take(row, "name", lql_value_new_string(display));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

/* ---------------------------------------------------------------------------
 * Pricing: gathering the inputs
 * ------------------------------------------------------------------------- */

typedef enum
{
	PRICE_VALUE = 0,
	PRICE_IMPLIED
} PriceMode;

typedef struct
{
	TickerCommandInvocation *invocation;
	TickerOption            *option;
	PriceMode                mode;
	TickerDay                today;
	gdouble                  spot;
	gdouble                  volatility;
	gdouble                  dividend_yield;
	const gchar             *volatility_source;
	const gchar             *yield_source;
	GPtrArray               *warnings;
} PriceJob;

static void
price_job_free(
	PriceJob *job
){
	g_object_unref(job->invocation);
	g_object_unref(job->option);
	g_ptr_array_unref(job->warnings);
	g_free(job);
}

static void price_next(PriceJob *job);

/* the value, the greeks, and what they rest on */
static void
price_finish(
	PriceJob *job
){
	TickerOptionRight right = ticker_option_get_right(job->option);
	TickerOptionStyle style = ticker_option_get_style(job->option);
	gdouble rate = ticker_command_invocation_get_double(job->invocation, "rate");
	gdouble years = ticker_option_days_to_expiration(job->option, job->today) / 365.0;
	TickerOptionGreeks greeks;
	TickerDecimal strike;
	TickerDecimal spot_decimal;
	TickerDecimal intrinsic;
	TickerCommandResult *result;
	LqlRecord *row;
	GError *error = NULL;
	gdouble volatility = job->volatility;
	guint i;

	ticker_option_get_strike(job->option, &strike);
	if (job->mode == PRICE_IMPLIED) {
		TickerDecimal premium;

		ticker_command_invocation_get_decimal(job->invocation, "premium", &premium);
		if (!ticker_option_implied_volatility(right, style, ticker_decimal_to_double(&premium), job->spot,
				ticker_decimal_to_double(&strike), years, rate, job->dividend_yield, &volatility, &error)) {
			ticker_command_invocation_return_error(job->invocation, error);
			price_job_free(job);
			return;
		}
	}
	if (!ticker_option_model_value(right, style, job->spot, ticker_decimal_to_double(&strike), years, rate,
			job->dividend_yield, volatility, &greeks, &error)) {
		ticker_command_invocation_return_error(job->invocation, error);
		price_job_free(job);
		return;
	}

	row = lql_record_new();
	add_terms(row, job->option, job->today);
	lql_record_take(row, "model", lql_value_new_string(years <= 0 ? "expired" :
		style == TICKER_OPTION_EUROPEAN ? "black-scholes-merton" : "binomial"));
	lql_record_take(row, "spot", lql_value_new_double(job->spot));
	lql_record_take(row, job->mode == PRICE_IMPLIED ? "implied_volatility" : "volatility",
		lql_value_new_double(volatility));
	if (job->mode == PRICE_VALUE)
		lql_record_take(row, "volatility_source", lql_value_new_string(job->volatility_source));
	lql_record_take(row, "rate", lql_value_new_double(rate));
	lql_record_take(row, "dividend_yield", lql_value_new_double(job->dividend_yield));
	lql_record_take(row, "dividend_yield_source", lql_value_new_string(job->yield_source));
	lql_record_take(row, "value", lql_value_new_double(greeks.price));
	/* per contract, to the hundredth of a cent: the model is no finer */
	lql_record_take(row, "contract_value", lql_value_new_double(round(greeks.price * 100.0 * 10000.0) / 10000.0));
	ticker_decimal_from_double(job->spot, &spot_decimal, NULL);
	if (ticker_option_intrinsic_value(job->option, &spot_decimal, &intrinsic)) {
		lql_record_take(row, "intrinsic", ticker_rows_decimal(&intrinsic));
		lql_record_take(row, "time_value", lql_value_new_double(greeks.price - ticker_decimal_to_double(&intrinsic)));
	}
	lql_record_take(row, "delta", lql_value_new_double(greeks.delta));
	lql_record_take(row, "gamma", lql_value_new_double(greeks.gamma));
	lql_record_take(row, "theta", lql_value_new_double(greeks.theta));
	lql_record_take(row, "vega", lql_value_new_double(greeks.vega));
	lql_record_take(row, "rho", lql_value_new_double(greeks.rho));
	result = ticker_command_result_new_record(row);
	lql_record_unref(row);
	for (i = 0; i < job->warnings->len; i++)
		ticker_command_result_add_warning(result, g_ptr_array_index(job->warnings, i));
	ticker_command_invocation_return_result(job->invocation, result);
	price_job_free(job);
}

static void
on_stats(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	PriceJob *job = user_data;
	g_autoptr(GPtrArray) stats = ticker_dividend_stats_fetch_finish(TICKER_MARKET_SERVICE(source), result, NULL,
		NULL);

	job->dividend_yield = 0.0;
	job->yield_source = "none known";
	if (stats != NULL && stats->len > 0 && isfinite(((TickerDividendStats *)g_ptr_array_index(stats, 0))->yield)) {
		job->dividend_yield = ((TickerDividendStats *)g_ptr_array_index(stats, 0))->yield;
		job->yield_source = "forward";
	} else {
		g_ptr_array_add(job->warnings, g_strdup_printf("no dividend yield known for %s: taken as 0 "
			"(--dividend-yield sets it)", ticker_option_get_underlying(job->option)));
	}
	price_next(job);
}

static void
on_history(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	PriceJob *job = user_data;
	g_autoptr(TickerBarSeries) series = NULL;
	g_autoptr(GError) error = NULL;

	series = ticker_market_service_history_finish(TICKER_MARKET_SERVICE(source), result, &error);
	job->volatility = series != NULL ? ticker_historical_volatility(series, 252) : NAN;
	if (!isfinite(job->volatility) || job->volatility <= 0) {
		ticker_command_invocation_return_new_error(job->invocation, TICKER_ERROR_NOT_FOUND,
			"no price history for %s to estimate its volatility from%s%s: give --volatility",
			ticker_option_get_underlying(job->option), error != NULL ? ": " : "",
			error != NULL ? error->message : "");
		price_job_free(job);
		return;
	}
	job->volatility_source = "historical (1 year)";
	g_ptr_array_add(job->warnings, g_strdup_printf("volatility %.1f%%: %s's last year of daily prices "
		"(--volatility sets it; an implied volatility is usually better)", job->volatility * 100,
		ticker_option_get_underlying(job->option)));
	price_next(job);
}

static void
on_quote(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	PriceJob *job = user_data;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;

	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, NULL, &error);
	if (quotes == NULL || quotes->len == 0) {
		ticker_command_invocation_return_new_error(job->invocation, TICKER_ERROR_NOT_FOUND,
			"no price for %s%s%s: give --spot", ticker_option_get_underlying(job->option),
			error != NULL ? ": " : "", error != NULL ? error->message : "");
		price_job_free(job);
		return;
	}
	job->spot = ticker_decimal_to_double(&((TickerQuote *)g_ptr_array_index(quotes, 0))->price);
	price_next(job);
}

/* the next input still missing, else the value */
static void
price_next(
	PriceJob *job
){
	TickerContext *context = ticker_command_invocation_get_context(job->invocation);
	TickerMarketService *market = ticker_context_get_market(context);
	GCancellable *cancellable = ticker_command_invocation_get_cancellable(job->invocation);
	const gchar *underlying = ticker_option_get_underlying(job->option);
	const gchar *symbols[] = { underlying, NULL };

	if (isnan(job->spot)) {
		ticker_market_service_quotes_async(market, symbols, TICKER_FETCH_CACHED, cancellable, on_quote, job);
		return;
	}
	if (isnan(job->volatility) && job->mode == PRICE_VALUE &&
	    ticker_option_days_to_expiration(job->option, job->today) > 0) {
		ticker_market_service_history_async(market, underlying, job->today - 380, job->today, TICKER_FETCH_CACHED,
			cancellable, on_history, job);
		return;
	}
	if (isnan(job->dividend_yield)) {
		ticker_dividend_stats_fetch_async(market, symbols, job->today, TICKER_FETCH_CACHED, cancellable, on_stats,
			job);
		return;
	}
	price_finish(job);
}

/* a given number as a double; NaN when not given */
static gdouble
given(
	TickerCommandInvocation *invocation,
	const gchar             *name
){
	TickerDecimal value;

	return ticker_command_invocation_get_decimal(invocation, name, &value) ? ticker_decimal_to_double(&value) : NAN;
}

static void
option_price_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	PriceJob *job;
	TickerOption *option;
	GError *error = NULL;

	option = option_of(invocation, &error);
	if (option == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	job = g_new0(PriceJob, 1);
	job->invocation = g_object_ref(invocation);
	job->option = option;
	job->mode = (PriceMode)GPOINTER_TO_INT(user_data);
	job->today = today_of(invocation);
	job->spot = given(invocation, "spot");
	job->volatility = job->mode == PRICE_VALUE ? given(invocation, "volatility") : NAN;
	job->dividend_yield = given(invocation, "dividend-yield");
	job->volatility_source = "given";
	job->yield_source = "given";
	job->warnings = g_ptr_array_new_with_free_func(g_free);
	if (job->mode == PRICE_IMPLIED && ticker_option_days_to_expiration(option, job->today) <= 0) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"%s has expired: there is no volatility left to imply",
			ticker_instrument_get_symbol(TICKER_INSTRUMENT(option)));
		price_job_free(job);
		return;
	}
	price_next(job);
}

/* ---------------------------------------------------------------------------
 * Payoff at expiration
 * ------------------------------------------------------------------------- */

static void
option_payoff_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerOption) option = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	TickerCommandResult *result;
	TickerDecimal strike;
	TickerDecimal premium;
	TickerDecimal quantity;
	gdouble k;
	gdouble from;
	gdouble to;
	gdouble breakeven;
	gint steps = (gint)ticker_command_invocation_get_int(invocation, "steps");
	gint i;
	GError *error = NULL;

	(void)user_data;
	option = option_of(invocation, &error);
	if (option == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_option_get_strike(option, &strike);
	ticker_command_invocation_get_decimal(invocation, "premium", &premium);
	if (!ticker_command_invocation_get_decimal(invocation, "quantity", &quantity))
		quantity = ticker_decimal_from_units(TICKER_DECIMAL_SCALE);
	k = ticker_decimal_to_double(&strike);
	from = given(invocation, "from");
	to = given(invocation, "to");
	if (isnan(from))
		from = k * 0.5;
	if (isnan(to))
		to = k * 1.5;
	if (!(from >= 0 && to > from)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--from must be 0 or more and below --to");
		return;
	}

	/* each row: the underlying's price at expiration, what the position is
	 * worth then, and the profit after the premium paid (or received) */
	lql_table_add_column(table, "underlying_price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "profit", LQL_VALUE_TYPE_DOUBLE);
	for (i = 0; i <= steps; i++) {
		gdouble s = from + (to - from) * i / steps;
		gdouble payoff = ticker_option_get_right(option) == TICKER_OPTION_CALL ? MAX(s - k, 0) : MAX(k - s, 0);
		gdouble contracts = ticker_decimal_to_double(&quantity);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "underlying_price", lql_value_new_double(round(s * 100) / 100));
		lql_record_take(row, "value", lql_value_new_double(round(payoff * contracts * 100 * 100) / 100));
		lql_record_take(row, "profit", lql_value_new_double(round((payoff - ticker_decimal_to_double(&premium)) *
			contracts * 100 * 100) / 100));
		lql_table_take_row(table, row);
	}
	result = ticker_command_result_new_table(table);
	breakeven = ticker_option_get_right(option) == TICKER_OPTION_CALL ? k + ticker_decimal_to_double(&premium) :
		k - ticker_decimal_to_double(&premium);
	{
		g_autofree gchar *note = g_strdup_printf("breakeven at %.2f at expiration", breakeven);

		ticker_command_result_add_warning(result, note);
	}
	ticker_command_invocation_return_result(invocation, result);
}

/* ---------------------------------------------------------------------------
 * Futures
 * ------------------------------------------------------------------------- */

static void
future_describe_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerFuture) future = NULL;
	const TickerFutureSpec *spec;
	TickerDecimal tick_value;
	TickerDecimal price;
	TickerDay last;
	gint year;
	gint month;
	LqlRecord *row;
	GError *error = NULL;

	(void)user_data;
	future = ticker_future_new_from_symbol(ticker_command_invocation_get_string(invocation, "future"), &error);
	if (future == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	spec = ticker_future_get_spec(future);
	ticker_future_get_contract_month(future, &year, &month);
	last = ticker_future_get_last_trade_day(future);
	row = lql_record_new();
	lql_record_take(row, "future", lql_value_new_string(ticker_instrument_get_symbol(TICKER_INSTRUMENT(future))));
	lql_record_take(row, "root", lql_value_new_string(spec->root));
	lql_record_take(row, "name", lql_value_new_string(spec->name));
	lql_record_take(row, "exchange", lql_value_new_string(spec->exchange));
	lql_record_take(row, "currency", lql_value_new_string(spec->currency));
	{
		g_autofree gchar *contract = g_strdup_printf("%04d-%02d", year, month);

		lql_record_take(row, "contract_month", lql_value_new_string(contract));
	}
	lql_record_take(row, "last_trade_day", ticker_rows_day(last));
	lql_record_take(row, "days", last != TICKER_DAY_NONE ? lql_value_new_int(last - today_of(invocation)) :
		lql_value_new_null());
	lql_record_take(row, "multiplier", ticker_rows_decimal(&spec->multiplier));
	lql_record_take(row, "tick_size", ticker_rows_decimal(&spec->tick_size));
	ticker_decimal_mul_round(&spec->tick_size, &spec->multiplier, TICKER_ROUND_HALF_EVEN, &tick_value, NULL);
	lql_record_take(row, "tick_value", ticker_rows_decimal(&tick_value));
	if (ticker_command_invocation_get_decimal(invocation, "price", &price)) {
		TickerDecimal notional;

		if (!ticker_future_notional(future, &price, &notional, &error)) {
			lql_record_unref(row);
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
		lql_record_take(row, "price", ticker_rows_decimal(&price));
		lql_record_take(row, "notional", ticker_rows_decimal(&notional));
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(row));
	lql_record_unref(row);
}

static void
future_specs_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) specs = ticker_future_spec_list();
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;

	(void)user_data;
	lql_table_add_column(table, "root", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "exchange", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "multiplier", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "tick_size", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "tick_value", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "expiry", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < specs->len; i++) {
		TickerFutureSpec *spec = g_ptr_array_index(specs, i);
		TickerDecimal tick_value;
		LqlRecord *row = lql_record_new();

		ticker_decimal_mul_round(&spec->tick_size, &spec->multiplier, TICKER_ROUND_HALF_EVEN, &tick_value, NULL);
		lql_record_take(row, "root", lql_value_new_string(spec->root));
		lql_record_take(row, "name", lql_value_new_string(spec->name));
		lql_record_take(row, "exchange", lql_value_new_string(spec->exchange));
		lql_record_take(row, "multiplier", ticker_rows_decimal(&spec->multiplier));
		lql_record_take(row, "tick_size", ticker_rows_decimal(&spec->tick_size));
		lql_record_take(row, "tick_value", ticker_rows_decimal(&tick_value));
		lql_record_take(row, "expiry", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_FUTURE_EXPIRY,
			spec->expiry)));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

static void
add_option_params(
	TickerCommand *command
){
	ticker_command_add_string(command, "option", "The option's symbol (KO261218C00070000, -KO261218C70)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "underlying", "Or: the underlying's symbol", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "expiration", "... its expiration day", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "strike", "... its strike", TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_enum(command, "right", "... call or put", TICKER_PARAM_FLAG_NONE, TICKER_TYPE_OPTION_RIGHT,
		TICKER_OPTION_CALL);
	ticker_command_add_enum(command, "style", "american (a binomial tree) or european (Black-Scholes-Merton)",
		TICKER_PARAM_FLAG_NONE, TICKER_TYPE_OPTION_STYLE, TICKER_OPTION_AMERICAN);
	ticker_command_add_string(command, "today", "Value it as of this day", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
}

static void
add_model_params(
	TickerCommand *command
){
	ticker_command_add_string(command, "spot", "The underlying's price (default: its quote)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_double(command, "rate", "The risk-free rate, a fraction a year", TICKER_PARAM_FLAG_NONE, -1.0,
		1.0, DEFAULT_RATE);
	ticker_command_add_string(command, "dividend-yield", "The underlying's dividend yield, a fraction "
		"(default: its forward yield)", TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
}

void
ticker_commands_register_derivatives(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("option.describe", "Read an option's symbol", TICKER_COMMAND_FLAG_READ_ONLY,
		option_describe_run, NULL, NULL);
	ticker_command_set_description(command,
		"The terms an option symbol carries: underlying, expiration, call or put, strike, and the days left. "
		"Symbols are OCC (KO261218C00070000), padded OCC, or as brokers write them (-KO261218C70).");
	add_option_params(command);
	ticker_command_add_example(command, "libreticker option describe KO261218C00070000");
	ticker_command_add_example(command, "libreticker option describe -O270115P52.5");
	ticker_commands_add(registry, command);

	command = ticker_command_new("option.price", "Value an option and its greeks",
		TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK, option_price_run,
		GINT_TO_POINTER(PRICE_VALUE), NULL);
	ticker_command_set_description(command,
		"An option's model value per share and per contract, its intrinsic and time value, and its greeks "
		"(delta, gamma, theta a day, vega and rho a point). American options use a binomial tree, European "
		"ones Black-Scholes-Merton. The underlying's price, volatility (a year of daily prices) and dividend "
		"yield are looked up when not given; each estimate is noted.");
	add_option_params(command);
	add_model_params(command);
	ticker_command_add_string(command, "volatility", "The volatility, a fraction a year (default: historical)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker option price KO261218C00070000");
	ticker_command_add_example(command, "libreticker option price --underlying O --expiration 2027-01-15 "
		"--strike 55 --right put --volatility 0.18");
	ticker_commands_add(registry, command);

	command = ticker_command_new("option.implied", "The volatility an option's price implies",
		TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK, option_price_run,
		GINT_TO_POINTER(PRICE_IMPLIED), NULL);
	ticker_command_set_description(command,
		"Solves for the volatility at which the model gives --premium, and the greeks at that volatility.");
	add_option_params(command);
	add_model_params(command);
	ticker_command_add_string(command, "premium", "The option's price per share", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_REQUIRED, NULL);
	ticker_command_add_example(command, "libreticker option implied KO261218C00070000 --premium 2.15");
	ticker_commands_add(registry, command);

	command = ticker_command_new("option.payoff", "An option position at expiration",
		TICKER_COMMAND_FLAG_READ_ONLY, option_payoff_run, NULL, NULL);
	ticker_command_set_description(command,
		"What a position is worth, and its profit after the premium, across the underlying's prices at "
		"expiration; the breakeven is noted. A negative --quantity is a position written (premium received).");
	add_option_params(command);
	ticker_command_add_string(command, "premium", "The premium per share paid (or received)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_REQUIRED, NULL);
	ticker_command_add_string(command, "quantity", "Contracts; negative when written (default 1)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "from", "The lowest underlying price (default: half the strike)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "to", "The highest (default: one and a half times the strike)",
		TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_int(command, "steps", "Prices between them", TICKER_PARAM_FLAG_NONE, 1, 1000, 20);
	ticker_command_add_example(command, "libreticker option payoff KO261218C00070000 --premium 2.15");
	ticker_command_add_example(command, "libreticker option payoff KO261218C00075000 --premium 0.50 --quantity -1");
	ticker_commands_add(registry, command);

	command = ticker_command_new("future.describe", "Read a futures symbol", TICKER_COMMAND_FLAG_READ_ONLY,
		future_describe_run, NULL, NULL);
	ticker_command_set_description(command,
		"A futures contract's terms from its symbol (/ESZ26): the contract, its month, last trading day where "
		"its rule is known, multiplier, tick size and tick value; with --price, the notional one contract "
		"controls.");
	ticker_command_add_string(command, "future", "The futures symbol (/ESZ26)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "price", "A price, for the notional", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "today", "Count days from this day", TICKER_PARAM_KIND_DAY,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker future describe /ESZ26 --price 6050.25");
	ticker_commands_add(registry, command);

	command = ticker_command_new("future.specs", "List the futures contracts known", TICKER_COMMAND_FLAG_READ_ONLY,
		future_specs_run, NULL, NULL);
	ticker_command_set_description(command,
		"The futures contract catalog: root, name, exchange, multiplier, tick size and value, and how the "
		"last trading day is found. Plugins can add contracts.");
	ticker_command_add_example(command, "libreticker future specs");
	ticker_commands_add(registry, command);
}
