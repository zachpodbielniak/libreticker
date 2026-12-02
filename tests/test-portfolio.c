/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-portfolio.c - watchlists, portfolios, tags, screens, selectors,
 * classifiers and valuation.
 *
 * Everything runs on an in-memory store; the valuation is computed from
 * positions and quotes made here, so nothing touches the network.
 */

#include <math.h>
#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

typedef struct
{
	TickerStore       *store;
	TickerLedger      *ledger;
	TickerCollections *collections;
	GPtrArray         *changes;
} Fixture;

static void
on_changed(
	TickerCollections *collections,
	const gchar       *what,
	gpointer           user_data
){
	Fixture *fixture = user_data;

	(void)collections;
	g_ptr_array_add(fixture->changes, g_strdup(what));
}

static void
fixture_setup(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	fixture->store = ticker_store_new(":memory:", NULL);
	g_assert_nonnull(fixture->store);
	fixture->ledger = ticker_ledger_new(fixture->store);
	fixture->collections = ticker_collections_new(fixture->store);
	fixture->changes = g_ptr_array_new_with_free_func(g_free);
	g_signal_connect(fixture->collections, "changed", G_CALLBACK(on_changed), fixture);
}

static void
fixture_teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&fixture->collections);
	g_clear_object(&fixture->ledger);
	g_clear_object(&fixture->store);
	g_ptr_array_unref(fixture->changes);
}

static TickerDecimal
dec(
	const gchar *text
){
	TickerDecimal value;

	g_assert_true(ticker_decimal_parse(text, &value, NULL));
	return value;
}

static void
assert_decimal(
	const TickerDecimal *value,
	const gchar         *text
){
	TickerDecimal expected = dec(text);
	g_autofree gchar *shown = ticker_decimal_to_string(value);

	if (!ticker_decimal_equal(value, &expected))
		g_error("expected %s, got %s", text, shown);
}

static gboolean
strv_has(
	const gchar * const *strv,
	const gchar         *item
){
	return strv != NULL && g_strv_contains(strv, item);
}

/* ---------------------------------------------------------------------------
 * Watchlists
 * ------------------------------------------------------------------------- */

static void
test_watchlists(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerWatchlist) list = NULL;
	g_autoptr(GPtrArray) lists = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) symbols = NULL;
	TickerDecimal target = dec("55.50");
	TickerDecimal zero = dec("0");
	TickerWatchlistItem *item;

	(void)data;
	/* watching creates the list; symbols are upper case, in order, once */
	g_assert_true(ticker_collections_watch(fixture->collections, "Income", "o", "monthly payer", NULL, &error));
	g_assert_no_error(error);
	g_assert_true(ticker_collections_watch(fixture->collections, "income", " main ", NULL, &target, &error));
	g_assert_true(ticker_collections_watch(fixture->collections, "INCOME", "O", NULL, &target, &error));
	list = ticker_collections_get_watchlist(fixture->collections, "iNcOmE", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(list->name, ==, "Income");
	symbols = ticker_watchlist_dup_symbols(list);
	g_assert_cmpuint(g_strv_length(symbols), ==, 2);
	g_assert_cmpstr(symbols[0], ==, "O");
	g_assert_cmpstr(symbols[1], ==, "MAIN");
	/* watching again kept the note and set the target */
	item = g_ptr_array_index(list->items, 0);
	g_assert_cmpstr(item->note, ==, "monthly payer");
	g_assert_true(item->has_target);
	assert_decimal(&item->target_price, "55.50");
	item = g_ptr_array_index(list->items, 1);
	g_assert_null(item->note);

	/* a target must be positive; a symbol is needed */
	g_assert_false(ticker_collections_watch(fixture->collections, "Income", "KO", NULL, &zero, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_collections_watch(fixture->collections, "Income", "  ", NULL, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_collections_watch(fixture->collections, " ", "KO", NULL, NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* names are unique ignoring case */
	g_assert_false(ticker_collections_create_watchlist(fixture->collections, "INCOME", NULL, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	g_assert_true(ticker_collections_create_watchlist(fixture->collections, "Aardvark", "first", &error));
	lists = ticker_collections_list_watchlists(fixture->collections, &error);
	g_assert_cmpuint(lists->len, ==, 2);
	g_assert_cmpstr(((TickerWatchlist *)g_ptr_array_index(lists, 0))->name, ==, "Aardvark");
	g_assert_cmpuint(((TickerWatchlist *)g_ptr_array_index(lists, 0))->items->len, ==, 0);

	/* unwatching: once, then not found */
	g_assert_true(ticker_collections_unwatch(fixture->collections, "Income", "o", &error));
	g_assert_false(ticker_collections_unwatch(fixture->collections, "Income", "O", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(ticker_collections_unwatch(fixture->collections, "Nope", "O", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* deleting takes the items with it */
	g_assert_true(ticker_collections_delete_watchlist(fixture->collections, "income", &error));
	g_assert_null(ticker_collections_get_watchlist(fixture->collections, "Income", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_true(ticker_collections_watch(fixture->collections, "Income", "KO", NULL, NULL, &error));
	g_clear_pointer(&list, ticker_watchlist_unref);
	list = ticker_collections_get_watchlist(fixture->collections, "Income", &error);
	g_assert_cmpuint(list->items->len, ==, 1);

	/* every change was announced */
	g_assert_cmpuint(fixture->changes->len, >=, 6);
	g_assert_cmpstr(g_ptr_array_index(fixture->changes, 0), ==, "watchlists");
}

/* ---------------------------------------------------------------------------
 * Tags and selectors
 * ------------------------------------------------------------------------- */

static void
test_tags(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) tags = NULL;
	g_auto(GStrv) symbols = NULL;
	g_autoptr(GPtrArray) all = NULL;
	const gchar *computed[] = { "dividend_aristocrat", "reit", NULL };
	const gchar *recomputed[] = { "dividend_king", NULL };
	const gchar *bad[] = { "fine", "not fine", NULL };

	(void)data;
	g_assert_true(ticker_collections_tag(fixture->collections, "o", "Core", &error));
	g_assert_true(ticker_collections_tag(fixture->collections, "O", "core", &error));
	g_assert_no_error(error);
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "o", computed, &error));
	tags = ticker_collections_tags_of(fixture->collections, "O");
	g_assert_cmpuint(g_strv_length(tags), ==, 3);
	g_assert_cmpstr(tags[0], ==, "core");
	g_assert_cmpstr(tags[1], ==, "dividend_aristocrat");
	g_assert_true(ticker_collections_has_tag(fixture->collections, "o", "REIT"));
	g_assert_false(ticker_collections_has_tag(fixture->collections, "KO", "reit"));

	/* recomputing replaces the computed tags and keeps the user's */
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "O", recomputed, &error));
	g_clear_pointer(&tags, g_strfreev);
	tags = ticker_collections_tags_of(fixture->collections, "O");
	g_assert_cmpuint(g_strv_length(tags), ==, 2);
	g_assert_true(strv_has((const gchar * const *)tags, "core"));
	g_assert_true(strv_has((const gchar * const *)tags, "dividend_king"));

	/* a user tag on a computed one survives recomputing without it */
	g_assert_true(ticker_collections_tag(fixture->collections, "O", "dividend_king", &error));
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "O", (const gchar *[]) { NULL }, &error));
	g_assert_true(ticker_collections_has_tag(fixture->collections, "O", "dividend_king"));

	/* a bad tag fails the whole set, leaving what was there */
	g_assert_false(ticker_collections_set_computed_tags(fixture->collections, "O", bad, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_collections_has_tag(fixture->collections, "O", "fine"));
	g_assert_false(ticker_collections_tag(fixture->collections, "O", "two words", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* a computed tag cannot be taken away; a missing one is not found */
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "KO", computed, &error));
	g_assert_false(ticker_collections_untag(fixture->collections, "KO", "reit", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(ticker_collections_untag(fixture->collections, "KO", "core", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_true(ticker_collections_untag(fixture->collections, "o", "CORE", &error));

	symbols = ticker_collections_symbols_tagged(fixture->collections, "dividend_aristocrat");
	g_assert_cmpuint(g_strv_length(symbols), ==, 1);
	g_assert_cmpstr(symbols[0], ==, "KO");
	all = ticker_collections_list_tags(fixture->collections, NULL, &error);
	g_assert_cmpuint(all->len, ==, 3);   /* KO: 2 computed; O: dividend_king (user) */
	g_assert_cmpstr(((gchar **)g_ptr_array_index(all, 2))[2], ==, "user");
}

static void
test_selectors(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	const gchar *mm[] = { "money_market", NULL };
	const gchar *te[] = { "cash_equivalent", NULL };
	const gchar *valid[] = { "tag:reit", "tag:reit,mlp, bdc", "tag:dividend_king", "symbols:SCHD", "symbols: VTI , VXUS", "cash", "rest",
		NULL };
	const gchar *invalid[] = { "", "tag:", "tag:two words", "tag:reit,", "tag:reit,,mlp", "symbols:", "symbols: , ", "everything", "CASH", NULL };
	guint i;

	(void)data;
	for (i = 0; valid[i] != NULL; i++)
		if (!ticker_selector_is_valid(valid[i], &error))
			g_error("'%s' should be valid: %s", valid[i], error->message);
	for (i = 0; invalid[i] != NULL; i++) {
		if (ticker_selector_is_valid(invalid[i], &error))
			g_error("'%s' should be invalid", invalid[i]);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		g_clear_error(&error);
	}
	g_assert_false(ticker_selector_is_valid(NULL, NULL));

	g_assert_true(ticker_collections_tag(fixture->collections, "O", "reit", NULL));
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "SPAXX", mm, NULL));
	g_assert_true(ticker_collections_set_computed_tags(fixture->collections, "SGOV", te, NULL));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "tag:reit", "O", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "tag: REIT ", "o", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "tag:mlp, reit", "O", 0));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, "tag:mlp,bdc", "O", 0));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, "tag:reit", "KO", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "symbols: VTI , vxus", "VXUS", 0));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, "symbols:VTI", "VT", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "cash", NULL, 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "cash", "SPAXX", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "cash", "SGOV", 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "cash", "XYZ",
		TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, "cash", "KO", 0));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, "tag:reit", NULL, 0));
	g_assert_true(ticker_collections_selector_matches(fixture->collections, "rest", "ANY", 0));
	g_assert_false(ticker_collections_selector_matches(fixture->collections, NULL, "ANY", 0));
}

/* ---------------------------------------------------------------------------
 * Portfolios
 * ------------------------------------------------------------------------- */

/* the 30/30/30/10 split: aristocrats, REITs/MLPs/BDCs, funds, cash */
static TickerPortfolio *
thirty_thirty(
	const gchar *name
){
	TickerPortfolio *portfolio = ticker_portfolio_new(name);

	ticker_portfolio_add_target(portfolio, "Dividend growers", 0.30, "tag:dividend_aristocrat");
	ticker_portfolio_add_target(portfolio, "Real assets", 0.30, "tag:reit");
	ticker_portfolio_add_target(portfolio, "Funds", 0.30, "tag:etf");
	ticker_portfolio_add_target(portfolio, "Cash", 0.10, "cash");
	return portfolio;
}

static void
add_model(
	TickerPortfolio *portfolio,
	const gchar     *symbol,
	const gchar     *quantity,
	const gchar     *cost
){
	TickerPosition *position = ticker_position_new(symbol);

	position->quantity = dec(quantity);
	if (cost != NULL)
		position->cost = dec(cost);
	else
		position->basis_known = FALSE;
	g_ptr_array_add(portfolio->model, position);
}

static void
test_portfolios(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerPortfolio) portfolio = thirty_thirty("Bridge");
	g_autoptr(TickerPortfolio) loaded = NULL;
	g_autoptr(TickerPortfolio) other = NULL;
	g_autoptr(TickerAccount) account = ticker_account_new("Roth");
	g_autoptr(GPtrArray) all = NULL;
	g_autoptr(GError) error = NULL;
	TickerTarget *target;
	gint64 account_id;

	(void)data;
	add_model(portfolio, "KO", "10", "600");
	add_model(portfolio, "O", "5", NULL);
	g_assert_true(ticker_collections_save_portfolio(fixture->collections, portfolio, &error));
	g_assert_no_error(error);
	g_assert_cmpint(portfolio->id, >, 0);

	loaded = ticker_collections_get_portfolio(fixture->collections, "bridge", &error);
	g_assert_no_error(error);
	g_assert_true(ticker_portfolio_is_model(loaded));
	g_assert_cmpuint(loaded->targets->len, ==, 4);
	target = g_ptr_array_index(loaded->targets, 3);
	g_assert_cmpstr(target->sleeve, ==, "Cash");
	g_assert_cmpfloat_with_epsilon(target->weight, 0.10, 1e-9);
	g_assert_cmpstr(target->selector, ==, "cash");
	g_assert_cmpuint(loaded->model->len, ==, 2);
	assert_decimal(&((TickerPosition *)g_ptr_array_index(loaded->model, 0))->cost, "600");
	g_assert_false(((TickerPosition *)g_ptr_array_index(loaded->model, 1))->basis_known);

	/* saving again replaces it whole: an account turns it into a view */
	g_assert_true(ticker_ledger_add_account(fixture->ledger, account, &error));
	account_id = account->id;
	g_array_append_val(loaded->accounts, account_id);
	g_ptr_array_set_size(loaded->model, 0);
	g_ptr_array_remove_index(loaded->targets, 3);
	ticker_portfolio_add_target(loaded, "Rest", 0.10, "rest");
	g_assert_true(ticker_collections_save_portfolio(fixture->collections, loaded, &error));
	g_assert_no_error(error);
	g_clear_pointer(&portfolio, ticker_portfolio_unref);
	portfolio = ticker_collections_get_portfolio(fixture->collections, "Bridge", &error);
	g_assert_false(ticker_portfolio_is_model(portfolio));
	g_assert_cmpint(g_array_index(portfolio->accounts, gint64, 0), ==, account_id);
	g_assert_cmpuint(portfolio->model->len, ==, 0);
	g_assert_cmpstr(((TickerTarget *)g_ptr_array_index(portfolio->targets, 3))->selector, ==, "rest");

	/* targets are checked: total, weights, selectors, names, one rest */
	other = ticker_portfolio_new("Other");
	ticker_portfolio_add_target(other, "A", 0.5, "tag:reit");
	ticker_portfolio_add_target(other, "B", 0.4, "rest");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_nonnull(strstr(error->message, "90%"));
	g_clear_error(&error);
	((TickerTarget *)g_ptr_array_index(other->targets, 1))->weight = 0.5;
	ticker_portfolio_add_target(other, "a", 0, "cash");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_ptr_array_remove_index(other->targets, 2);
	ticker_portfolio_add_target(other, "C", 0, "rest");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_ptr_array_remove_index(other->targets, 2);
	ticker_portfolio_add_target(other, "D", -0.1, "cash");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_clear_error(&error);
	g_ptr_array_remove_index(other->targets, 2);
	ticker_portfolio_add_target(other, "E", 0, "nonsense");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_clear_error(&error);
	g_ptr_array_remove_index(other->targets, 2);
	/* a model cannot hold negative shares */
	add_model(other, "KO", "-1", "0");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_clear_error(&error);
	g_ptr_array_set_size(other->model, 0);
	/* no other portfolio may take a name */
	g_free(other->name);
	other->name = g_strdup("BRIDGE");
	g_assert_false(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);
	g_assert_cmpint(other->id, ==, 0);
	g_free(other->name);
	other->name = g_strdup("Other");
	g_assert_true(ticker_collections_save_portfolio(fixture->collections, other, &error));
	g_assert_no_error(error);

	all = ticker_collections_list_portfolios(fixture->collections, &error);
	g_assert_cmpuint(all->len, ==, 2);
	g_assert_true(ticker_collections_delete_portfolio(fixture->collections, "other", &error));
	g_assert_false(ticker_collections_delete_portfolio(fixture->collections, "other", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

static void
test_screens(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerScreen) screen = NULL;
	g_autoptr(GPtrArray) screens = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	g_assert_true(ticker_collections_save_screen(fixture->collections, "Yield", "high yield",
		"dividend_stats tag: \"reit\" | filter yield > 0.05", &error));
	g_assert_true(ticker_collections_save_screen(fixture->collections, "yield", NULL, "universe", &error));
	screens = ticker_collections_list_screens(fixture->collections, &error);
	g_assert_cmpuint(screens->len, ==, 1);
	screen = ticker_collections_get_screen(fixture->collections, "YIELD", &error);
	g_assert_cmpstr(screen->name, ==, "Yield");
	g_assert_cmpstr(screen->query, ==, "universe");
	g_assert_null(screen->description);
	g_assert_false(ticker_collections_save_screen(fixture->collections, "Empty", NULL, "   ", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_true(ticker_collections_delete_screen(fixture->collections, "yield", &error));
	g_assert_null(ticker_collections_get_screen(fixture->collections, "Yield", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
}

/* ---------------------------------------------------------------------------
 * Classifiers
 * ------------------------------------------------------------------------- */

static TickerDividendStats *
stats_with(
	const gchar             *symbol,
	guint                    years,
	TickerDividendFrequency  frequency,
	TickerDay                last_ex,
	gint                     last_cut
){
	g_autoptr(GPtrArray) none = g_ptr_array_new();
	TickerDividendStats *stats = ticker_dividend_stats_compute(symbol, none, last_ex, NULL, NAN);

	stats->payments = 40;
	stats->years_of_increases = years;
	stats->frequency = frequency;
	stats->last_ex_day = last_ex;
	stats->last_cut_year = last_cut;
	return stats;
}

static void
test_classifiers(
	void
){
	TickerDay today = ticker_day_parse("2026-12-02", NULL);
	g_autoptr(TickerDividendClassifier) dividends = ticker_dividend_classifier_new(today);
	g_autoptr(TickerProfileClassifier) profiles = ticker_profile_classifier_new();
	g_autoptr(TickerListClassifier) list = NULL;
	g_autoptr(GPtrArray) all = g_ptr_array_new_with_free_func(g_object_unref);
	g_autoptr(TickerDividendStats) king = stats_with("KO", 62, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, today - 20, 0);
	g_autoptr(TickerDividendStats) monthly = stats_with("O", 29, TICKER_DIVIDEND_FREQUENCY_MONTHLY, today - 5, 0);
	g_autoptr(TickerDividendStats) cutter = stats_with("T", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, today - 60, 2022);
	g_autoptr(TickerDividendStats) stopped = stats_with("GE", 0, TICKER_DIVIDEND_FREQUENCY_QUARTERLY, today - 900, 2009);
	g_autoptr(TickerProfile) reit = ticker_profile_new("O", TICKER_INSTRUMENT_KIND_EQUITY);
	g_autoptr(TickerProfile) etf = ticker_profile_new("SCHD", TICKER_INSTRUMENT_KIND_FUND);
	g_autoptr(TickerProfile) mlp = ticker_profile_new("EPD", TICKER_INSTRUMENT_KIND_EQUITY);
	g_autoptr(TickerProfile) bdc = ticker_profile_new("ARCC", TICKER_INSTRUMENT_KIND_EQUITY);
	g_autoptr(TickerProfile) mm = ticker_profile_new("SPAXX", TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT);
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) tags = NULL;

	/* the streak ladder: a king is an aristocrat, achiever and grower */
	g_ptr_array_add(all, g_object_ref(dividends));
	g_ptr_array_add(all, g_object_ref(profiles));
	tags = ticker_classifiers_apply(all, "KO", NULL, king);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "dividend_achiever", "dividend_aristocrat", "dividend_grower",
		"dividend_king", "dividend_payer", NULL }));
	g_clear_pointer(&tags, g_strfreev);

	/* a monthly REIT: aristocrat, monthly, reit, sector */
	reit->industry = g_strdup("REIT - Retail");
	reit->sector = g_strdup("Real Estate");
	tags = ticker_classifiers_apply(all, "O", reit, monthly);
	g_assert_true(strv_has((const gchar * const *)tags, "dividend_aristocrat"));
	g_assert_false(strv_has((const gchar * const *)tags, "dividend_king"));
	g_assert_true(strv_has((const gchar * const *)tags, "monthly_dividend"));
	g_assert_true(strv_has((const gchar * const *)tags, "reit"));
	g_assert_true(strv_has((const gchar * const *)tags, "sector_real_estate"));
	g_clear_pointer(&tags, g_strfreev);

	/* a recent cut; a payer that stopped long ago is neither payer nor cut */
	tags = ticker_classifiers_apply(all, "T", NULL, cutter);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "dividend_cut", "dividend_payer", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	tags = ticker_classifiers_apply(all, "GE", NULL, stopped);
	g_assert_cmpuint(g_strv_length(tags), ==, 0);
	g_clear_pointer(&tags, g_strfreev);

	/* structures; a fund's streak is not a company's */
	etf->fund_kind = TICKER_FUND_KIND_ETF;
	tags = ticker_classifiers_apply(all, "SCHD", etf, NULL);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "etf", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	tags = ticker_classifiers_apply(all, "SCHD", etf, king);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "dividend_payer", "etf", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	mlp->name = g_strdup("Enterprise Products Partners L.P.");
	mlp->industry = g_strdup("Oil & Gas Midstream");
	mlp->sector = g_strdup("Energy");
	tags = ticker_classifiers_apply(all, "EPD", mlp, NULL);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "mlp", "sector_energy", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	bdc->description = g_strdup("Ares Capital is a specialty finance company that is a closed-end, non-diversified "
		"management investment company that has elected to be regulated as a Business Development Company.");
	tags = ticker_classifiers_apply(all, "ARCC", bdc, NULL);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "bdc", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	tags = ticker_classifiers_apply(all, "SPAXX", mm, NULL);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "money_market", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	/* a money market's falling rate is no cut */
	tags = ticker_classifiers_apply(all, "SPAXX", mm, cutter);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "dividend_payer", "money_market", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	/* an index: nothing */
	{
		g_autoptr(TickerProfile) index = ticker_profile_new("^GSPC", TICKER_INSTRUMENT_KIND_INDEX);

		tags = ticker_classifiers_apply(all, "^GSPC", index, king);
		g_assert_cmpuint(g_strv_length(tags), ==, 0);
		g_clear_pointer(&tags, g_strfreev);
	}
	/* nothing known: no tags */
	tags = ticker_classifiers_apply(all, "ZZZZ", NULL, NULL);
	g_assert_cmpuint(g_strv_length(tags), ==, 0);
	g_clear_pointer(&tags, g_strfreev);

	/* a tag list */
	list = ticker_list_classifier_new_from_data("name: mine\ntag: core\nsymbols: [schd, ' vti ', '']\n", "test",
		&error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_list_classifier_get_tag(list), ==, "core");
	g_assert_cmpuint(g_strv_length((GStrv)ticker_list_classifier_get_symbols(list)), ==, 2);
	g_ptr_array_add(all, g_object_ref(list));
	tags = ticker_classifiers_apply(all, "vti", NULL, NULL);
	g_assert_cmpstrv(tags, ((const gchar *[]) { "core", NULL }));
	g_clear_pointer(&tags, g_strfreev);
	/* broken lists say why */
	g_assert_null(ticker_list_classifier_new_from_data("tag: core\n", "a.yaml", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	g_assert_nonnull(strstr(error->message, "a.yaml"));
	g_clear_error(&error);
	g_assert_null(ticker_list_classifier_new_from_data("tag: Core Holdings\nsymbols: [A]\n", "b.yaml", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	g_clear_error(&error);
	g_assert_null(ticker_list_classifier_new_from_data("symbols: [A]\n", "c.yaml", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	g_clear_error(&error);
}

/* ---------------------------------------------------------------------------
 * Valuation
 * ------------------------------------------------------------------------- */

static GPtrArray *
quotes(
	const gchar *first,
	...
){
	GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_quote_unref);
	va_list args;
	const gchar *symbol;

	va_start(args, first);
	for (symbol = first; symbol != NULL; symbol = va_arg(args, const gchar *)) {
		TickerDecimal price = dec(va_arg(args, const gchar *));

		g_ptr_array_add(list, ticker_quote_new(symbol, "USD", &price));
	}
	va_end(args);
	return list;
}

static void
test_valuation(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerPortfolio) portfolio = thirty_thirty("Bridge");
	g_autoptr(GPtrArray) positions = NULL;
	g_autoptr(GPtrArray) prices = NULL;
	g_autoptr(TickerValuation) valuation = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *aristocrat[] = { "dividend_aristocrat", NULL };
	const gchar *reit[] = { "reit", NULL };
	const TickerSleeveState *sleeve;
	TickerDecimal cash = dec("1000");

	(void)data;
	ticker_collections_set_computed_tags(fixture->collections, "KO", aristocrat, NULL);
	ticker_collections_set_computed_tags(fixture->collections, "O", reit, NULL);
	add_model(portfolio, "KO", "50", "2500");       /* 50 x 60 = 3000 */
	add_model(portfolio, "O", "60", "3600");        /* 60 x 50 = 3000 */
	add_model(portfolio, "ZZZ", "10", "100");       /* no tag: unassigned, 10 x 10 = 100 */
	add_model(portfolio, "NOPRICE", "1", "1");      /* no quote */
	add_model(portfolio, "SOLD", "0", "0");         /* sold out: left out */
	positions = ticker_portfolio_positions(portfolio, fixture->ledger, TICKER_DAY_NONE, NULL, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(positions->len, ==, 4);
	prices = quotes("KO", "60", "O", "50", "ZZZ", "10", NULL);

	valuation = ticker_valuation_compute(fixture->collections, portfolio, ticker_day_today(), positions, &cash, prices);
	/* 3000 + 3000 + 100 + 1000 cash */
	assert_decimal(&valuation->value, "7100");
	assert_decimal(&valuation->cost, "6200");
	g_assert_cmpuint(valuation->unvalued, ==, 1);
	g_assert_cmpuint(valuation->issues->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(valuation->issues, 0), "NOPRICE"));
	g_assert_cmpstr(g_hash_table_lookup(valuation->sleeve_of, "KO"), ==, "Dividend growers");
	g_assert_cmpstr(g_hash_table_lookup(valuation->sleeve_of, "ZZZ"), ==, TICKER_SLEEVE_UNASSIGNED);
	g_assert_cmpuint(valuation->sleeves->len, ==, 5);

	sleeve = ticker_valuation_find_sleeve(valuation, "Dividend growers");
	assert_decimal(&sleeve->value, "3000");
	g_assert_cmpfloat_with_epsilon(sleeve->actual, 3000.0 / 7100.0, 1e-9);
	g_assert_cmpfloat_with_epsilon(sleeve->drift, 3000.0 / 7100.0 - 0.30, 1e-9);
	assert_decimal(&sleeve->difference, "-870");     /* 0.30 x 7100 = 2130 */
	sleeve = ticker_valuation_find_sleeve(valuation, "Funds");
	assert_decimal(&sleeve->value, "0");
	assert_decimal(&sleeve->difference, "2130");
	sleeve = ticker_valuation_find_sleeve(valuation, "Cash");
	assert_decimal(&sleeve->value, "1000");
	assert_decimal(&sleeve->difference, "-290");     /* 710 - 1000 */
	g_assert_cmpstr(g_ptr_array_index(sleeve->symbols, 0), ==, "(cash)");
	sleeve = ticker_valuation_find_sleeve(valuation, TICKER_SLEEVE_UNASSIGNED);
	g_assert_cmpfloat(sleeve->target, ==, 0);
	assert_decimal(&sleeve->difference, "-100");
	g_clear_pointer(&valuation, ticker_valuation_unref);

	/* no targets: just the value; nothing at all: zero, no division */
	g_ptr_array_set_size(portfolio->targets, 0);
	valuation = ticker_valuation_compute(fixture->collections, portfolio, ticker_day_today(), positions, &cash, NULL);
	g_assert_cmpuint(valuation->sleeves->len, ==, 0);
	assert_decimal(&valuation->value, "1000");
	g_assert_cmpuint(valuation->unvalued, ==, 4);
	g_clear_pointer(&valuation, ticker_valuation_unref);
	ticker_portfolio_add_target(portfolio, "All", 1.0, "rest");
	cash = dec("0");
	g_ptr_array_set_size(positions, 0);
	valuation = ticker_valuation_compute(fixture->collections, portfolio, ticker_day_today(), positions, &cash, NULL);
	sleeve = ticker_valuation_find_sleeve(valuation, "All");
	g_assert_cmpfloat(sleeve->actual, ==, 0);
	assert_decimal(&sleeve->difference, "0");
}

/* an account portfolio merges its accounts' positions and cash */
static void
test_account_positions(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerAccount) one = ticker_account_new("One");
	g_autoptr(TickerAccount) two = ticker_account_new("Two");
	g_autoptr(TickerPortfolio) portfolio = ticker_portfolio_new("Both");
	g_autoptr(GPtrArray) positions = NULL;
	g_autoptr(GPtrArray) issues = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GError) error = NULL;
	TickerAccount *accounts[2];
	TickerDecimal cash;
	TickerPosition *ko;
	guint i;

	(void)data;
	g_assert_true(ticker_ledger_add_account(fixture->ledger, one, &error));
	g_assert_true(ticker_ledger_add_account(fixture->ledger, two, &error));
	accounts[0] = one;
	accounts[1] = two;
	for (i = 0; i < 2; i++) {
		g_autoptr(TickerTransaction) deposit = ticker_transaction_new(TICKER_TRANSACTION_KIND_DEPOSIT,
			ticker_day_parse("2026-01-02", NULL));
		g_autoptr(TickerTransaction) buy = ticker_transaction_new(TICKER_TRANSACTION_KIND_BUY,
			ticker_day_parse("2026-01-05", NULL));

		deposit->account_id = accounts[i]->id;
		deposit->amount = dec("1000");
		g_assert_true(ticker_ledger_add_transaction(fixture->ledger, deposit, &error));
		buy->account_id = accounts[i]->id;
		ticker_transaction_set_symbol(buy, "KO");
		buy->quantity = dec(i == 0 ? "10" : "5");
		buy->amount = dec(i == 0 ? "-600" : "-310");
		g_assert_true(ticker_ledger_add_transaction(fixture->ledger, buy, &error));
		g_assert_no_error(error);
		g_array_append_val(portfolio->accounts, accounts[i]->id);
	}
	positions = ticker_portfolio_positions(portfolio, fixture->ledger, ticker_day_parse("2026-06-01", NULL), &cash,
		issues, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(positions->len, ==, 1);
	ko = g_ptr_array_index(positions, 0);
	g_assert_cmpint(ko->account_id, ==, 0);
	assert_decimal(&ko->quantity, "15");
	assert_decimal(&ko->cost, "910");
	assert_decimal(&cash, "1090");
	/* before anything happened: nothing */
	g_clear_pointer(&positions, g_ptr_array_unref);
	positions = ticker_portfolio_positions(portfolio, fixture->ledger, ticker_day_parse("2025-12-31", NULL), &cash,
		NULL, &error);
	g_assert_cmpuint(positions->len, ==, 0);
	assert_decimal(&cash, "0");
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add("/collections/watchlists", Fixture, NULL, fixture_setup, test_watchlists, fixture_teardown);
	g_test_add("/collections/tags", Fixture, NULL, fixture_setup, test_tags, fixture_teardown);
	g_test_add("/collections/selectors", Fixture, NULL, fixture_setup, test_selectors, fixture_teardown);
	g_test_add("/collections/portfolios", Fixture, NULL, fixture_setup, test_portfolios, fixture_teardown);
	g_test_add("/collections/screens", Fixture, NULL, fixture_setup, test_screens, fixture_teardown);
	g_test_add_func("/classify/builtins", test_classifiers);
	g_test_add("/valuation/model", Fixture, NULL, fixture_setup, test_valuation, fixture_teardown);
	g_test_add("/valuation/accounts", Fixture, NULL, fixture_setup, test_account_positions, fixture_teardown);
	return g_test_run();
}
