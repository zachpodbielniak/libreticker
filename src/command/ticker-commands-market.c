/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-market.c - market data commands: quotes, price history,
 * dividends, splits, fundamentals, metric histories, profiles, search.
 *
 * Each one is a thin wrapper over the market service: it reads its
 * arguments, starts the request with the invocation as the callback's
 * data (which keeps it alive), and turns the answer into a table or
 * record of LQL values. Amounts are shown as numbers; the exact values
 * stay in the store.
 */

#include <math.h>

#include "ticker-commands-private.h"
#include "../market/ticker-market-rows-private.h"

/* ---------------------------------------------------------------------------
 * quote.get
 * ------------------------------------------------------------------------- */

static void
quote_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) failures = NULL;
	TickerCommandResult *answer;
	GError *error;
	guint i;

	error = NULL;
	quotes = ticker_market_service_quotes_finish(TICKER_MARKET_SERVICE(source), result, &failures,
		&error);
	if (quotes == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	/* when nothing was found the failures are the answer */
	if (quotes->len == 0 && failures != NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND, "%s",
			failures[0]);
		return;
	}

	table = lql_table_new();
	ticker_rows_quote_columns(table);
	for (i = 0; i < quotes->len; i++)
		lql_table_take_row(table, ticker_rows_quote(g_ptr_array_index(quotes, i)));
	answer = ticker_command_result_new_table(table);
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
quote_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	ticker_market_service_quotes_async(ticker_context_get_market(context),
		ticker_command_invocation_get_strv(invocation, "symbols"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		quote_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * history.get
 * ------------------------------------------------------------------------- */

static void
history_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(TickerBarSeries) bars = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error;
	guint i;

	error = NULL;
	bars = ticker_market_service_history_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (bars == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	ticker_rows_bar_columns(table, FALSE);
	for (i = 0; i < ticker_bar_series_get_n_bars(bars); i++)
		lql_table_take_row(table, ticker_rows_bar(NULL, ticker_bar_series_get_bar(bars, i)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
history_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	ticker_market_service_history_async(ticker_context_get_market(context),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_command_invocation_get_day(invocation, "from"),
		ticker_command_invocation_get_day(invocation, "to"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		history_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * dividends.list
 * ------------------------------------------------------------------------- */

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) notes = NULL;
	TickerCommandResult *answer;
	gboolean regular_only;
	GError *error;
	guint i;

	error = NULL;
	dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (dividends == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	regular_only = ticker_command_invocation_get_boolean(invocation, "regular_only");
	table = lql_table_new();
	ticker_rows_dividend_columns(table, FALSE);
	for (i = 0; i < dividends->len; i++) {
		TickerDividend *d = g_ptr_array_index(dividends, i);

		if (regular_only && d->kind != TICKER_DIVIDEND_KIND_REGULAR)
			continue;
		lql_table_take_row(table, ticker_rows_dividend(d, FALSE));
	}
	answer = ticker_command_result_new_table(table);
	/* what the merge of several providers noticed */
	notes = ticker_store_get_dividend_notes(ticker_context_get_store(ticker_command_invocation_get_context(invocation)),
		ticker_command_invocation_get_string(invocation, "symbol"), NULL);
	for (i = 0; notes != NULL && notes[i] != NULL; i++)
		ticker_command_result_add_warning(answer, notes[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
dividends_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	ticker_market_service_dividends_async(ticker_context_get_market(context),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_command_invocation_get_day(invocation, "from"),
		ticker_command_invocation_get_day(invocation, "to"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		dividends_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * splits.list
 * ------------------------------------------------------------------------- */

static void
splits_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) splits = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error;
	guint i;

	error = NULL;
	splits = ticker_market_service_splits_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (splits == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	ticker_rows_split_columns(table, FALSE);
	for (i = 0; i < splits->len; i++)
		lql_table_take_row(table, ticker_rows_split(g_ptr_array_index(splits, i), FALSE));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
splits_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_market_service_splits_async(
		ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		splits_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * fundamentals.get
 * ------------------------------------------------------------------------- */

static void
fundamentals_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(TickerFundamentals) fundamentals = NULL;
	g_autoptr(LqlRecord) record = NULL;
	GError *error;

	error = NULL;
	fundamentals = ticker_market_service_fundamentals_finish(TICKER_MARKET_SERVICE(source), result,
		&error);
	if (fundamentals == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	record = ticker_rows_fundamentals(fundamentals);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

static void
fundamentals_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_market_service_fundamentals_async(
		ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		fundamentals_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * metric.get
 * ------------------------------------------------------------------------- */

static void
metric_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(TickerMetricSeries) series = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error;
	guint i;

	error = NULL;
	series = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (series == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	ticker_rows_metric_columns(table, FALSE);
	for (i = 0; i < ticker_metric_series_get_n_points(series); i++)
		lql_table_take_row(table, ticker_rows_metric(series, ticker_metric_series_get_point(series, i), FALSE));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
metric_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_market_service_metric_async(
		ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_command_invocation_get_string(invocation, "metric"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		metric_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * profile.get
 * ------------------------------------------------------------------------- */

static void
profile_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(TickerProfile) profile = NULL;
	g_autoptr(LqlRecord) record = NULL;
	GError *error;

	error = NULL;
	profile = ticker_market_service_profile_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (profile == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	record = ticker_rows_profile(profile);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

static void
profile_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_market_service_profile_async(
		ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		ticker_command_invocation_get_string(invocation, "symbol"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		profile_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * search
 * ------------------------------------------------------------------------- */

static void
search_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) hits = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error;
	guint i;

	error = NULL;
	hits = ticker_market_service_search_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (hits == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "exchange", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "score", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < hits->len; i++) {
		g_autoptr(LqlRecord) row = NULL;
		TickerSearchHit *hit;

		hit = g_ptr_array_index(hits, i);
		row = lql_record_new();
		lql_record_take(row, "symbol", lql_value_new_string(hit->symbol));
		lql_record_take(row, "name", ticker_commands_string_value(hit->name));
		lql_record_take(row, "kind", lql_value_new_string(
			ticker_enum_to_nick(TICKER_TYPE_INSTRUMENT_KIND, hit->kind)));
		lql_record_take(row, "exchange", ticker_commands_string_value(hit->exchange));
		lql_record_take(row, "score", lql_value_new_double(hit->score));
		lql_record_take(row, "provider", ticker_commands_string_value(hit->provider));
		lql_table_add_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
search_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autofree gchar *query = NULL;

	(void)user_data;
	query = g_strjoinv(" ", (gchar **)ticker_command_invocation_get_strv(invocation, "query"));
	ticker_market_service_search_async(
		ticker_context_get_market(ticker_command_invocation_get_context(invocation)),
		query, (guint)ticker_command_invocation_get_int(invocation, "limit"),
		ticker_command_invocation_get_cancellable(invocation),
		search_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

/* the standard positional, required symbol */
static void
add_symbol(
	TickerCommand *command
){
	ticker_command_add_string(command, "symbol", "The symbol, e.g. SCHD",
		TICKER_PARAM_KIND_SYMBOL, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
}

void
ticker_commands_register_market(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags fetches;

	fetches = TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK;

	command = ticker_command_new("quote.get", "Latest quotes for one or more symbols", fetches,
		quote_run, NULL, NULL);
	ticker_command_set_description(command,
		"The last price, the change since the previous close (also in percent), the session's "
		"range and volume. A symbol no provider knows is reported as a warning; the others are "
		"still shown.");
	ticker_command_add_strv(command, "symbols", "The symbols",
		TICKER_PARAM_KIND_SYMBOLS, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker quote get SCHD O KO");
	ticker_command_add_example(command, "libreticker quote get --refresh SPAXX --format yaml");
	ticker_commands_add(registry, command);

	command = ticker_command_new("history.get", "Daily price history of a symbol", fetches,
		history_run, NULL, NULL);
	ticker_command_set_description(command,
		"Daily bars between two dates (the last year by default): open, high, low, close as "
		"traded, the close adjusted for splits and dividends, and volume.");
	add_symbol(command);
	ticker_command_add_string(command, "from", "First date (YYYY-MM-DD, or -6m, -5y, ...)",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, "-1y");
	ticker_command_add_string(command, "to", "Last date (default: today)",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker history get KO --from 2026-01-01");
	ticker_command_add_example(command, "libreticker history get VOO --from -5y --format csv");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dividends.list", "Dividend payment history of a symbol", fetches,
		dividends_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every distribution with its ex, pay, record and declaration dates, the amount paid per "
		"share at the time and restated for later splits, its kind (regular, special, return of "
		"capital, ...) and schedule. Announced payments with a future ex-date are included.");
	add_symbol(command);
	ticker_command_add_string(command, "from", "First ex-date",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "to", "Last ex-date",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_boolean(command, "regular_only", "Leave out specials and other distributions",
		FALSE);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker dividends list O --from -2y");
	ticker_command_add_example(command, "libreticker dividends list MAIN --regular-only");
	ticker_commands_add(registry, command);

	command = ticker_command_new("splits.list", "Split history of a symbol", fetches,
		splits_run, NULL, NULL);
	add_symbol(command);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker splits list SCHD");
	ticker_commands_add(registry, command);

	command = ticker_command_new("fundamentals.get", "Fundamental metrics of a symbol", fetches,
		fundamentals_run, NULL, NULL);
	ticker_command_set_description(command,
		"A snapshot of valuation and dividend metrics: P/E, EPS, yield, payout ratio, beta, "
		"market cap, 52-week range and others the provider reports. Ratios and yields are "
		"fractions (a 3.5% yield is 0.035).");
	add_symbol(command);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker fundamentals get JNJ");
	ticker_commands_add(registry, command);

	command = ticker_command_new("metric.get", "Reported history of one metric", fetches,
		metric_run, NULL, NULL);
	ticker_command_set_description(command,
		"The values a company reported for a metric, period by period: eps_diluted, revenue, "
		"dividends_per_share, or any metric the provider knows.");
	add_symbol(command);
	ticker_command_add_string(command, "metric", "The metric, e.g. eps_diluted",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker metric get KO eps_diluted");
	ticker_command_add_example(command, "libreticker metric get KO dividends_per_share");
	ticker_commands_add(registry, command);

	command = ticker_command_new("profile.get", "Who issues a symbol", fetches,
		profile_run, NULL, NULL);
	add_symbol(command);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker profile get VICI");
	ticker_commands_add(registry, command);

	command = ticker_command_new("search.symbols", "Find symbols by symbol or name",
		TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK, search_run, NULL, NULL);
	ticker_command_add_strv(command, "query", "Words to look for",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_int(command, "limit", "The most results", TICKER_PARAM_FLAG_NONE, 1, 500, 20);
	ticker_command_add_example(command, "libreticker search symbols realty");
	ticker_command_add_example(command, "libreticker search symbols dividend etf --limit 5");
	ticker_commands_add(registry, command);
}
