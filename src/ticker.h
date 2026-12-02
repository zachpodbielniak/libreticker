/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker.h - the umbrella header of libticker, the libreticker library.
 *
 * Include only this header. Every public header checks TICKER_INSIDE (set
 * here) or TICKER_COMPILATION (set by the library build).
 */

#ifndef TICKER_H
#define TICKER_H

#define TICKER_INSIDE

#include <glib.h>
#include <glib-object.h>
#include <gio/gio.h>

#include "ticker-version.h"
#include "ticker-types.h"
#include "ticker-error.h"

#include "value/ticker-day.h"
#include "value/ticker-decimal.h"
#include "value/ticker-money.h"

#include "instrument/ticker-instrument.h"
#include "instrument/ticker-instruments.h"
#include "instrument/ticker-derivatives.h"
#include "instrument/ticker-option-pricing.h"

#include "market/ticker-market.h"

#include "provider/ticker-provider.h"
#include "provider/ticker-local-provider.h"
#include "provider/ticker-http-provider.h"
#include "providers/ticker-fixture-provider.h"
#include "providers/ticker-demo-provider.h"
#include "providers/ticker-yahoo-provider.h"
#include "providers/ticker-stooq-provider.h"
#include "providers/ticker-sec-provider.h"
#include "providers/ticker-alpha-vantage-provider.h"
#include "providers/ticker-finnhub-provider.h"
#include "providers/ticker-tiingo-provider.h"
#include "providers/ticker-fmp-provider.h"
#include "dividend/ticker-dividends.h"
#include "ledger/ticker-ledger-types.h"
#include "import/ticker-importer.h"
#include "ledger/ticker-ledger.h"
#include "portfolio/ticker-collections.h"
#include "portfolio/ticker-classifier.h"
#include "portfolio/ticker-valuation.h"
#include "strategy/ticker-strategy.h"
#include "forecast/ticker-forecast.h"
#include "alert/ticker-alerts.h"
#include "service/ticker-scheduler.h"
#include "service/ticker-dbus.h"
#include "plugin/ticker-plugin.h"
#include "chat/ticker-chat-store.h"
#include "chat/ticker-chat-providers.h"
#include "chat/ticker-markdown.h"
#include "chat/ticker-chat-agent.h"

#include "store/ticker-store.h"

#include "config/ticker-config.h"

#include "market/ticker-market-service.h"
#include "dividend/ticker-dividend-report.h"
#include "dividend/ticker-ffo.h"

#include "command/ticker-command-result.h"
#include "command/ticker-command.h"
#include "command/ticker-command-request.h"
#include "command/ticker-command-invocation.h"
#include "command/ticker-command-registry.h"
#include "command/ticker-command-line.h"

#include "core/ticker-context.h"

#include "lql/ticker-lql.h"
#include "theme/ticker-theme.h"
#include "dashboard/ticker-widget.h"

#undef TICKER_INSIDE

#endif /* TICKER_H */
