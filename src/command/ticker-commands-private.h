/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-private.h - registration of the built-in commands and
 * helpers shared by their implementations. Not installed.
 */

#ifndef TICKER_COMMANDS_PRIVATE_H
#define TICKER_COMMANDS_PRIVATE_H

#include "ticker.h"
#include "../config/ticker-yaml-private.h"

G_BEGIN_DECLS

void
ticker_commands_register_builtin(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_system(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_query(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_dashboard(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_market(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_dividends(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_plugin(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_chat(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_derivatives(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_alert(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_strategy(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_collections(
	TickerCommandRegistry *registry
);

void
ticker_commands_register_ledger(
	TickerCommandRegistry *registry
);

/* registers @command, which must not clash (built-ins are fixed) */
void
ticker_commands_add(
	TickerCommandRegistry *registry,
	TickerCommand         *command
);

/* the fetch policy from the standard "refresh" and "offline" switches */
TickerFetchPolicy
ticker_commands_policy(
	TickerCommandInvocation *invocation
);

/* adds the standard "refresh" and "offline" switches */
void
ticker_commands_add_policy_params(
	TickerCommand *command
);

/* LQL values for exact amounts and days */
LqlValue *
ticker_commands_decimal_value(
	const TickerDecimal *value
);

LqlValue *
ticker_commands_day_value(
	TickerDay day
);

LqlValue *
ticker_commands_string_value(
	const gchar *text
);

G_END_DECLS

#endif /* TICKER_COMMANDS_PRIVATE_H */
