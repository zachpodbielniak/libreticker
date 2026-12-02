/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-alerts.h - alert rules: conditions on prices, yields, dividends
 * and portfolios, checked on demand or by the daemon, each firing at most
 * once a day.
 *
 *   price-above, price-below     a symbol's latest price crosses a threshold
 *   change-beyond                a symbol moves more than threshold percent today
 *   yield-above                  a symbol's forward dividend yield is above
 *                                threshold (a fraction, 0.05)
 *   ex-dividend-within           a symbol's next ex-dividend day is within
 *                                threshold days
 *   drift-beyond                 a portfolio's sleeve drifts more than
 *                                threshold percent points from its target
 *
 * A rule may name a notify command: when it fires, the command runs with
 * the alert's message as its last argument and TICKER_ALERT_NAME,
 * TICKER_ALERT_MESSAGE, TICKER_ALERT_SYMBOL and TICKER_ALERT_VALUE in its
 * environment (receipt-print, notify-send, a podomation hook).
 */

#ifndef TICKER_ALERTS_H
#define TICKER_ALERTS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../store/ticker-store.h"
#include "../market/ticker-market-service.h"
#include "../ledger/ticker-ledger.h"
#include "../portfolio/ticker-collections.h"

G_BEGIN_DECLS

/**
 * TickerAlertKind:
 * @TICKER_ALERT_PRICE_ABOVE: the price is above the threshold
 * @TICKER_ALERT_PRICE_BELOW: the price is below the threshold
 * @TICKER_ALERT_CHANGE_BEYOND: today's move exceeds threshold percent, either way
 * @TICKER_ALERT_YIELD_ABOVE: the forward yield is above the threshold (a fraction)
 * @TICKER_ALERT_EX_DIVIDEND_WITHIN: the next ex-dividend day is within threshold days
 * @TICKER_ALERT_DRIFT_BEYOND: a sleeve of the portfolio drifts past threshold points
 *
 * What an alert watches.
 */
typedef enum
{
	TICKER_ALERT_PRICE_ABOVE = 0,
	TICKER_ALERT_PRICE_BELOW,
	TICKER_ALERT_CHANGE_BEYOND,
	TICKER_ALERT_YIELD_ABOVE,
	TICKER_ALERT_EX_DIVIDEND_WITHIN,
	TICKER_ALERT_DRIFT_BEYOND
} TickerAlertKind;

GType
ticker_alert_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ALERT_KIND (ticker_alert_kind_get_type())

/**
 * TickerAlertRule:
 * @id: the stored id
 * @name: a unique name
 * @kind: what it watches
 * @symbol: (nullable): the symbol, for every kind but drift-beyond
 * @portfolio: (nullable): the portfolio, for drift-beyond
 * @threshold: the threshold (see #TickerAlertKind)
 * @notify: (nullable): a command run when it fires
 * @enabled: whether it is checked
 * @last_fired: the day it last fired, or %TICKER_DAY_NONE
 *
 * An alert rule.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64           id;
	gchar           *name;
	TickerAlertKind  kind;
	gchar           *symbol;
	gchar           *portfolio;
	gdouble          threshold;
	gchar           *notify;
	gboolean         enabled;
	TickerDay        last_fired;
} TickerAlertRule;

GType
ticker_alert_rule_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ALERT_RULE (ticker_alert_rule_get_type())

TickerAlertRule *
ticker_alert_rule_new(
	const gchar     *name,
	TickerAlertKind  kind,
	gdouble          threshold
);

TickerAlertRule *
ticker_alert_rule_ref(
	TickerAlertRule *self
);

void
ticker_alert_rule_unref(
	TickerAlertRule *self
);

/**
 * TickerAlert:
 * @rule: the rule that fired
 * @message: what happened, in a sentence
 * @value: the value that crossed the threshold
 * @day: the day it fired
 *
 * A rule that fired.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	TickerAlertRule *rule;
	gchar           *message;
	gdouble          value;
	TickerDay        day;
} TickerAlert;

GType
ticker_alert_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ALERT (ticker_alert_get_type())

TickerAlert *
ticker_alert_ref(
	TickerAlert *self
);

void
ticker_alert_unref(
	TickerAlert *self
);

gboolean
ticker_alert_notify(
	TickerAlert  *self,
	GError      **error
);

#define TICKER_TYPE_ALERTS (ticker_alerts_get_type())

G_DECLARE_FINAL_TYPE(TickerAlerts, ticker_alerts, TICKER, ALERTS, GObject)

TickerAlerts *
ticker_alerts_new(
	TickerStore *store
);

GPtrArray *
ticker_alerts_list(
	TickerAlerts  *self,
	GError       **error
);

TickerAlertRule *
ticker_alerts_find(
	TickerAlerts  *self,
	const gchar   *name,
	GError       **error
);

gboolean
ticker_alerts_add(
	TickerAlerts     *self,
	TickerAlertRule  *rule,
	GError          **error
);

gboolean
ticker_alerts_delete(
	TickerAlerts  *self,
	const gchar   *name,
	GError       **error
);

gboolean
ticker_alerts_set_enabled(
	TickerAlerts  *self,
	const gchar   *name,
	gboolean       enabled,
	GError       **error
);

void
ticker_alerts_check_async(
	TickerAlerts        *self,
	TickerMarketService *market,
	TickerCollections   *collections,
	TickerLedger        *ledger,
	TickerDay            today,
	gboolean             force,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_alerts_check_finish(
	TickerAlerts  *self,
	GAsyncResult  *result,
	GError       **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerAlertRule, ticker_alert_rule_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerAlert, ticker_alert_unref)

G_END_DECLS

#endif /* TICKER_ALERTS_H */
