/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-term.h - running the TUI in a terminal (ncurses). Kept out of
 * ticker-tui.h so the app, its drawing and its tests need no ncurses.
 */

#ifndef TICKER_TUI_TERM_H
#define TICKER_TUI_TERM_H

#include "ticker-tui.h"

G_BEGIN_DECLS

gint
ticker_tui_term_run(
	TickerTuiApp *app
);

G_END_DECLS

#endif /* TICKER_TUI_TERM_H */
