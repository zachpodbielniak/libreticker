/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-term.c - the terminal: ncurses, driven by the GLib main loop.
 *
 * Input is read when stdin is readable (g_unix_fd_add), each key handed
 * to the app, then one frame drawn. Answers arriving later ask for a
 * redraw, coalesced into one idle. A resize (SIGWINCH) and SIGINT,
 * SIGTERM, SIGHUP go through g_unix_signal_add, so they are handled in the
 * loop. The terminal is restored on every way out: the loop ending, a
 * signal, and atexit() for anything else.
 *
 * Colours: each TickerTuiStyle is an ncurses colour pair made from the
 * theme -- the nearest of the xterm-256 colours on a 256-colour terminal,
 * else the eight basic ones.
 */

#include <locale.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <glib-unix.h>

#define NCURSES_WIDECHAR 1
#include <ncurses.h>

#include "ticker-tui.h"
#include "chart/lql-chart-text.h"
#include "ticker-tui-term.h"

typedef struct
{
	TickerTuiApp  *app;
	GMainLoop     *loop;
	TickerTuiGrid *grid;
	guint          redraw_id;
	gchar         *theme_name;   /* the theme the colour pairs are made from */
} Term;

static gboolean term_active = FALSE;

/* restores the terminal, once */
static void
restore_terminal(void)
{
	if (term_active) {
		term_active = FALSE;
		endwin();
	}
}

/* the nearest of the eight basic colours to 0xRRGGBB */
static short
basic_colour(
	guint rgb
){
	guint r = (rgb >> 16) & 0xff;
	guint g = (rgb >> 8) & 0xff;
	guint b = rgb & 0xff;
	guint bright = MAX(r, MAX(g, b));
	short colour = 0;

	if (bright < 60)
		return COLOR_BLACK;
	if (r * 2 > bright)
		colour |= COLOR_RED;
	if (g * 2 > bright)
		colour |= COLOR_GREEN;
	if (b * 2 > bright)
		colour |= COLOR_BLUE;
	return colour;
}

static short
colour_of(
	guint rgb
){
	if (COLORS >= 256)
		return (short)lql_chart_xterm_colour(rgb);
	return basic_colour(rgb);
}

/* a colour pair a style (pair = style + 1) */
static void
make_pairs(
	Term *term
){
	TickerTheme *theme = ticker_tui_app_get_theme(term->app);
	guint style;

	if (!has_colors())
		return;
	for (style = 0; style < TICKER_TUI_STYLE_LAST; style++) {
		guint fg;
		guint bg;

		ticker_tui_style_colours(theme, (TickerTuiStyle)style, &fg, &bg);
		init_pair((short)(style + 1), colour_of(fg), colour_of(bg));
	}
	g_free(term->theme_name);
	term->theme_name = g_strdup(theme->name);
}

/* copies the frame to the screen */
static void
draw(
	Term *term
){
	gint rows;
	gint cols;
	guint x;
	guint y;

	getmaxyx(stdscr, rows, cols);
	if (term->grid == NULL || term->grid->width != (guint)cols || term->grid->height != (guint)rows) {
		ticker_tui_grid_free(term->grid);
		term->grid = ticker_tui_grid_new((guint)MAX(cols, 1), (guint)MAX(rows, 1));
	}
	if (g_strcmp0(term->theme_name, ticker_tui_app_get_theme(term->app)->name) != 0)
		make_pairs(term);
	ticker_tui_app_draw(term->app, term->grid);
	for (y = 0; y < term->grid->height; y++)
		for (x = 0; x < term->grid->width; x++) {
			const TickerTuiCell *cell = &term->grid->cells[(gsize)y * term->grid->width + x];
			wchar_t text[2];
			cchar_t wide;
			attr_t attributes = cell->bold ? A_BOLD : A_NORMAL;

			/* the right half of a wide character is drawn with it */
			if (cell->glyph == 0)
				continue;
			text[0] = (wchar_t)cell->glyph;
			text[1] = 0;
			setcchar(&wide, text, attributes, has_colors() ? (short)(cell->style + 1) : 0, NULL);
			/* the bottom right cell cannot be written without scrolling */
			if (y == term->grid->height - 1 && x == term->grid->width - 1)
				continue;
			mvadd_wch((int)y, (int)x, &wide);
		}
	refresh();
}

static gboolean
on_redraw(
	gpointer user_data
){
	Term *term = user_data;

	term->redraw_id = 0;
	draw(term);
	return G_SOURCE_REMOVE;
}

/* an answer arrived: one redraw when the loop is idle */
static gboolean
schedule_redraw(
	gpointer user_data
){
	Term *term = user_data;

	if (term->redraw_id == 0)
		term->redraw_id = g_idle_add(on_redraw, term);
	return G_SOURCE_REMOVE;
}

/* an ncurses key as a TickerTuiKey */
static gunichar
translate(
	gint    status,
	wint_t  key
){
	if (status == KEY_CODE_YES) {
		switch (key) {
		case KEY_ENTER:
			return TICKER_TUI_KEY_ENTER;
		case KEY_BACKSPACE:
			return TICKER_TUI_KEY_BACKSPACE;
		case KEY_DC:
			return TICKER_TUI_KEY_DELETE;
		case KEY_BTAB:
			return TICKER_TUI_KEY_BACKTAB;
		case KEY_UP:
			return TICKER_TUI_KEY_UP;
		case KEY_DOWN:
			return TICKER_TUI_KEY_DOWN;
		case KEY_LEFT:
			return TICKER_TUI_KEY_LEFT;
		case KEY_RIGHT:
			return TICKER_TUI_KEY_RIGHT;
		case KEY_HOME:
			return TICKER_TUI_KEY_HOME;
		case KEY_END:
			return TICKER_TUI_KEY_END;
		case KEY_PPAGE:
			return TICKER_TUI_KEY_PAGE_UP;
		case KEY_NPAGE:
			return TICKER_TUI_KEY_PAGE_DOWN;
		default:
			return TICKER_TUI_KEY_NONE;
		}
	}
	switch (key) {
	case '\n':
	case '\r':
		return TICKER_TUI_KEY_ENTER;
	case 27:
		return TICKER_TUI_KEY_ESCAPE;
	case 127:
	case 8:
		return TICKER_TUI_KEY_BACKSPACE;
	case '\t':
		return TICKER_TUI_KEY_TAB;
	case 3:
		return TICKER_TUI_KEY_CTRL_C;
	case 12:
		return TICKER_TUI_KEY_CTRL_L;
	case 21:
		return TICKER_TUI_KEY_CTRL_U;
	case 23:
		return TICKER_TUI_KEY_CTRL_W;
	default:
		return key >= 0x20 ? (gunichar)key : TICKER_TUI_KEY_NONE;
	}
}

static gboolean
on_input(
	gint         fd,
	GIOCondition condition,
	gpointer     user_data
){
	Term *term = user_data;
	wint_t key;
	gint status;

	(void)fd;
	if ((condition & (G_IO_HUP | G_IO_ERR)) != 0) {
		g_main_loop_quit(term->loop);
		return G_SOURCE_REMOVE;
	}
	while ((status = get_wch(&key)) != ERR) {
		gunichar translated = translate(status, key);

		if (translated == TICKER_TUI_KEY_CTRL_L)
			clearok(curscr, TRUE);
		else if (translated != TICKER_TUI_KEY_NONE)
			ticker_tui_app_key(term->app, translated);
		if (ticker_tui_app_wants_quit(term->app)) {
			g_main_loop_quit(term->loop);
			return G_SOURCE_REMOVE;
		}
	}
	draw(term);
	return G_SOURCE_CONTINUE;
}

static gboolean
on_resize(
	gpointer user_data
){
	Term *term = user_data;
	struct winsize size;

	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_row > 0 && size.ws_col > 0)
		resizeterm(size.ws_row, size.ws_col);
	clear();
	draw(term);
	return G_SOURCE_CONTINUE;
}

static gboolean
on_quit_signal(
	gpointer user_data
){
	Term *term = user_data;

	g_main_loop_quit(term->loop);
	return G_SOURCE_CONTINUE;
}

/**
 * ticker_tui_term_run:
 * @app: the app
 *
 * Runs the app in the terminal until it quits.
 *
 * Returns: the exit status
 */
gint
ticker_tui_term_run(
	TickerTuiApp *app
){
	Term term;
	guint input_id;
	guint resize_id;
	guint signal_ids[3];

	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
		g_printerr("libreticker-tui: needs a terminal (use --snapshot FILE to draw one frame without one)\n");
		return 2;
	}
	memset(&term, 0, sizeof(term));
	term.app = app;
	term.loop = g_main_loop_new(NULL, FALSE);

	initscr();
	term_active = TRUE;
	atexit(restore_terminal);
	raw();
	noecho();
	nonl();
	keypad(stdscr, TRUE);
	nodelay(stdscr, TRUE);
	set_escdelay(25);
	curs_set(0);
	if (has_colors()) {
		start_color();
		use_default_colors();
	}
	ticker_tui_app_set_redraw(app, schedule_redraw, &term);

	input_id = g_unix_fd_add(STDIN_FILENO, G_IO_IN | G_IO_HUP | G_IO_ERR, on_input, &term);
	resize_id = g_unix_signal_add(SIGWINCH, on_resize, &term);
	signal_ids[0] = g_unix_signal_add(SIGINT, on_quit_signal, &term);
	signal_ids[1] = g_unix_signal_add(SIGTERM, on_quit_signal, &term);
	signal_ids[2] = g_unix_signal_add(SIGHUP, on_quit_signal, &term);
	draw(&term);
	g_main_loop_run(term.loop);

	ticker_tui_app_set_redraw(app, NULL, NULL);
	g_source_remove(input_id);
	g_source_remove(resize_id);
	g_source_remove(signal_ids[0]);
	g_source_remove(signal_ids[1]);
	g_source_remove(signal_ids[2]);
	if (term.redraw_id != 0)
		g_source_remove(term.redraw_id);
	restore_terminal();
	ticker_tui_grid_free(term.grid);
	g_free(term.theme_name);
	g_main_loop_unref(term.loop);
	return 0;
}
