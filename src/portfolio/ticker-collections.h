/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-collections.h - watchlists, portfolios, tags and saved screens.
 *
 * A watchlist is an ordered set of symbols with notes and target prices.
 * A portfolio is a named view: the holdings of some accounts, or (with no
 * accounts) a model portfolio of hypothetical holdings; either may have
 * target sleeves -- a name, a weight and a selector naming its securities
 * -- to measure drift against. Tags label symbols: the user's own, and
 * those classifiers compute (dividend_aristocrat, reit, ...). A screen is
 * a saved LQL query. TickerCollections stores all of them and is the one
 * place they are written; every change emits ::changed.
 *
 * Selectors (a sleeve's securities):
 *   tag:NAME           the symbols with that tag
 *   tag:A,B            the symbols with any of those tags
 *   symbols:A,B,C      those symbols
 *   cash               cash and cash equivalents
 *   rest               whatever no other sleeve takes
 */

#ifndef TICKER_COLLECTIONS_H
#define TICKER_COLLECTIONS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../store/ticker-store.h"
#include "../ledger/ticker-ledger-types.h"

G_BEGIN_DECLS

/**
 * TickerWatchlistItem:
 * @symbol: the symbol
 * @note: a note, or %NULL
 * @target_price: a price to watch for (when @has_target)
 * @has_target: whether there is one
 * @added: when it was added
 *
 * One symbol of a watchlist.
 */
typedef struct
{
	gchar         *symbol;
	gchar         *note;
	TickerDecimal  target_price;
	gboolean       has_target;
	TickerDay      added;
} TickerWatchlistItem;

/**
 * TickerWatchlist:
 * @id: the stored id
 * @name: a unique name
 * @notes: free text, or %NULL
 * @items: (element-type TickerWatchlistItem): the symbols, in order
 *
 * An ordered set of symbols to follow.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64     id;
	gchar     *name;
	gchar     *notes;
	GPtrArray *items;
} TickerWatchlist;

GType
ticker_watchlist_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_WATCHLIST (ticker_watchlist_get_type())

TickerWatchlist *
ticker_watchlist_ref(
	TickerWatchlist *self
);

void
ticker_watchlist_unref(
	TickerWatchlist *self
);

GStrv
ticker_watchlist_dup_symbols(
	const TickerWatchlist *self
);

/**
 * TickerTarget:
 * @sleeve: its name ("Dividend growers")
 * @weight: its share of the portfolio, a fraction (0.30)
 * @selector: which securities belong to it (see ticker-collections.h)
 *
 * One target sleeve of a portfolio.
 */
typedef struct
{
	gchar   *sleeve;
	gdouble  weight;
	gchar   *selector;
} TickerTarget;

/**
 * TickerPortfolio:
 * @id: the stored id
 * @name: a unique name
 * @description: free text, or %NULL
 * @accounts: (element-type gint64): the accounts it views; empty for a
 *   model portfolio
 * @model: (element-type TickerPosition): a model portfolio's holdings
 * @targets: (element-type TickerTarget): its target sleeves, possibly none
 *
 * A named view of holdings.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64     id;
	gchar     *name;
	gchar     *description;
	GArray    *accounts;
	GPtrArray *model;
	GPtrArray *targets;
} TickerPortfolio;

GType
ticker_portfolio_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PORTFOLIO (ticker_portfolio_get_type())

TickerPortfolio *
ticker_portfolio_ref(
	TickerPortfolio *self
);

void
ticker_portfolio_unref(
	TickerPortfolio *self
);

gboolean
ticker_portfolio_is_model(
	const TickerPortfolio *self
);

/**
 * TickerScreen:
 * @id: the stored id
 * @name: a unique name
 * @description: what it finds, or %NULL
 * @query: the LQL
 * @builtin: whether it ships with libreticker (data/screens) rather than
 *   being saved by the user
 *
 * A saved LQL query.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64  id;
	gchar  *name;
	gchar    *description;
	gchar    *query;
	gboolean  builtin;
} TickerScreen;

GType
ticker_screen_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_SCREEN (ticker_screen_get_type())

TickerScreen *
ticker_screen_ref(
	TickerScreen *self
);

void
ticker_screen_unref(
	TickerScreen *self
);

gint
ticker_screen_compare_names(
	const TickerScreen *a,
	const TickerScreen *b
);

#define TICKER_TYPE_COLLECTIONS (ticker_collections_get_type())

G_DECLARE_FINAL_TYPE(TickerCollections, ticker_collections, TICKER, COLLECTIONS, GObject)

TickerCollections *
ticker_collections_new(
	TickerStore *store
);

/* watchlists */

GPtrArray *
ticker_collections_list_watchlists(
	TickerCollections  *self,
	GError            **error
);

TickerWatchlist *
ticker_collections_get_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

gboolean
ticker_collections_create_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	const gchar        *notes,
	GError            **error
);

gboolean
ticker_collections_delete_watchlist(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

gboolean
ticker_collections_watch(
	TickerCollections    *self,
	const gchar          *watchlist,
	const gchar          *symbol,
	const gchar          *note,
	const TickerDecimal  *target_price,
	GError              **error
);

gboolean
ticker_collections_unwatch(
	TickerCollections  *self,
	const gchar        *watchlist,
	const gchar        *symbol,
	GError            **error
);

/* portfolios */

GPtrArray *
ticker_collections_list_portfolios(
	TickerCollections  *self,
	GError            **error
);

TickerPortfolio *
ticker_collections_get_portfolio(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

gboolean
ticker_collections_save_portfolio(
	TickerCollections  *self,
	TickerPortfolio    *portfolio,
	GError            **error
);

gboolean
ticker_collections_delete_portfolio(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

TickerPortfolio *
ticker_portfolio_new(
	const gchar *name
);

void
ticker_portfolio_add_target(
	TickerPortfolio *self,
	const gchar     *sleeve,
	gdouble          weight,
	const gchar     *selector
);

/* tags */

GStrv
ticker_collections_tags_of(
	TickerCollections *self,
	const gchar       *symbol
);

gboolean
ticker_collections_has_tag(
	TickerCollections *self,
	const gchar       *symbol,
	const gchar       *tag
);

GStrv
ticker_collections_symbols_tagged(
	TickerCollections *self,
	const gchar       *tag
);

gboolean
ticker_collections_tag(
	TickerCollections  *self,
	const gchar        *symbol,
	const gchar        *tag,
	GError            **error
);

gboolean
ticker_collections_untag(
	TickerCollections  *self,
	const gchar        *symbol,
	const gchar        *tag,
	GError            **error
);

gboolean
ticker_collections_set_computed_tags(
	TickerCollections    *self,
	const gchar          *symbol,
	const gchar * const  *tags,
	GError              **error
);

GPtrArray *
ticker_collections_list_tags(
	TickerCollections  *self,
	const gchar        *symbol,
	GError            **error
);

/* screens */

GPtrArray *
ticker_collections_list_screens(
	TickerCollections  *self,
	GError            **error
);

TickerScreen *
ticker_collections_get_screen(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

gboolean
ticker_collections_save_screen(
	TickerCollections  *self,
	const gchar        *name,
	const gchar        *description,
	const gchar        *query,
	GError            **error
);

gboolean
ticker_collections_delete_screen(
	TickerCollections  *self,
	const gchar        *name,
	GError            **error
);

/* selectors */

gboolean
ticker_collections_selector_matches(
	TickerCollections    *self,
	const gchar          *selector,
	const gchar          *symbol,
	TickerInstrumentKind  kind
);

gboolean
ticker_selector_is_valid(
	const gchar  *selector,
	GError      **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerWatchlist, ticker_watchlist_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerPortfolio, ticker_portfolio_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerScreen, ticker_screen_unref)

G_END_DECLS

#endif /* TICKER_COLLECTIONS_H */
