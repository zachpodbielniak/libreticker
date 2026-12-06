/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-types.h - forward declarations of the libticker types, so headers
 * can name each other without include cycles.
 */

#ifndef TICKER_TYPES_H
#define TICKER_TYPES_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

/* the command system and the context refer to each other */
typedef struct _TickerContext TickerContext;
typedef struct _TickerCommand TickerCommand;
typedef struct _TickerCommandInvocation TickerCommandInvocation;
typedef struct _TickerCommandRegistry TickerCommandRegistry;
typedef struct _TickerCommandRequest TickerCommandRequest;
typedef struct _TickerCommandResult TickerCommandResult;
typedef struct _TickerDashboardPanel TickerDashboardPanel;

G_END_DECLS

#endif /* TICKER_TYPES_H */
