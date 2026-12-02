/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-classifier.h - classifiers: what tags a symbol earns from its
 * data.
 *
 * A TickerClassifier looks at what is known of a symbol -- its profile and
 * its dividend record -- and names the tags it earns. Three ship:
 *
 *   dividends  dividend_king (50+ consecutive years of increases),
 *              dividend_aristocrat (25+), dividend_achiever (10+),
 *              dividend_grower (5+), dividend_cut (a cut in the last five
 *              complete years) -- companies only, not funds or money
 *              markets -- and dividend_payer, monthly_dividend
 *   profile    reit, mlp, bdc, etf, mutual_fund, closed_end_fund,
 *              money_market, sector_<name>
 *   lists      the tag lists of the "tags" catalogue (data/tags/ (YAML) and
 *              ~/.config/libreticker/tags/), for what data cannot tell
 *
 * ticker_classify_async() runs every classifier over some symbols and
 * stores the tags each earns as its computed tags.
 */

#ifndef TICKER_CLASSIFIER_H
#define TICKER_CLASSIFIER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../market/ticker-market-service.h"
#include "../dividend/ticker-dividends.h"
#include "ticker-collections.h"

G_BEGIN_DECLS

#define TICKER_TYPE_CLASSIFIER (ticker_classifier_get_type())

G_DECLARE_INTERFACE(TickerClassifier, ticker_classifier, TICKER, CLASSIFIER, GObject)

/**
 * TickerClassifierInterface:
 * @g_iface: the parent interface
 * @get_name: the classifier's name
 * @classify: adds the tags @symbol earns to @tags
 *
 * What a classifier implements.
 */
struct _TickerClassifierInterface
{
	GTypeInterface g_iface;

	const gchar *(*get_name)(TickerClassifier          *self);
	void         (*classify)(TickerClassifier          *self,
	                         const gchar               *symbol,
	                         const TickerProfile       *profile,
	                         const TickerDividendStats *stats,
	                         GPtrArray                 *tags);

	/*< private >*/
	gpointer padding[8];
};

const gchar *
ticker_classifier_get_name(
	TickerClassifier *self
);

void
ticker_classifier_classify(
	TickerClassifier          *self,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats,
	GPtrArray                 *tags
);

#define TICKER_TYPE_DIVIDEND_CLASSIFIER (ticker_dividend_classifier_get_type())

G_DECLARE_FINAL_TYPE(TickerDividendClassifier, ticker_dividend_classifier, TICKER, DIVIDEND_CLASSIFIER, GObject)

TickerDividendClassifier *
ticker_dividend_classifier_new(
	TickerDay today
);

#define TICKER_TYPE_PROFILE_CLASSIFIER (ticker_profile_classifier_get_type())

G_DECLARE_FINAL_TYPE(TickerProfileClassifier, ticker_profile_classifier, TICKER, PROFILE_CLASSIFIER, GObject)

TickerProfileClassifier *
ticker_profile_classifier_new(
	void
);

#define TICKER_TYPE_LIST_CLASSIFIER (ticker_list_classifier_get_type())

G_DECLARE_FINAL_TYPE(TickerListClassifier, ticker_list_classifier, TICKER, LIST_CLASSIFIER, GObject)

TickerListClassifier *
ticker_list_classifier_new_from_data(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
);

const gchar *
ticker_list_classifier_get_tag(
	TickerListClassifier *self
);

const gchar * const *
ticker_list_classifier_get_symbols(
	TickerListClassifier *self
);

GStrv
ticker_classifiers_apply(
	GPtrArray                 *classifiers,
	const gchar               *symbol,
	const TickerProfile       *profile,
	const TickerDividendStats *stats
);

void
ticker_classify_async(
	TickerMarketService  *market,
	TickerCollections    *collections,
	GPtrArray            *classifiers,
	const gchar * const  *symbols,
	TickerFetchPolicy     policy,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
);

GHashTable *
ticker_classify_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GError              **error
);

G_END_DECLS

#endif /* TICKER_CLASSIFIER_H */
