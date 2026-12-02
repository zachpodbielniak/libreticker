/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui.h - libreticker-tui: a terminal client over the command
 * system.
 *
 * Every frame is drawn into a TickerTuiGrid -- a rectangle of cells, each
 * a character and a style -- by code that knows nothing of terminals. The
 * terminal layer (ticker-tui-term.c, ncurses) only copies a grid to the
 * screen and turns keys into TickerTuiKey values; --snapshot writes a grid
 * to a file instead. So the whole client runs, and is tested, without a
 * terminal.
 */

#ifndef TICKER_TUI_H
#define TICKER_TUI_H

#include <ticker.h>

G_BEGIN_DECLS

/* ---------------------------------------------------------------------------
 * The grid
 * ------------------------------------------------------------------------- */

/*
 * TickerTuiStyle:
 * What a cell is, for colour: the terminal layer maps each to the theme's
 * colours (ncurses colour pairs), a snapshot to ANSI escapes or nothing.
 */
typedef enum
{
	TICKER_TUI_STYLE_NORMAL = 0,
	TICKER_TUI_STYLE_MUTED,
	TICKER_TUI_STYLE_TITLE,
	TICKER_TUI_STYLE_ACCENT,
	TICKER_TUI_STYLE_SELECTED,
	TICKER_TUI_STYLE_BORDER,
	TICKER_TUI_STYLE_FOCUS,
	TICKER_TUI_STYLE_GAIN,
	TICKER_TUI_STYLE_LOSS,
	TICKER_TUI_STYLE_WARN,
	TICKER_TUI_STYLE_PANEL,
	TICKER_TUI_STYLE_HEADER,
	TICKER_TUI_STYLE_BAND,
	TICKER_TUI_STYLE_SERIES,          /* + 0 .. 7 */
	TICKER_TUI_STYLE_LAST = TICKER_TUI_STYLE_SERIES + 8
} TickerTuiStyle;

typedef struct
{
	gunichar glyph;     /* 0: the right half of a wide character */
	guint8   style;
	gboolean bold;
} TickerTuiCell;

typedef struct
{
	guint          width;
	guint          height;
	TickerTuiCell *cells;
} TickerTuiGrid;

TickerTuiGrid *
ticker_tui_grid_new(
	guint width,
	guint height
);

void
ticker_tui_grid_free(
	TickerTuiGrid *grid
);

void
ticker_tui_grid_clear(
	TickerTuiGrid *grid
);

TickerTuiCell *
ticker_tui_grid_cell(
	TickerTuiGrid *grid,
	gint           x,
	gint           y
);

guint
ticker_tui_grid_text(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            max_width,
	const gchar    *text,
	TickerTuiStyle  style,
	gboolean        bold
);

void
ticker_tui_grid_fill(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	gunichar        glyph,
	TickerTuiStyle  style
);

void
ticker_tui_grid_box(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	TickerTuiStyle  style,
	gboolean        unicode
);

void
ticker_tui_style_colours(
	const TickerTheme *theme,
	TickerTuiStyle     style,
	guint             *fg,
	guint             *bg
);

gchar *
ticker_tui_grid_to_text(
	const TickerTuiGrid *grid
);

gchar *
ticker_tui_grid_to_ansi(
	const TickerTuiGrid *grid,
	const TickerTheme   *theme
);

guint
ticker_tui_text_width(
	const gchar *text
);

gchar *
ticker_tui_fit(
	const gchar *text,
	guint        width,
	gboolean     unicode
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerTuiGrid, ticker_tui_grid_free)

/* ---------------------------------------------------------------------------
 * Drawing results
 * ------------------------------------------------------------------------- */

void
ticker_tui_draw_result(
	TickerTuiGrid    *grid,
	gint              x,
	gint              y,
	gint              width,
	gint              height,
	LqlTable         *table,
	TickerWidgetKind  kind,
	TickerWidget     *widget,
	guint             first_row,
	gboolean          unicode
);

void
ticker_tui_draw_message(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	const gchar    *message,
	TickerTuiStyle  style
);

/* ---------------------------------------------------------------------------
 * Keys
 * ------------------------------------------------------------------------- */

/*
 * TickerTuiKey:
 * A key: a character (>= 0x20, as a Unicode code point), or one of these.
 */
typedef enum
{
	TICKER_TUI_KEY_NONE = 0,
	TICKER_TUI_KEY_ENTER = 0x110000,
	TICKER_TUI_KEY_ESCAPE,
	TICKER_TUI_KEY_BACKSPACE,
	TICKER_TUI_KEY_DELETE,
	TICKER_TUI_KEY_TAB,
	TICKER_TUI_KEY_BACKTAB,
	TICKER_TUI_KEY_UP,
	TICKER_TUI_KEY_DOWN,
	TICKER_TUI_KEY_LEFT,
	TICKER_TUI_KEY_RIGHT,
	TICKER_TUI_KEY_HOME,
	TICKER_TUI_KEY_END,
	TICKER_TUI_KEY_PAGE_UP,
	TICKER_TUI_KEY_PAGE_DOWN,
	TICKER_TUI_KEY_CTRL_C,
	TICKER_TUI_KEY_CTRL_L,
	TICKER_TUI_KEY_CTRL_U,
	TICKER_TUI_KEY_CTRL_W
} TickerTuiKey;

/* ---------------------------------------------------------------------------
 * The application
 * ------------------------------------------------------------------------- */

gboolean
ticker_tui_edit_line(
	GString  *text,
	guint    *cursor,
	gunichar  key
);

void
ticker_tui_draw_editor(
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	const gchar   *prompt,
	GString       *text,
	guint          cursor
);

/* ---------------------------------------------------------------------------
 * The chat page (ticker-tui-chat.c)
 * ------------------------------------------------------------------------- */

typedef struct _TickerTuiChat TickerTuiChat;

typedef void (*TickerTuiStatusFunc)(gpointer data, TickerTuiStyle style, const gchar *text);

TickerTuiChat *
ticker_tui_chat_new(
	TickerContext       *context,
	gboolean             unicode,
	GSourceFunc          redraw,
	TickerTuiStatusFunc  status,
	gpointer             data
);

void
ticker_tui_chat_free(
	TickerTuiChat *chat
);

void
ticker_tui_chat_show(
	TickerTuiChat *chat,
	gint64         session
);

gboolean
ticker_tui_chat_key(
	TickerTuiChat *chat,
	gunichar       key
);

gboolean
ticker_tui_chat_is_typing(
	TickerTuiChat *chat
);

gboolean
ticker_tui_chat_command(
	TickerTuiChat       *chat,
	const gchar * const *words
);

void
ticker_tui_chat_send(
	TickerTuiChat *chat,
	const gchar   *text
);

void
ticker_tui_chat_draw(
	TickerTuiChat *chat,
	TickerTuiGrid *grid,
	gint           x,
	gint           y,
	gint           width,
	gint           height
);

guint
ticker_tui_chat_count_loading(
	TickerTuiChat *chat
);

typedef struct _TickerTuiApp TickerTuiApp;

TickerTuiApp *
ticker_tui_app_new(
	TickerContext *context,
	gboolean       unicode
);

void
ticker_tui_app_free(
	TickerTuiApp *app
);

gboolean
ticker_tui_app_show_page(
	TickerTuiApp *app,
	const gchar  *page
);

const gchar *
ticker_tui_app_get_page(
	TickerTuiApp *app
);

void
ticker_tui_app_set_param(
	TickerTuiApp *app,
	const gchar  *name,
	const gchar  *value
);

gboolean
ticker_tui_app_set_theme(
	TickerTuiApp *app,
	const gchar  *name
);

TickerTheme *
ticker_tui_app_get_theme(
	TickerTuiApp *app
);

void
ticker_tui_app_run_command(
	TickerTuiApp *app,
	const gchar  *line
);

void
ticker_tui_app_key(
	TickerTuiApp *app,
	gunichar      key
);

void
ticker_tui_app_draw(
	TickerTuiApp  *app,
	TickerTuiGrid *grid
);

guint
ticker_tui_app_count_loading(
	TickerTuiApp *app
);

gboolean
ticker_tui_app_wants_quit(
	TickerTuiApp *app
);

const gchar *
ticker_tui_app_get_status(
	TickerTuiApp *app
);

void
ticker_tui_app_set_redraw(
	TickerTuiApp *app,
	GSourceFunc   redraw,
	gpointer      data
);

G_END_DECLS

#endif /* TICKER_TUI_H */
