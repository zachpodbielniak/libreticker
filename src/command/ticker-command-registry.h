/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-registry.h - the catalogue of commands, and the one place
 * a request becomes an invocation.
 *
 * Every client invokes through the registry, so every request passes the
 * same checks: the command exists, every argument is a declared parameter
 * of the right type and range, required ones are present, symbols and
 * dates are normalised, and a destructive command is confirmed.
 */

#ifndef TICKER_COMMAND_REGISTRY_H
#define TICKER_COMMAND_REGISTRY_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>
#include <lql.h>

#include "../ticker-types.h"
#include "../value/ticker-day.h"

G_BEGIN_DECLS

#define TICKER_TYPE_COMMAND_REGISTRY (ticker_command_registry_get_type())

G_DECLARE_FINAL_TYPE(TickerCommandRegistry, ticker_command_registry, TICKER, COMMAND_REGISTRY,
	GObject)

TickerCommandRegistry *
ticker_command_registry_new(
	void
);

void
ticker_command_registry_add_builtin(
	TickerCommandRegistry *self
);

gboolean
ticker_command_registry_add(
	TickerCommandRegistry  *self,
	TickerCommand          *command,
	GError                **error
);

TickerCommand *
ticker_command_registry_lookup(
	TickerCommandRegistry *self,
	const gchar           *name
);

GPtrArray *
ticker_command_registry_list(
	TickerCommandRegistry *self
);

TickerCommand *
ticker_command_registry_resolve_words(
	TickerCommandRegistry *self,
	const gchar * const   *words,
	guint                 *n_consumed
);

void
ticker_command_registry_invoke_async(
	TickerCommandRegistry *self,
	TickerContext         *context,
	TickerCommandRequest  *request,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
);

TickerCommandResult *
ticker_command_registry_invoke_finish(
	TickerCommandRegistry  *self,
	GAsyncResult           *result,
	GError                **error
);

gchar *
ticker_command_registry_to_org(
	TickerCommandRegistry *self
);

LqlRecord *
ticker_command_describe(
	TickerCommand *command
);

gchar *
ticker_command_dup_json_schema(
	TickerCommand *command
);

TickerDay
ticker_day_parse_relative(
	const gchar  *text,
	TickerDay     today,
	GError      **error
);

G_END_DECLS

#endif /* TICKER_COMMAND_REGISTRY_H */
