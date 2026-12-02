/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dbus.h - the command system over D-Bus.
 *
 * TickerDBusService exports a context's commands on a connection as the
 * org.libreticker.Ticker1 interface at /org/libreticker/Ticker1:
 *
 *   Run(as words, b confirmed, s format) -> (s output, as warnings)
 *       a command as typed after "libreticker" ("quote get KO"), its
 *       result formatted as text, yaml, json or csv
 *   ListCommands() -> (as names)
 *   Event(s kind, s symbol, s detail)        signal: every context event
 *   Version                                  property
 *
 * Failures are D-Bus errors named org.libreticker.Ticker1.Error.<Code>,
 * mapped back to the TICKER_ERROR domain on the calling side.
 */

#ifndef TICKER_DBUS_H
#define TICKER_DBUS_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../core/ticker-context.h"

G_BEGIN_DECLS

/**
 * TICKER_DBUS_NAME:
 *
 * The well-known bus name libretickerd owns.
 */
#define TICKER_DBUS_NAME "org.libreticker.Ticker1"

/**
 * TICKER_DBUS_PATH:
 *
 * The object path of the service.
 */
#define TICKER_DBUS_PATH "/org/libreticker/Ticker1"

/**
 * TICKER_DBUS_INTERFACE:
 *
 * The interface name.
 */
#define TICKER_DBUS_INTERFACE "org.libreticker.Ticker1"

#define TICKER_TYPE_DBUS_SERVICE (ticker_dbus_service_get_type())

G_DECLARE_FINAL_TYPE(TickerDBusService, ticker_dbus_service, TICKER, DBUS_SERVICE, GObject)

void
ticker_dbus_error_ensure(
	void
);

const gchar *
ticker_dbus_introspection_xml(
	void
);

TickerDBusService *
ticker_dbus_service_new(
	TickerContext *context
);

gboolean
ticker_dbus_service_export(
	TickerDBusService  *self,
	GDBusConnection    *connection,
	GError            **error
);

void
ticker_dbus_service_unexport(
	TickerDBusService *self
);

gchar *
ticker_dbus_run_sync(
	GDBusConnection      *connection,
	const gchar * const  *words,
	gboolean              confirmed,
	const gchar          *format,
	GStrv                *warnings,
	GCancellable         *cancellable,
	GError              **error
);

G_END_DECLS

#endif /* TICKER_DBUS_H */
