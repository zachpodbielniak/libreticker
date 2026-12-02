/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-context.h - the composition root: one per process (or per
 * embedding host).
 *
 * A context owns the configuration, the store, the market data service
 * and its providers, and the command registry, and announces everything
 * that changed on one ::event signal. Clients create a context, invoke
 * commands through it and refresh from its events.
 */

#ifndef TICKER_CONTEXT_H
#define TICKER_CONTEXT_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../ticker-types.h"
#include "../config/ticker-config.h"
#include "../store/ticker-store.h"
#include "../market/ticker-market-service.h"
#include "../ledger/ticker-ledger.h"
#include "../portfolio/ticker-collections.h"
#include "../portfolio/ticker-classifier.h"
#include "../strategy/ticker-strategy.h"
#include "../alert/ticker-alerts.h"
#include "../chat/ticker-chat-store.h"
#include "../chat/ticker-chat-agent.h"
#include "../command/ticker-command-registry.h"

G_BEGIN_DECLS

/**
 * TickerEventKind:
 * @TICKER_EVENT_MARKET_UPDATED: fresh market data was saved (see the
 *   event's capability and symbol)
 * @TICKER_EVENT_CONFIG_CHANGED: a setting changed (the event's detail
 *   names it, e.g. "theme")
 * @TICKER_EVENT_DATA_CHANGED: stored data changed (the detail names the
 *   kind of record)
 * @TICKER_EVENT_ALERT_FIRED: an alert fired (the symbol is the one it
 *   watches, if any; the detail is its message)
 *
 * What an event announces.
 */
typedef enum
{
	TICKER_EVENT_MARKET_UPDATED = 0,
	TICKER_EVENT_CONFIG_CHANGED,
	TICKER_EVENT_DATA_CHANGED,
	TICKER_EVENT_ALERT_FIRED
} TickerEventKind;

GType
ticker_event_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_EVENT_KIND (ticker_event_kind_get_type())

/**
 * TickerEvent:
 * @kind: what happened
 * @capability: for market updates, what was fetched
 * @symbol: (nullable): the symbol concerned, if any
 * @detail: (nullable): more about it (a setting name, a record kind)
 *
 * Something that changed, as #TickerContext::event announces it.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	TickerEventKind           kind;
	TickerProviderCapability  capability;
	gchar                    *symbol;
	gchar                    *detail;
} TickerEvent;

GType
ticker_event_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_EVENT (ticker_event_get_type())

TickerEvent *
ticker_event_new(
	TickerEventKind kind,
	const gchar    *symbol,
	const gchar    *detail
);

TickerEvent *
ticker_event_ref(
	TickerEvent *self
);

void
ticker_event_unref(
	TickerEvent *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerEvent, ticker_event_unref)

#define TICKER_TYPE_CONTEXT (ticker_context_get_type())

G_DECLARE_FINAL_TYPE(TickerContext, ticker_context, TICKER, CONTEXT, GObject)

TickerContext *
ticker_context_new(
	TickerConfig  *config,
	GError       **error
);

TickerConfig *
ticker_context_get_config(
	TickerContext *self
);

TickerStore *
ticker_context_get_store(
	TickerContext *self
);

TickerMarketService *
ticker_context_get_market(
	TickerContext *self
);

TickerCommandRegistry *
ticker_context_get_commands(
	TickerContext *self
);

GPtrArray *
ticker_context_get_catalog_problems(
	TickerContext *self
);

TickerChatStore *
ticker_context_get_chat_store(
	TickerContext *self
);

TickerChatAgent *
ticker_context_get_chat_agent(
	TickerContext *self
);

GPtrArray *
ticker_context_list_plugins(
	TickerContext *self
);

TickerAlerts *
ticker_context_get_alerts(
	TickerContext *self
);

void
ticker_context_check_alerts_async(
	TickerContext       *self,
	TickerDay            today,
	gboolean             force,
	gboolean             notify,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_context_check_alerts_finish(
	TickerContext  *self,
	GAsyncResult   *result,
	GStrv          *failures,
	GError        **error
);

GPtrArray *
ticker_context_list_strategies(
	TickerContext *self
);

TickerStrategy *
ticker_context_find_strategy(
	TickerContext  *self,
	const gchar    *name,
	GError        **error
);

GPtrArray *
ticker_context_list_presets(
	TickerContext *self
);

GPtrArray *
ticker_context_list_screens(
	TickerContext  *self,
	GError        **error
);

TickerScreen *
ticker_context_find_screen(
	TickerContext  *self,
	const gchar    *name,
	GError        **error
);

GPtrArray *
ticker_context_list_classifiers(
	TickerContext *self
);

TickerCollections *
ticker_context_get_collections(
	TickerContext *self
);

TickerLedger *
ticker_context_get_ledger(
	TickerContext *self
);

GPtrArray *
ticker_context_list_importers(
	TickerContext *self
);

TickerImporter *
ticker_context_find_importer(
	TickerContext *self,
	const gchar   *name
);

void
ticker_context_emit_event(
	TickerContext *self,
	TickerEvent   *event
);

void
ticker_context_invoke_async(
	TickerContext        *self,
	TickerCommandRequest *request,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
);

TickerCommandResult *
ticker_context_invoke_finish(
	TickerContext  *self,
	GAsyncResult   *result,
	GError        **error
);

TickerCommandResult *
ticker_context_invoke_sync(
	TickerContext         *self,
	TickerCommandRequest  *request,
	GCancellable          *cancellable,
	GError               **error
);

G_END_DECLS

#endif /* TICKER_CONTEXT_H */
