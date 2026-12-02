/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-invocation.h - one running command.
 *
 * Handed to a command's handler: validated arguments with typed getters,
 * the context to work in, a cancellable, and the way to complete (exactly
 * once, now or later, with a result or an error).
 */

#ifndef TICKER_COMMAND_INVOCATION_H
#define TICKER_COMMAND_INVOCATION_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../ticker-types.h"
#include "../value/ticker-day.h"
#include "../value/ticker-decimal.h"

G_BEGIN_DECLS

#define TICKER_TYPE_COMMAND_INVOCATION (ticker_command_invocation_get_type())

G_DECLARE_FINAL_TYPE(TickerCommandInvocation, ticker_command_invocation, TICKER,
	COMMAND_INVOCATION, GObject)

TickerCommandInvocation *
ticker_command_invocation_new(
	TickerContext        *context,
	TickerCommand        *command,
	TickerCommandRequest *request,
	GHashTable           *args,
	GTask                *task
);

TickerContext *
ticker_command_invocation_get_context(
	TickerCommandInvocation *self
);

TickerCommand *
ticker_command_invocation_get_command(
	TickerCommandInvocation *self
);

TickerCommandRequest *
ticker_command_invocation_get_request(
	TickerCommandInvocation *self
);

GCancellable *
ticker_command_invocation_get_cancellable(
	TickerCommandInvocation *self
);

gboolean
ticker_command_invocation_has_arg(
	TickerCommandInvocation *self,
	const gchar             *name
);

const gchar *
ticker_command_invocation_get_string(
	TickerCommandInvocation *self,
	const gchar             *name
);

const gchar * const *
ticker_command_invocation_get_strv(
	TickerCommandInvocation *self,
	const gchar             *name
);

gboolean
ticker_command_invocation_get_boolean(
	TickerCommandInvocation *self,
	const gchar             *name
);

gint64
ticker_command_invocation_get_int(
	TickerCommandInvocation *self,
	const gchar             *name
);

gdouble
ticker_command_invocation_get_double(
	TickerCommandInvocation *self,
	const gchar             *name
);

gint
ticker_command_invocation_get_enum(
	TickerCommandInvocation *self,
	const gchar             *name
);

TickerDay
ticker_command_invocation_get_day(
	TickerCommandInvocation *self,
	const gchar             *name
);

gboolean
ticker_command_invocation_get_decimal(
	TickerCommandInvocation *self,
	const gchar             *name,
	TickerDecimal           *value
);

void
ticker_command_invocation_return_result(
	TickerCommandInvocation *self,
	TickerCommandResult     *result
);

void
ticker_command_invocation_return_error(
	TickerCommandInvocation *self,
	GError                  *error
);

void
ticker_command_invocation_return_new_error(
	TickerCommandInvocation *self,
	gint                     code,
	const gchar             *format,
	...
) G_GNUC_PRINTF(3, 4);

gboolean
ticker_command_invocation_is_completed(
	TickerCommandInvocation *self
);

G_END_DECLS

#endif /* TICKER_COMMAND_INVOCATION_H */
