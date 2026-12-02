/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-dividends.c - what a dividend history says: the
 * statistics of several symbols (dividends.summary) and the payments
 * expected in a window, announced or projected (dividends.calendar), and
 * how well a REIT's dividend is covered by FFO and AFFO (dividends.ffo).
 *
 * Both run the library's dividend reports (ticker-dividend-report.c);
 * the definitions behind the numbers are in ticker-dividends.c and
 * docs/user/dividends.org.
 */

#include "ticker-commands-private.h"
#include "../market/ticker-market-rows-private.h"

/* ---------------------------------------------------------------------------
 * dividends.summary
 * ------------------------------------------------------------------------- */

static void
summary_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) stats = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) failures = NULL;
	TickerCommandResult *answer;
	GError *error;
	guint i;

	error = NULL;
	stats = ticker_dividend_stats_fetch_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (stats == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	/* nothing at all: the failures are the answer */
	if (stats->len == 0 && failures != NULL && failures[0] != NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND, "%s", failures[0]);
		return;
	}
	table = lql_table_new();
	ticker_rows_dividend_stats_columns(table);
	for (i = 0; i < stats->len; i++)
		lql_table_take_row(table, ticker_rows_dividend_stats(g_ptr_array_index(stats, i)));
	answer = ticker_command_result_new_table(table);
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
summary_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	ticker_dividend_stats_fetch_async(ticker_context_get_market(context),
		ticker_command_invocation_get_strv(invocation, "symbols"),
		ticker_command_invocation_get_day(invocation, "as_of"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		summary_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * dividends.ffo
 * ------------------------------------------------------------------------- */

static void
ffo_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) records = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) failures = NULL;
	TickerCommandResult *answer;
	GError *error;
	guint i;

	error = NULL;
	records = ticker_ffo_fetch_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (records == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	/* nothing at all: the failures are the answer */
	if (records->len == 0 && failures != NULL && failures[0] != NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND, "%s", failures[0]);
		return;
	}
	table = lql_table_new();
	ticker_rows_ffo_columns(table);
	for (i = 0; i < records->len; i++)
		lql_table_take_row(table, ticker_rows_ffo(g_ptr_array_index(records, i)));
	answer = ticker_command_result_new_table(table);
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
ffo_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	ticker_ffo_fetch_async(ticker_context_get_market(context),
		ticker_command_invocation_get_strv(invocation, "symbols"),
		ticker_command_invocation_get_day(invocation, "as_of"),
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		ffo_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * dividends.calendar
 * ------------------------------------------------------------------------- */

static void
calendar_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GPtrArray) payments = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) failures = NULL;
	TickerCommandResult *answer;
	GError *error;
	guint i;

	error = NULL;
	payments = ticker_dividend_calendar_fetch_finish(TICKER_MARKET_SERVICE(source), result, &failures, &error);
	if (payments == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	ticker_rows_dividend_columns(table, TRUE);
	lql_table_add_column(table, "status", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < payments->len; i++) {
		TickerDividend *payment = g_ptr_array_index(payments, i);
		LqlRecord *row = ticker_rows_dividend(payment, TRUE);

		lql_record_take(row, "status", lql_value_new_string(
			g_strcmp0(payment->provider, "projected") == 0 ? "projected" :
			payment->ex_day > ticker_day_today() ? "announced" : "paid"));
		lql_table_take_row(table, row);
	}
	answer = ticker_command_result_new_table(table);
	for (i = 0; failures != NULL && failures[i] != NULL; i++)
		ticker_command_result_add_warning(answer, failures[i]);
	ticker_command_invocation_return_result(invocation, answer);
}

static void
calendar_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context;
	TickerDay from;
	TickerDay to;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	from = ticker_command_invocation_get_day(invocation, "from");
	to = ticker_command_invocation_get_day(invocation, "to");
	if (from != TICKER_DAY_NONE && to != TICKER_DAY_NONE && to < from) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--to comes before --from");
		return;
	}
	ticker_dividend_calendar_fetch_async(ticker_context_get_market(context),
		ticker_command_invocation_get_strv(invocation, "symbols"), from, to,
		ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation),
		calendar_done, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

void
ticker_commands_register_dividends(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags fetches;

	fetches = TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK;

	command = ticker_command_new("dividends.summary", "Dividend statistics of one or more symbols", fetches,
		summary_run, NULL, NULL);
	ticker_command_set_description(command,
		"What each symbol's dividend history says: the trailing twelve months and the forward rate "
		"per share, the yield, growth over 1, 3, 5, 10 and 20 years (fractions: 0.05 is 5% a year), "
		"consecutive years of increases and without a cut, the last cut, the payout ratio, the "
		"Chowder number, and the next payment (announced, or projected from the schedule). Growth "
		"compares complete calendar years of regular dividends, split-adjusted.");
	ticker_command_add_strv(command, "symbols", "The symbols",
		TICKER_PARAM_KIND_SYMBOLS, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_string(command, "as_of", "Compute as of this day (default: today)",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker dividends summary KO JNJ O MAIN");
	ticker_command_add_example(command, "libreticker dividends summary SCHD --format yaml");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dividends.ffo", "REIT dividend coverage by FFO and AFFO, not EPS",
		fetches, ffo_run, NULL, NULL);
	ticker_command_set_description(command,
		"A REIT's net income is cut by depreciation of buildings that mostly keep their value, so a "
		"payout ratio over EPS (often above 100%) says little about whether its dividend is covered. "
		"This works out funds from operations from the filings (NAREIT: net income to common + real "
		"estate depreciation and amortization + impairments - gains on sales of property) and an "
		"estimate of adjusted FFO (FFO - capital improvements - straight-line rent), per diluted "
		"share, and the trailing twelve months' dividends over EPS, FFO and AFFO. Ratios are "
		"fractions (0.8 is 80%); notes say what was not reported. AFFO is not a GAAP figure: a REIT's "
		"own AFFO can differ.");
	ticker_command_add_strv(command, "symbols", "The symbols",
		TICKER_PARAM_KIND_SYMBOLS, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_string(command, "as_of", "Trailing twelve months of dividends to this day (default: today)",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker dividends ffo O VICI STAG");
	ticker_command_add_example(command, "libreticker dividends ffo O --format yaml");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dividends.calendar", "Dividends expected in a window, announced or projected",
		fetches, calendar_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every payment with an ex-date in the window: those already known (paid or announced) and "
		"those projected from each symbol's regular schedule at its latest amount (status "
		"\"projected\"). A schedule that stopped two years before the window is not projected.");
	ticker_command_add_strv(command, "symbols", "The symbols",
		TICKER_PARAM_KIND_SYMBOLS, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_string(command, "from", "First ex-date",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, "today");
	ticker_command_add_string(command, "to", "Last ex-date",
		TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, "+3m");
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker dividends calendar O MAIN KO JNJ");
	ticker_command_add_example(command, "libreticker dividends calendar SCHD VICI --to +1y --format csv");
	ticker_commands_add(registry, command);
}
