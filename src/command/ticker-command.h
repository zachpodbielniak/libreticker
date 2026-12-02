/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command.h - one operation every client can invoke.
 *
 * A command has a dotted name ("quote.get"), a summary and help, flags
 * saying what it touches, and typed parameters. Parameters are GParamSpecs,
 * which already carry type, range, default, enum choices and description;
 * libticker adds a semantic kind (a symbol, a day, an exact decimal, an
 * LQL query) and whether the parameter is required or positional. From
 * that one declaration the CLI builds its arguments and help, the GTK
 * command palette its forms, and an MCP adapter its JSON Schema.
 */

#ifndef TICKER_COMMAND_H
#define TICKER_COMMAND_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerCommandFlags:
 * @TICKER_COMMAND_FLAG_NONE: no flags
 * @TICKER_COMMAND_FLAG_READ_ONLY: changes nothing stored (the cache aside)
 * @TICKER_COMMAND_FLAG_MUTATES: changes stored data (accounts, portfolios, settings)
 * @TICKER_COMMAND_FLAG_NETWORK: may contact data providers
 * @TICKER_COMMAND_FLAG_DESTRUCTIVE: deletes or overwrites data; refused
 *   unless the request is confirmed
 * @TICKER_COMMAND_FLAG_LONG_RUNNING: may take seconds or more; clients
 *   show progress and offer cancellation
 *
 * What a command does, for clients and for authority checks (an AI client
 * may be allowed read-only commands only).
 */
typedef enum /*< flags >*/
{
	TICKER_COMMAND_FLAG_NONE         = 0,
	TICKER_COMMAND_FLAG_READ_ONLY    = 1 << 0,
	TICKER_COMMAND_FLAG_MUTATES      = 1 << 1,
	TICKER_COMMAND_FLAG_NETWORK      = 1 << 2,
	TICKER_COMMAND_FLAG_DESTRUCTIVE  = 1 << 3,
	TICKER_COMMAND_FLAG_LONG_RUNNING = 1 << 4
} TickerCommandFlags;

GType
ticker_command_flags_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_COMMAND_FLAGS (ticker_command_flags_get_type())

/**
 * TickerParamKind:
 * @TICKER_PARAM_KIND_PLAIN: no special meaning
 * @TICKER_PARAM_KIND_SYMBOL: a trading symbol; normalised and validated
 * @TICKER_PARAM_KIND_SYMBOLS: a list of symbols (a strv parameter)
 * @TICKER_PARAM_KIND_DAY: a date: ISO, US, "today", "yesterday" or an
 *   offset such as "-30d", "-6m", "-5y"; normalised to ISO
 * @TICKER_PARAM_KIND_DECIMAL: an exact decimal amount
 * @TICKER_PARAM_KIND_QUERY: LQL text
 * @TICKER_PARAM_KIND_PATH: a file path
 *
 * What a parameter's value means, beyond its GType.
 */
typedef enum
{
	TICKER_PARAM_KIND_PLAIN = 0,
	TICKER_PARAM_KIND_SYMBOL,
	TICKER_PARAM_KIND_SYMBOLS,
	TICKER_PARAM_KIND_DAY,
	TICKER_PARAM_KIND_DECIMAL,
	TICKER_PARAM_KIND_QUERY,
	TICKER_PARAM_KIND_PATH
} TickerParamKind;

GType
ticker_param_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PARAM_KIND (ticker_param_kind_get_type())

/**
 * TickerParamFlags:
 * @TICKER_PARAM_FLAG_NONE: optional, named
 * @TICKER_PARAM_FLAG_REQUIRED: must be given
 * @TICKER_PARAM_FLAG_POSITIONAL: may be given without its name on the
 *   command line, in declaration order; a list parameter takes the rest
 * @TICKER_PARAM_FLAG_VERBATIM: a list's elements are taken as given, not
 *   split on commas (for elements that contain commas themselves)
 *
 * How a parameter is given.
 */
typedef enum /*< flags >*/
{
	TICKER_PARAM_FLAG_NONE       = 0,
	TICKER_PARAM_FLAG_REQUIRED   = 1 << 0,
	TICKER_PARAM_FLAG_POSITIONAL = 1 << 1,
	TICKER_PARAM_FLAG_VERBATIM   = 1 << 2
} TickerParamFlags;

GType
ticker_param_flags_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_PARAM_FLAGS (ticker_param_flags_get_type())

/**
 * TickerCommandFunc:
 * @invocation: the invocation: its arguments, context and completion
 * @user_data: the data given with the handler
 *
 * Runs a command. It must complete @invocation exactly once, now or
 * later, with ticker_command_invocation_return_result() or an error.
 */
typedef void (*TickerCommandFunc)(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
);

#define TICKER_TYPE_COMMAND (ticker_command_get_type())

G_DECLARE_FINAL_TYPE(TickerCommand, ticker_command, TICKER, COMMAND, GObject)

TickerCommand *
ticker_command_new(
	const gchar        *name,
	const gchar        *summary,
	TickerCommandFlags  flags,
	TickerCommandFunc   func,
	gpointer            user_data,
	GDestroyNotify      destroy
);

gboolean
ticker_command_name_is_valid(
	const gchar *name
);

const gchar *
ticker_command_get_name(
	TickerCommand *self
);

const gchar *
ticker_command_get_summary(
	TickerCommand *self
);

const gchar *
ticker_command_get_description(
	TickerCommand *self
);

void
ticker_command_set_description(
	TickerCommand *self,
	const gchar   *description
);

gchar *
ticker_command_dup_category(
	TickerCommand *self
);

TickerCommandFlags
ticker_command_get_flags(
	TickerCommand *self
);

void
ticker_command_add_example(
	TickerCommand *self,
	const gchar   *example
);

const gchar * const *
ticker_command_get_examples(
	TickerCommand *self
);

void
ticker_command_add_param(
	TickerCommand    *self,
	GParamSpec       *pspec,
	TickerParamKind   kind,
	TickerParamFlags  flags
);

void
ticker_command_add_string(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamKind   kind,
	TickerParamFlags  flags,
	const gchar      *default_value
);

void
ticker_command_add_strv(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamKind   kind,
	TickerParamFlags  flags
);

void
ticker_command_add_boolean(
	TickerCommand *self,
	const gchar   *name,
	const gchar   *description,
	gboolean       default_value
);

void
ticker_command_add_int(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	gint64            minimum,
	gint64            maximum,
	gint64            default_value
);

void
ticker_command_add_double(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	gdouble           minimum,
	gdouble           maximum,
	gdouble           default_value
);

void
ticker_command_add_enum(
	TickerCommand    *self,
	const gchar      *name,
	const gchar      *description,
	TickerParamFlags  flags,
	GType             enum_type,
	gint              default_value
);

GPtrArray *
ticker_command_get_params(
	TickerCommand *self
);

GParamSpec *
ticker_command_find_param(
	TickerCommand *self,
	const gchar   *name
);

TickerParamKind
ticker_param_get_kind(
	GParamSpec *pspec
);

TickerParamFlags
ticker_param_get_flags(
	GParamSpec *pspec
);

void
ticker_command_invoke(
	TickerCommand           *self,
	TickerCommandInvocation *invocation
);

G_END_DECLS

#endif /* TICKER_COMMAND_H */
