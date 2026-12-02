/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-collections.c - watchlists, portfolios, tags, classifiers
 * and screens.
 *
 * Writes go through TickerCollections, which validates and announces each
 * change. What these commands show comes from the LQL sources of the same
 * data (watchlists, portfolios, portfolio_holdings, portfolio_drift, tags,
 * screens), so `libreticker portfolio drift Bridge` and the query
 * `portfolio_drift "Bridge"` give the same columns.
 */

#include <math.h>
#include <string.h>

#include "ticker-commands-private.h"

static TickerCollections *
collections_of(
	TickerCommandInvocation *invocation
){
	return ticker_context_get_collections(ticker_command_invocation_get_context(invocation));
}

static void
answer_done(
	TickerCommandInvocation *invocation,
	const gchar             *format,
	...
) G_GNUC_PRINTF(2, 3);

/* answers with a one-line message */
static void
answer_done(
	TickerCommandInvocation *invocation,
	const gchar             *format,
	...
){
	g_autofree gchar *message = NULL;
	va_list args;

	va_start(args, format);
	message = g_strdup_vprintf(format, args);
	va_end(args);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* ---------------------------------------------------------------------------
 * Showing through LQL
 * ------------------------------------------------------------------------- */

static void
shown(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(LqlTable) table = NULL;
	GError *error = NULL;

	table = ticker_lql_run_finish(TICKER_CONTEXT(source), result, &error);
	if (table == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* answers with @query's table; $name in @query is bound to @name */
static void
show_query(
	TickerCommandInvocation *invocation,
	const gchar             *query,
	const gchar             *name
){
	g_autoptr(LqlRecord) params = lql_record_new();

	if (name != NULL)
		lql_record_take(params, "name", lql_value_new_string(name));
	ticker_lql_run_async(ticker_command_invocation_get_context(invocation), query, params,
		ticker_command_invocation_get_cancellable(invocation), shown, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Watchlists
 * ------------------------------------------------------------------------- */

static void
watchlist_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) lists = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error = NULL;
	guint i;

	(void)user_data;
	lists = ticker_collections_list_watchlists(collections_of(invocation), &error);
	if (lists == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	lql_table_add_column(table, "watchlist", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbols", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "first", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "notes", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < lists->len; i++) {
		TickerWatchlist *list = g_ptr_array_index(lists, i);
		g_auto(GStrv) symbols = ticker_watchlist_dup_symbols(list);
		g_autofree gchar *first = NULL;
		LqlRecord *row = lql_record_new();

		/* the first few symbols, to tell lists apart */
		if (symbols[0] != NULL) {
			gchar *saved = NULL;

			if (g_strv_length(symbols) > 6) {
				saved = symbols[6];
				symbols[6] = NULL;
			}
			first = g_strjoinv(", ", symbols);
			if (saved != NULL) {
				symbols[6] = saved;
				first = g_strconcat(first, ", ...", NULL);
			}
		}
		lql_record_take(row, "watchlist", lql_value_new_string(list->name));
		lql_record_take(row, "symbols", lql_value_new_int(list->items->len));
		lql_record_take(row, "first", first != NULL ? lql_value_new_string(first) : lql_value_new_null());
		lql_record_take(row, "notes", list->notes != NULL ? lql_value_new_string(list->notes) : lql_value_new_null());
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
watchlist_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	GError *error = NULL;
	g_autoptr(TickerWatchlist) list = NULL;

	(void)user_data;
	/* a clear "not found" before any query runs */
	list = ticker_collections_get_watchlist(collections_of(invocation),
		ticker_command_invocation_get_string(invocation, "watchlist"), &error);
	if (list == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	show_query(invocation,
		"watchlists $name | fields position, symbol, price, change_pct, target_price, to_target_pct, note, added",
		list->name);
}

static void
watchlist_create_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "watchlist");
	GError *error = NULL;

	(void)user_data;
	if (!ticker_collections_create_watchlist(collections_of(invocation), name,
			ticker_command_invocation_get_string(invocation, "notes"), &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "created the watchlist '%s'", name);
}

static void
watchlist_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "watchlist");
	GError *error = NULL;

	(void)user_data;
	if (!ticker_collections_delete_watchlist(collections_of(invocation), name, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "deleted the watchlist '%s'", name);
}

static void
watchlist_add_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "watchlist");
	const gchar * const *symbols = ticker_command_invocation_get_strv(invocation, "symbols");
	TickerDecimal target;
	gboolean has_target;
	GError *error = NULL;
	guint i;

	(void)user_data;
	has_target = ticker_command_invocation_get_decimal(invocation, "target", &target);
	if (has_target && g_strv_length((GStrv)symbols) > 1) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--target is one symbol's: add the symbols one at a time");
		return;
	}
	for (i = 0; symbols[i] != NULL; i++)
		if (!ticker_collections_watch(collections_of(invocation), name, symbols[i],
				ticker_command_invocation_get_string(invocation, "note"), has_target ? &target : NULL, &error)) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	answer_done(invocation, "watching %u symbol%s in '%s'", i, i == 1 ? "" : "s", name);
}

static void
watchlist_remove_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "watchlist");
	const gchar * const *symbols = ticker_command_invocation_get_strv(invocation, "symbols");
	GError *error = NULL;
	guint i;

	(void)user_data;
	for (i = 0; symbols[i] != NULL; i++)
		if (!ticker_collections_unwatch(collections_of(invocation), name, symbols[i], &error)) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	answer_done(invocation, "removed %u symbol%s from '%s'", i, i == 1 ? "" : "s", name);
}

/* ---------------------------------------------------------------------------
 * Portfolios
 * ------------------------------------------------------------------------- */

/* a --target: "NAME=WEIGHT:SELECTOR", the weight in percent ("30%", "30")
 * or as a fraction ("0.3") */
static gboolean
parse_target(
	const gchar      *text,
	TickerPortfolio  *portfolio,
	GError          **error
){
	const gchar *equals = strchr(text, '=');
	const gchar *colon = equals != NULL ? strchr(equals, ':') : NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *weight_text = NULL;
	gchar *end;
	gdouble weight;

	if (equals == NULL || colon == NULL || equals == text) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"--target takes NAME=WEIGHT:SELECTOR, e.g. \"Real assets=30%%:tag:reit,mlp,bdc\", not '%s'", text);
		return FALSE;
	}
	name = g_strstrip(g_strndup(text, (gsize)(equals - text)));
	weight_text = g_strstrip(g_strndup(equals + 1, (gsize)(colon - equals - 1)));
	weight = g_ascii_strtod(weight_text, &end);
	if (end == weight_text || (*end != '\0' && g_strcmp0(end, "%") != 0) || !isfinite(weight)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "--target %s: '%s' is not a weight", name,
			weight_text);
		return FALSE;
	}
	/* "30%" and "30" are percent; "0.3" a fraction */
	if (*end == '%' || weight > 1)
		weight /= 100;
	ticker_portfolio_add_target(portfolio, name, weight, colon + 1);
	return TRUE;
}

/* sets @portfolio's targets from --preset or --target; untouched when
 * neither is given */
static gboolean
apply_targets(
	TickerCommandInvocation  *invocation,
	TickerPortfolio          *portfolio,
	GError                  **error
){
	const gchar *preset = ticker_command_invocation_get_string(invocation, "preset");
	const gchar * const *targets = ticker_command_invocation_get_strv(invocation, "target");
	guint i;

	if (preset != NULL && targets[0] != NULL) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "give --preset or --target, not both");
		return FALSE;
	}
	if (preset != NULL) {
		g_autoptr(GPtrArray) presets = ticker_context_list_presets(ticker_command_invocation_get_context(invocation));
		TickerPortfolio *found = NULL;

		for (i = 0; i < presets->len && found == NULL; i++)
			if (g_ascii_strcasecmp(((TickerPortfolio *)g_ptr_array_index(presets, i))->name, preset) == 0)
				found = g_ptr_array_index(presets, i);
		if (found == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
				"there is no preset '%s' (see libreticker portfolio presets)", preset);
			return FALSE;
		}
		g_ptr_array_set_size(portfolio->targets, 0);
		for (i = 0; i < found->targets->len; i++) {
			TickerTarget *target = g_ptr_array_index(found->targets, i);

			ticker_portfolio_add_target(portfolio, target->sleeve, target->weight, target->selector);
		}
		return TRUE;
	}
	if (targets[0] != NULL) {
		g_ptr_array_set_size(portfolio->targets, 0);
		for (i = 0; targets[i] != NULL; i++)
			if (!parse_target(targets[i], portfolio, error))
				return FALSE;
	}
	return TRUE;
}

/* sets @portfolio's accounts from --account (replacing them) */
static gboolean
apply_accounts(
	TickerCommandInvocation  *invocation,
	TickerPortfolio          *portfolio,
	GError                  **error
){
	const gchar * const *accounts = ticker_command_invocation_get_strv(invocation, "account");
	TickerLedger *ledger = ticker_context_get_ledger(ticker_command_invocation_get_context(invocation));
	guint i;

	if (accounts[0] == NULL)
		return TRUE;
	g_array_set_size(portfolio->accounts, 0);
	for (i = 0; accounts[i] != NULL; i++) {
		g_autoptr(TickerAccount) account = ticker_ledger_find_account(ledger, accounts[i], error);
		gint64 id;

		if (account == NULL)
			return FALSE;
		id = account->id;
		g_array_append_val(portfolio->accounts, id);
	}
	return TRUE;
}

static void
portfolio_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	show_query(invocation, "portfolios", NULL);
}

static void
portfolio_presets_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) presets = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;
	guint j;

	(void)user_data;
	presets = ticker_context_list_presets(ticker_command_invocation_get_context(invocation));
	lql_table_add_column(table, "preset", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "sleeve", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "weight", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "selector", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < presets->len; i++) {
		TickerPortfolio *preset = g_ptr_array_index(presets, i);

		for (j = 0; j < preset->targets->len; j++) {
			TickerTarget *target = g_ptr_array_index(preset->targets, j);
			LqlRecord *row = lql_record_new();

			lql_record_take(row, "preset", lql_value_new_string(preset->name));
			lql_record_take(row, "sleeve", lql_value_new_string(target->sleeve));
			lql_record_take(row, "weight", lql_value_new_double(target->weight * 100));
			lql_record_take(row, "selector", lql_value_new_string(target->selector));
			lql_record_take(row, "label", preset->description != NULL ? lql_value_new_string(preset->description) :
				lql_value_new_null());
			lql_table_take_row(table, row);
		}
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
portfolio_create_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerPortfolio) portfolio = NULL;
	GError *error = NULL;

	(void)user_data;
	portfolio = ticker_portfolio_new(ticker_command_invocation_get_string(invocation, "portfolio"));
	portfolio->description = g_strdup(ticker_command_invocation_get_string(invocation, "description"));
	if (!apply_accounts(invocation, portfolio, &error) || !apply_targets(invocation, portfolio, &error) ||
	    !ticker_collections_save_portfolio(collections_of(invocation), portfolio, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "created the %s portfolio '%s'%s", ticker_portfolio_is_model(portfolio) ? "model" :
		"account", portfolio->name, portfolio->targets->len > 0 ? " with targets" : "");
}

static void
portfolio_edit_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerPortfolio) portfolio = NULL;
	const gchar *name;
	const gchar *description;
	GError *error = NULL;

	(void)user_data;
	portfolio = ticker_collections_get_portfolio(collections_of(invocation),
		ticker_command_invocation_get_string(invocation, "portfolio"), &error);
	if (portfolio == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	name = ticker_command_invocation_get_string(invocation, "name");
	if (name != NULL) {
		g_free(portfolio->name);
		portfolio->name = g_strdup(name);
	}
	description = ticker_command_invocation_get_string(invocation, "description");
	if (description != NULL) {
		g_free(portfolio->description);
		portfolio->description = *description != '\0' ? g_strdup(description) : NULL;
	}
	if (ticker_command_invocation_get_boolean(invocation, "model"))
		g_array_set_size(portfolio->accounts, 0);
	if (ticker_command_invocation_get_boolean(invocation, "clear_targets"))
		g_ptr_array_set_size(portfolio->targets, 0);
	if (!apply_accounts(invocation, portfolio, &error) || !apply_targets(invocation, portfolio, &error) ||
	    !ticker_collections_save_portfolio(collections_of(invocation), portfolio, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "saved the portfolio '%s'", portfolio->name);
}

static void
portfolio_hold_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerPortfolio) portfolio = NULL;
	g_autofree gchar *symbol = NULL;
	TickerPosition *position = NULL;
	TickerDecimal quantity;
	TickerDecimal cost;
	GError *error = NULL;
	guint i;

	(void)user_data;
	portfolio = ticker_collections_get_portfolio(collections_of(invocation),
		ticker_command_invocation_get_string(invocation, "portfolio"), &error);
	if (portfolio == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	if (!ticker_portfolio_is_model(portfolio)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' views accounts: its holdings come from their transactions", portfolio->name);
		return;
	}
	symbol = ticker_symbol_normalize(ticker_command_invocation_get_string(invocation, "symbol"));
	if (!ticker_command_invocation_get_decimal(invocation, "quantity", &quantity)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT, "--quantity is needed");
		return;
	}
	for (i = 0; i < portfolio->model->len && position == NULL; i++)
		if (g_strcmp0(((TickerPosition *)g_ptr_array_index(portfolio->model, i))->symbol, symbol) == 0)
			position = g_ptr_array_index(portfolio->model, i);
	/* no shares: off the model */
	if (ticker_decimal_is_zero(&quantity)) {
		if (position != NULL)
			g_ptr_array_remove(portfolio->model, position);
	} else {
		if (position == NULL) {
			position = ticker_position_new(symbol);
			g_ptr_array_add(portfolio->model, position);
		}
		position->quantity = quantity;
		position->basis_known = ticker_command_invocation_get_decimal(invocation, "cost", &cost);
		position->cost = position->basis_known ? cost : ticker_decimal_from_units(0);
	}
	if (!ticker_collections_save_portfolio(collections_of(invocation), portfolio, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, ticker_decimal_is_zero(&quantity) ? "'%s' holds no %s" : "'%s' holds %s", portfolio->name,
		symbol);
}

static void
portfolio_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "portfolio");
	GError *error = NULL;

	(void)user_data;
	if (!ticker_collections_delete_portfolio(collections_of(invocation), name, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "deleted the portfolio '%s' (its accounts are untouched)", name);
}

/* answers with a portfolio query, after checking the portfolio exists */
static void
portfolio_query(
	TickerCommandInvocation *invocation,
	const gchar             *query
){
	g_autoptr(TickerPortfolio) portfolio = NULL;
	GError *error = NULL;

	portfolio = ticker_collections_get_portfolio(collections_of(invocation),
		ticker_command_invocation_get_string(invocation, "portfolio"), &error);
	if (portfolio == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	show_query(invocation, query, portfolio->name);
}

static void
portfolio_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	portfolio_query(invocation,
		"portfolio_holdings $name | fields symbol, sleeve, quantity, cost, price, value, gain, gain_pct, weight, income");
}

static void
portfolio_drift_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autofree gchar *query = NULL;
	gchar band[G_ASCII_DTOSTR_BUF_SIZE];

	(void)user_data;
	g_ascii_dtostr(band, sizeof(band), ticker_command_invocation_get_double(invocation, "band"));
	query = g_strdup_printf("portfolio_drift $name, band: %s"
		" | fields sleeve, target, actual, drift, value, difference, action, symbols", band);
	portfolio_query(invocation, query);
}

/* ---------------------------------------------------------------------------
 * Tags and classifiers
 * ------------------------------------------------------------------------- */

static void
tag_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GString) query = g_string_new("tags");
	g_autoptr(LqlRecord) params = lql_record_new();
	const gchar *symbol = ticker_command_invocation_get_string(invocation, "symbol");
	const gchar *tag = ticker_command_invocation_get_string(invocation, "tag");

	(void)user_data;
	if (symbol != NULL) {
		g_string_append(query, " $symbol");
		lql_record_take(params, "symbol", lql_value_new_string(symbol));
	}
	if (tag != NULL) {
		g_string_append(query, symbol != NULL ? ", tag: $tag" : " tag: $tag");
		lql_record_take(params, "tag", lql_value_new_string(tag));
	}
	ticker_lql_run_async(ticker_command_invocation_get_context(invocation), query->str, params,
		ticker_command_invocation_get_cancellable(invocation), shown, g_object_ref(invocation));
}

static void
tag_add_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *symbol = ticker_command_invocation_get_string(invocation, "symbol");
	const gchar * const *tags = ticker_command_invocation_get_strv(invocation, "tags");
	GError *error = NULL;
	guint i;

	(void)user_data;
	for (i = 0; tags[i] != NULL; i++)
		if (!ticker_collections_tag(collections_of(invocation), symbol, tags[i], &error)) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	answer_done(invocation, "tagged %s", symbol);
}

static void
tag_remove_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *symbol = ticker_command_invocation_get_string(invocation, "symbol");
	const gchar * const *tags = ticker_command_invocation_get_strv(invocation, "tags");
	GError *error = NULL;
	guint i;

	(void)user_data;
	for (i = 0; tags[i] != NULL; i++)
		if (!ticker_collections_untag(collections_of(invocation), symbol, tags[i], &error)) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	answer_done(invocation, "untagged %s", symbol);
}

static void
tag_lists_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) classifiers = NULL;
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;

	(void)user_data;
	classifiers = ticker_context_list_classifiers(ticker_command_invocation_get_context(invocation));
	lql_table_add_column(table, "classifier", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "tags", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbols", LQL_VALUE_TYPE_INT);
	for (i = 0; i < classifiers->len; i++) {
		TickerClassifier *classifier = g_ptr_array_index(classifiers, i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "classifier", lql_value_new_string(ticker_classifier_get_name(classifier)));
		if (TICKER_IS_LIST_CLASSIFIER(classifier)) {
			TickerListClassifier *list = TICKER_LIST_CLASSIFIER(classifier);

			lql_record_take(row, "tags", lql_value_new_string(ticker_list_classifier_get_tag(list)));
			lql_record_take(row, "symbols", lql_value_new_int(g_strv_length(
				(GStrv)ticker_list_classifier_get_symbols(list))));
		} else {
			lql_record_take(row, "tags", lql_value_new_string(TICKER_IS_DIVIDEND_CLASSIFIER(classifier) ?
				"dividend_king, dividend_aristocrat, dividend_achiever, dividend_grower, dividend_payer, "
				"monthly_dividend, dividend_cut" :
				"reit, mlp, bdc, etf, mutual_fund, closed_end_fund, money_market, sector_*"));
			lql_record_take(row, "symbols", lql_value_new_null());
		}
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* qsort's comparison of two strings */
static gint
compare_strings(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/* every symbol worth classifying when none is given: what is held, on a
 * watchlist, in a model portfolio or already tagged */
static GStrv
known_symbols(
	TickerContext  *context,
	GError        **error
){
	TickerCollections *collections = ticker_context_get_collections(context);
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(TickerLedgerState) state = NULL;
	g_autoptr(GPtrArray) lists = NULL;
	g_autoptr(GPtrArray) portfolios = NULL;
	g_autoptr(GPtrArray) tags = NULL;
	GStrvBuilder *builder;
	GHashTableIter iter;
	gpointer key;
	GStrv symbols;
	guint i;
	guint j;

	state = ticker_ledger_compute(ticker_context_get_ledger(context), 0, TICKER_DAY_NONE, error);
	lists = ticker_collections_list_watchlists(collections, error);
	portfolios = ticker_collections_list_portfolios(collections, error);
	tags = ticker_collections_list_tags(collections, NULL, error);
	if (state == NULL || lists == NULL || portfolios == NULL || tags == NULL)
		return NULL;
	for (i = 0; i < state->positions->len; i++) {
		TickerPosition *position = g_ptr_array_index(state->positions, i);

		if (!ticker_decimal_is_zero(&position->quantity))
			g_hash_table_add(seen, g_strdup(position->symbol));
	}
	for (i = 0; i < lists->len; i++) {
		TickerWatchlist *list = g_ptr_array_index(lists, i);

		for (j = 0; j < list->items->len; j++)
			g_hash_table_add(seen, g_strdup(((TickerWatchlistItem *)g_ptr_array_index(list->items, j))->symbol));
	}
	for (i = 0; i < portfolios->len; i++) {
		TickerPortfolio *portfolio = g_ptr_array_index(portfolios, i);

		for (j = 0; j < portfolio->model->len; j++)
			g_hash_table_add(seen, g_strdup(((TickerPosition *)g_ptr_array_index(portfolio->model, j))->symbol));
	}
	for (i = 0; i < tags->len; i++)
		g_hash_table_add(seen, g_strdup(((gchar **)g_ptr_array_index(tags, i))[0]));

	builder = g_strv_builder_new();
	g_hash_table_iter_init(&iter, seen);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_strv_builder_add(builder, key);
	symbols = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	qsort(symbols, g_strv_length(symbols), sizeof(gchar *), compare_strings);
	return symbols;
}

static void
classified(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(GHashTable) tags = NULL;
	g_autoptr(GList) symbols = NULL;
	g_autoptr(LqlTable) table = NULL;
	GError *error = NULL;
	GList *l;

	tags = ticker_classify_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (tags == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	table = lql_table_new();
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "tags", LQL_VALUE_TYPE_STRING);
	symbols = g_list_sort(g_hash_table_get_keys(tags), (GCompareFunc)g_strcmp0);
	for (l = symbols; l != NULL; l = l->next) {
		LqlRecord *row = lql_record_new();
		g_autofree gchar *joined = g_strjoinv(", ", g_hash_table_lookup(tags, l->data));

		lql_record_take(row, "symbol", lql_value_new_string(l->data));
		lql_record_take(row, "tags", lql_value_new_string(joined));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
tag_classify_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	const gchar * const *given = ticker_command_invocation_get_strv(invocation, "symbols");
	g_autoptr(GPtrArray) classifiers = NULL;
	g_auto(GStrv) symbols = NULL;
	GError *error = NULL;

	(void)user_data;
	if (given[0] != NULL)
		symbols = g_strdupv((GStrv)given);
	else {
		symbols = known_symbols(context, &error);
		if (symbols == NULL) {
			ticker_command_invocation_return_error(invocation, error);
			return;
		}
	}
	classifiers = ticker_context_list_classifiers(context);
	ticker_classify_async(ticker_context_get_market(context), ticker_context_get_collections(context), classifiers,
		(const gchar * const *)symbols, ticker_commands_policy(invocation),
		ticker_command_invocation_get_cancellable(invocation), classified, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Screens
 * ------------------------------------------------------------------------- */

static void
screen_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	show_query(invocation, "screens | fields screen, description, builtin", NULL);
}

static void
screen_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerScreen) screen = NULL;
	GError *error = NULL;

	(void)user_data;
	screen = ticker_context_find_screen(ticker_command_invocation_get_context(invocation),
		ticker_command_invocation_get_string(invocation, "screen"), &error);
	if (screen == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(screen->query));
}

static void
screen_save_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "screen");
	GError *error = NULL;

	(void)user_data;
	if (!ticker_collections_save_screen(collections_of(invocation), name,
			ticker_command_invocation_get_string(invocation, "description"),
			ticker_command_invocation_get_string(invocation, "query"), &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "saved the screen '%s'", name);
}

static void
screen_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *name = ticker_command_invocation_get_string(invocation, "screen");
	g_autoptr(TickerScreen) screen = NULL;
	GError *error = NULL;

	(void)user_data;
	screen = ticker_context_find_screen(ticker_command_invocation_get_context(invocation), name, &error);
	if (screen != NULL && screen->builtin) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' ships with libreticker: save one of that name to replace it", screen->name);
		return;
	}
	g_clear_error(&error);
	if (!ticker_collections_delete_screen(collections_of(invocation), name, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	answer_done(invocation, "deleted the screen '%s'", name);
}

static void
screen_run_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerScreen) screen = NULL;
	g_autoptr(LqlRecord) params = lql_record_new();
	const gchar * const *given;
	GError *error = NULL;
	guint i;

	(void)user_data;
	screen = ticker_context_find_screen(ticker_command_invocation_get_context(invocation),
		ticker_command_invocation_get_string(invocation, "screen"), &error);
	if (screen == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	given = ticker_command_invocation_get_strv(invocation, "param");
	for (i = 0; given[i] != NULL; i++) {
		const gchar *equals = strchr(given[i], '=');
		g_autofree gchar *name = NULL;

		if (equals == NULL || equals == given[i]) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--param takes NAME=VALUE, not '%s'", given[i]);
			return;
		}
		name = g_strndup(given[i], (gsize)(equals - given[i]));
		lql_record_take(params, name, ticker_lql_value_from_text(equals + 1));
	}
	ticker_lql_run_async(ticker_command_invocation_get_context(invocation), screen->query, params,
		ticker_command_invocation_get_cancellable(invocation), shown, g_object_ref(invocation));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

static void
add_name(
	TickerCommand *command,
	const gchar   *param,
	const gchar   *description
){
	ticker_command_add_string(command, param, description, TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
}

static void
add_target_params(
	TickerCommand *command
){
	ticker_command_add_strv(command, "target",
		"A target sleeve, NAME=WEIGHT:SELECTOR (repeatable; replaces every target). Selectors: tag:NAME, "
		"tag:A,B, symbols:A,B, cash, rest", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_string(command, "preset", "Take the targets of a preset (see portfolio presets)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_strv(command, "account",
		"An account it views (repeatable; replaces the accounts). None: a model portfolio",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_string(command, "description", "What it is for", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
}

void
ticker_commands_register_collections(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags reads = TICKER_COMMAND_FLAG_READ_ONLY;
	TickerCommandFlags writes = TICKER_COMMAND_FLAG_MUTATES;
	TickerCommandFlags deletes = TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE;

	/* watchlists */
	command = ticker_command_new("watchlist.list", "List the watchlists", reads, watchlist_list_run, NULL, NULL);
	ticker_command_set_description(command, "Every watchlist: how many symbols it has, the first few, its notes.");
	ticker_command_add_example(command, "libreticker watchlist list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("watchlist.show", "Show a watchlist with prices",
		reads | TICKER_COMMAND_FLAG_NETWORK, watchlist_show_run, NULL, NULL);
	ticker_command_set_description(command,
		"A watchlist's symbols in order, with the latest price, today's change, the target price and how far "
		"the price must move to reach it (percent).");
	add_name(command, "watchlist", "The watchlist");
	ticker_command_add_example(command, "libreticker watchlist show Income");
	ticker_commands_add(registry, command);

	command = ticker_command_new("watchlist.create", "Create a watchlist", writes, watchlist_create_run, NULL, NULL);
	ticker_command_set_description(command, "Creates an empty watchlist. Adding a symbol creates one too.");
	add_name(command, "watchlist", "A name no other watchlist has");
	ticker_command_add_string(command, "notes", "Notes", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker watchlist create \"Buy the dip\" --notes \"below fair value\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("watchlist.add", "Watch symbols", writes, watchlist_add_run, NULL, NULL);
	ticker_command_set_description(command,
		"Adds symbols at the end of a watchlist (created when missing). A symbol already there keeps its place; "
		"--note and --target change its note and target price.");
	add_name(command, "watchlist", "The watchlist");
	ticker_command_add_strv(command, "symbols", "The symbols", TICKER_PARAM_KIND_SYMBOLS,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_string(command, "note", "A note", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "target", "A price to watch for", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker watchlist add Income O MAIN ARCC");
	ticker_command_add_example(command, "libreticker watchlist add Income O --target 52 --note \"add below 52\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("watchlist.remove", "Stop watching symbols", writes, watchlist_remove_run, NULL,
		NULL);
	ticker_command_set_description(command, "Takes symbols off a watchlist.");
	add_name(command, "watchlist", "The watchlist");
	ticker_command_add_strv(command, "symbols", "The symbols", TICKER_PARAM_KIND_SYMBOLS,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_example(command, "libreticker watchlist remove Income ARCC");
	ticker_commands_add(registry, command);

	command = ticker_command_new("watchlist.delete", "Delete a watchlist", deletes, watchlist_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes a watchlist and its symbols' notes and targets.");
	add_name(command, "watchlist", "The watchlist");
	ticker_command_add_example(command, "libreticker --yes watchlist delete \"Buy the dip\"");
	ticker_commands_add(registry, command);

	/* portfolios */
	command = ticker_command_new("portfolio.list", "List the portfolios", reads, portfolio_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every portfolio: whether it views accounts or holds a model, its accounts, holdings and sleeves.");
	ticker_command_add_example(command, "libreticker portfolio list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.presets", "List the target presets", reads, portfolio_presets_run, NULL,
		NULL);
	ticker_command_set_description(command,
		"The strategies whose sleeves a portfolio can take as its targets with --preset: data/strategies and "
		"~/.config/libreticker/strategies.");
	ticker_command_add_example(command, "libreticker portfolio presets");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.create", "Create a portfolio", writes, portfolio_create_run, NULL, NULL);
	ticker_command_set_description(command,
		"Creates a portfolio viewing accounts (--account, repeatable) or, without any, a model portfolio whose "
		"holdings are set with portfolio hold. Targets come from --preset or --target sleeves; their weights "
		"must add up to 100%. Sleeves are tried in order: a security goes to the first that takes it, \"rest\" "
		"last; cash goes to the \"cash\" sleeve.");
	add_name(command, "portfolio", "A name no other portfolio has");
	add_target_params(command);
	ticker_command_add_example(command, "libreticker portfolio create Bridge --account Individual --account Roth "
		"--preset 30-30-30-10");
	ticker_command_add_example(command, "libreticker portfolio create Simple --target \"Stocks=80%:symbols:VTI\" "
		"--target \"Bonds=20%:rest\"");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.edit", "Change a portfolio", writes, portfolio_edit_run, NULL, NULL);
	ticker_command_set_description(command,
		"Renames a portfolio or changes its accounts, targets or description; what is not given stays.");
	add_name(command, "portfolio", "The portfolio");
	ticker_command_add_string(command, "name", "A new name", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	add_target_params(command);
	ticker_command_add_boolean(command, "clear_targets", "Drop every target", FALSE);
	ticker_command_add_boolean(command, "model", "Stop viewing accounts: a model portfolio", FALSE);
	ticker_command_add_example(command, "libreticker portfolio edit Bridge --preset dividend-core");
	ticker_command_add_example(command, "libreticker portfolio edit Bridge --account Individual");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.hold", "Set a model portfolio's holding", writes, portfolio_hold_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Sets how many shares of a security a model portfolio holds, and at what cost; --quantity 0 takes it out.");
	add_name(command, "portfolio", "The model portfolio");
	ticker_command_add_string(command, "symbol", "The security", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "quantity", "Shares", TICKER_PARAM_KIND_DECIMAL, TICKER_PARAM_FLAG_REQUIRED,
		NULL);
	ticker_command_add_string(command, "cost", "What they cost in total", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker portfolio hold Model SCHD --quantity 100 --cost 2740");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.delete", "Delete a portfolio", deletes, portfolio_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes a portfolio; the accounts it viewed stay as they are.");
	add_name(command, "portfolio", "The portfolio");
	ticker_command_add_example(command, "libreticker --yes portfolio delete Old");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.show", "What a portfolio holds",
		reads | TICKER_COMMAND_FLAG_NETWORK, portfolio_show_run, NULL, NULL);
	ticker_command_set_description(command,
		"A portfolio's holdings merged across its accounts (or its model), valued at the latest prices, with "
		"each one's sleeve and weight, and its cash.");
	add_name(command, "portfolio", "The portfolio");
	ticker_command_add_example(command, "libreticker portfolio show Bridge");
	ticker_commands_add(registry, command);

	command = ticker_command_new("portfolio.drift", "A portfolio against its targets",
		reads | TICKER_COMMAND_FLAG_NETWORK, portfolio_drift_run, NULL, NULL);
	ticker_command_set_description(command,
		"Each sleeve's target and actual share (percent), the drift between them (percent points), its value "
		"and the trade that would bring it back: buy, sell, or hold when the drift is within --band.");
	add_name(command, "portfolio", "The portfolio");
	ticker_command_add_double(command, "band", "Drift, in percent points, to leave alone", TICKER_PARAM_FLAG_NONE, 0,
		100, 5);
	ticker_command_add_example(command, "libreticker portfolio drift Bridge");
	ticker_command_add_example(command, "libreticker portfolio drift Bridge --band 2");
	ticker_commands_add(registry, command);

	/* tags */
	command = ticker_command_new("tag.list", "List tags", reads, tag_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Symbols' tags and where each came from: \"user\" (tag add) or \"computed\" (tag classify).");
	ticker_command_add_string(command, "symbol", "Only this symbol", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "tag", "Only this tag", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker tag list O");
	ticker_command_add_example(command, "libreticker tag list --tag dividend_aristocrat");
	ticker_commands_add(registry, command);

	command = ticker_command_new("tag.add", "Tag a symbol", writes, tag_add_run, NULL, NULL);
	ticker_command_set_description(command,
		"Gives a symbol tags of your own (letters, digits, '_' and '-'), for selectors (tag:NAME), "
		"has_tag() and the tag: parameter of queries.");
	ticker_command_add_string(command, "symbol", "The symbol", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_strv(command, "tags", "The tags", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_example(command, "libreticker tag add O core monthly");
	ticker_commands_add(registry, command);

	command = ticker_command_new("tag.remove", "Untag a symbol", writes, tag_remove_run, NULL, NULL);
	ticker_command_set_description(command,
		"Takes away tags of your own. Computed tags cannot be taken away: classifying gives them back.");
	ticker_command_add_string(command, "symbol", "The symbol", TICKER_PARAM_KIND_SYMBOL,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_strv(command, "tags", "The tags", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_example(command, "libreticker tag remove O monthly");
	ticker_commands_add(registry, command);

	command = ticker_command_new("tag.classify", "Compute tags from data",
		writes | TICKER_COMMAND_FLAG_NETWORK | TICKER_COMMAND_FLAG_LONG_RUNNING, tag_classify_run, NULL, NULL);
	ticker_command_set_description(command,
		"Fetches each symbol's profile and dividend record and stores the tags they earn: dividend streaks "
		"(king 50+ years of increases, aristocrat 25+, achiever 10+, grower 5+; companies only), payers, "
		"monthly payers, recent cuts; REITs, MLPs, BDCs, ETFs, mutual and closed-end funds, money markets, "
		"sectors; and the tag lists (tag lists). Without symbols: everything held, watched, in a model or "
		"tagged already.");
	ticker_command_add_strv(command, "symbols", "The symbols", TICKER_PARAM_KIND_SYMBOLS,
		TICKER_PARAM_FLAG_POSITIONAL);
	ticker_commands_add_policy_params(command);
	ticker_command_add_example(command, "libreticker tag classify");
	ticker_command_add_example(command, "libreticker tag classify KO PEP O MAIN SCHD");
	ticker_commands_add(registry, command);

	command = ticker_command_new("tag.lists", "List the classifiers", reads, tag_lists_run, NULL, NULL);
	ticker_command_set_description(command,
		"The classifiers tag classify runs, with the tags each gives: dividends, profiles, and the tag lists of "
		"data/tags and ~/.config/libreticker/tags.");
	ticker_command_add_example(command, "libreticker tag lists");
	ticker_commands_add(registry, command);

	/* screens */
	command = ticker_command_new("screen.list", "List the screens", reads, screen_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"The screens that ship with libreticker and the ones you saved (which replace a built-in of the same "
		"name).");
	ticker_command_add_example(command, "libreticker screen list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("screen.show", "Show a screen's query", reads, screen_show_run, NULL, NULL);
	ticker_command_set_description(command, "Prints a screen's LQL, to copy and change.");
	add_name(command, "screen", "The screen");
	ticker_command_add_example(command, "libreticker screen show aristocrats-yield");
	ticker_commands_add(registry, command);

	command = ticker_command_new("screen.run", "Run a screen", reads | TICKER_COMMAND_FLAG_NETWORK, screen_run_run,
		NULL, NULL);
	ticker_command_set_description(command,
		"Runs a screen's query; parameters ($name in it) are bound with --param NAME=VALUE.");
	add_name(command, "screen", "The screen");
	ticker_command_add_param(command,
		g_param_spec_boxed("param", NULL, "A query parameter, NAME=VALUE (repeatable)", G_TYPE_STRV,
			G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_example(command, "libreticker screen run aristocrats-yield");
	ticker_commands_add(registry, command);

	command = ticker_command_new("screen.save", "Save a screen", writes, screen_save_run, NULL, NULL);
	ticker_command_set_description(command,
		"Saves an LQL query under a name (replacing a screen of that name). Market sources choose symbols "
		"with tag:, watchlist:, portfolio: and held: TRUE.");
	add_name(command, "screen", "Its name");
	ticker_command_add_string(command, "query", "The LQL", TICKER_PARAM_KIND_QUERY,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "description", "What it finds", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_example(command, "libreticker screen save cheap-reits "
		"'dividend_stats tag: \"reit\" | filter yield > 0.06 | sort yield DESC'");
	ticker_commands_add(registry, command);

	command = ticker_command_new("screen.delete", "Delete a saved screen", deletes, screen_delete_run, NULL, NULL);
	ticker_command_set_description(command, "Deletes a screen you saved; built-in screens stay.");
	add_name(command, "screen", "The screen");
	ticker_command_add_example(command, "libreticker --yes screen delete cheap-reits");
	ticker_commands_add(registry, command);
}
