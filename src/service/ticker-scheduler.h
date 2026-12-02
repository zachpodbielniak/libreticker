/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-scheduler.h - the daemon's schedule: refresh the quotes of what
 * is followed (watchlists, holdings, alerts) and check the alerts, each on
 * its own interval, on the thread-default main context of the caller of
 * ticker_scheduler_start().
 */

#ifndef TICKER_SCHEDULER_H
#define TICKER_SCHEDULER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../core/ticker-context.h"

G_BEGIN_DECLS

#define TICKER_TYPE_SCHEDULER (ticker_scheduler_get_type())

G_DECLARE_FINAL_TYPE(TickerScheduler, ticker_scheduler, TICKER, SCHEDULER, GObject)

TickerScheduler *
ticker_scheduler_new(
	TickerContext *context
);

TickerContext *
ticker_scheduler_get_context(
	TickerScheduler *self
);

guint
ticker_scheduler_get_refresh_interval(
	TickerScheduler *self
);

void
ticker_scheduler_set_refresh_interval(
	TickerScheduler *self,
	guint            seconds
);

guint
ticker_scheduler_get_alert_interval(
	TickerScheduler *self
);

void
ticker_scheduler_set_alert_interval(
	TickerScheduler *self,
	guint            seconds
);

gboolean
ticker_scheduler_get_notify(
	TickerScheduler *self
);

void
ticker_scheduler_set_notify(
	TickerScheduler *self,
	gboolean         notify
);

GStrv
ticker_scheduler_dup_followed(
	TickerScheduler  *self,
	GError          **error
);

void
ticker_scheduler_start(
	TickerScheduler *self
);

void
ticker_scheduler_stop(
	TickerScheduler *self
);

gboolean
ticker_scheduler_is_running(
	TickerScheduler *self
);

void
ticker_scheduler_refresh_async(
	TickerScheduler     *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gint
ticker_scheduler_refresh_finish(
	TickerScheduler  *self,
	GAsyncResult     *result,
	GError          **error
);

void
ticker_scheduler_run_once_async(
	TickerScheduler     *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
ticker_scheduler_run_once_finish(
	TickerScheduler  *self,
	GAsyncResult     *result,
	GError          **error
);

G_END_DECLS

#endif /* TICKER_SCHEDULER_H */
