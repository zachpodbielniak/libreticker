/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-request.h - a request to run a command: its name and
 * arguments, as a client gathered them.
 *
 * Arguments may be typed values or plain text: text is what a command
 * line, a form field or an MCP call naturally provides, and the registry
 * converts it to each parameter's type (and reports what it cannot).
 */

#ifndef TICKER_COMMAND_REQUEST_H
#define TICKER_COMMAND_REQUEST_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>
#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

GType
ticker_command_request_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_COMMAND_REQUEST (ticker_command_request_get_type())

TickerCommandRequest *
ticker_command_request_new(
	const gchar *command
);

TickerCommandRequest *
ticker_command_request_ref(
	TickerCommandRequest *self
);

void
ticker_command_request_unref(
	TickerCommandRequest *self
);

const gchar *
ticker_command_request_get_command(
	TickerCommandRequest *self
);

void
ticker_command_request_set_text(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar          *text
);

void
ticker_command_request_append_text(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar          *text
);

void
ticker_command_request_set_value(
	TickerCommandRequest *self,
	const gchar          *name,
	const GValue         *value
);

void
ticker_command_request_set_boolean(
	TickerCommandRequest *self,
	const gchar          *name,
	gboolean              value
);

void
ticker_command_request_set_int(
	TickerCommandRequest *self,
	const gchar          *name,
	gint64                value
);

void
ticker_command_request_set_strv(
	TickerCommandRequest *self,
	const gchar          *name,
	const gchar * const  *value
);

gboolean
ticker_command_request_set_from_record(
	TickerCommandRequest  *self,
	LqlRecord             *record,
	GError               **error
);

GStrv
ticker_command_request_list_args(
	TickerCommandRequest *self
);

const GValue *
ticker_command_request_get_arg(
	TickerCommandRequest *self,
	const gchar          *name,
	gboolean             *is_text
);

void
ticker_command_request_set_confirmed(
	TickerCommandRequest *self,
	gboolean              confirmed
);

gboolean
ticker_command_request_get_confirmed(
	TickerCommandRequest *self
);

void
ticker_command_request_set_origin(
	TickerCommandRequest *self,
	const gchar          *origin
);

const gchar *
ticker_command_request_get_origin(
	TickerCommandRequest *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerCommandRequest, ticker_command_request_unref)

G_END_DECLS

#endif /* TICKER_COMMAND_REQUEST_H */
