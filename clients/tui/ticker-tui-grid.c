/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-tui-grid.c - a rectangle of styled cells: what a frame is drawn
 * into before it reaches a terminal or a snapshot.
 *
 * A wide character (CJK, most emoji) takes two cells: its own, and one
 * holding 0 after it. Text is clipped to the grid and to a width; nothing
 * is ever written outside it.
 */

#include <string.h>

#include "ticker-tui.h"

/* the cells a character takes: 0 for a combining mark, 2 for a wide one */
static guint
char_width(
	gunichar c
){
	if (g_unichar_iszerowidth(c))
		return 0;
	return g_unichar_iswide(c) ? 2 : 1;
}

/* the cells @text takes */
guint
ticker_tui_text_width(
	const gchar *text
){
	const gchar *p;
	guint width = 0;

	for (p = text; p != NULL && *p != '\0'; p = g_utf8_next_char(p))
		width += char_width(g_utf8_get_char(p));
	return width;
}

/* @text cut to @width cells, ending in an ellipsis ("..." in ASCII) when
 * it did not fit */
gchar *
ticker_tui_fit(
	const gchar *text,
	guint        width,
	gboolean     unicode
){
	const gchar *ellipsis = unicode ? "\xe2\x80\xa6" : "...";
	guint mark = unicode ? 1 : 3;
	GString *out;
	const gchar *p;
	guint used = 0;

	if (text == NULL)
		return g_strdup("");
	if (ticker_tui_text_width(text) <= width)
		return g_strdup(text);
	out = g_string_new(NULL);
	/* too narrow even for the ellipsis: as much of the text as fits */
	if (width < mark + 1)
		mark = 0;
	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);

		if (used + char_width(c) > width - mark)
			break;
		g_string_append_unichar(out, c);
		used += char_width(c);
	}
	if (mark > 0)
		g_string_append(out, ellipsis);
	return g_string_free(out, FALSE);
}

TickerTuiGrid *
ticker_tui_grid_new(
	guint width,
	guint height
){
	TickerTuiGrid *grid = g_new0(TickerTuiGrid, 1);

	grid->width = MAX(width, 1);
	grid->height = MAX(height, 1);
	grid->cells = g_new0(TickerTuiCell, (gsize)grid->width * grid->height);
	ticker_tui_grid_clear(grid);
	return grid;
}

void
ticker_tui_grid_free(
	TickerTuiGrid *grid
){
	if (grid == NULL)
		return;
	g_free(grid->cells);
	g_free(grid);
}

void
ticker_tui_grid_clear(
	TickerTuiGrid *grid
){
	guint i;

	for (i = 0; i < grid->width * grid->height; i++) {
		grid->cells[i].glyph = ' ';
		grid->cells[i].style = TICKER_TUI_STYLE_NORMAL;
		grid->cells[i].bold = FALSE;
	}
}

/* the cell at (@x, @y), or NULL outside the grid */
TickerTuiCell *
ticker_tui_grid_cell(
	TickerTuiGrid *grid,
	gint           x,
	gint           y
){
	if (x < 0 || y < 0 || (guint)x >= grid->width || (guint)y >= grid->height)
		return NULL;
	return &grid->cells[(gsize)y * grid->width + (guint)x];
}

/* writes @text from (@x, @y), at most @max_width cells (-1: to the edge);
 * returns the cells written */
guint
ticker_tui_grid_text(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            max_width,
	const gchar    *text,
	TickerTuiStyle  style,
	gboolean        bold
){
	const gchar *p;
	guint used = 0;
	guint limit;

	if (text == NULL || y < 0 || (guint)y >= grid->height)
		return 0;
	limit = max_width < 0 ? G_MAXUINT : (guint)max_width;
	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		guint w = char_width(c);
		TickerTuiCell *cell;

		/* line breaks and tabs are spaces in a cell */
		if (c == '\n' || c == '\t' || c == '\r') {
			c = ' ';
			w = 1;
		}
		if (w == 0)
			continue;
		if (used + w > limit)
			break;
		cell = ticker_tui_grid_cell(grid, x + (gint)used, y);
		if (cell != NULL) {
			cell->glyph = c;
			cell->style = style;
			cell->bold = bold;
		}
		if (w == 2) {
			cell = ticker_tui_grid_cell(grid, x + (gint)used + 1, y);
			if (cell != NULL) {
				cell->glyph = 0;
				cell->style = style;
				cell->bold = bold;
			}
		}
		used += w;
	}
	return used;
}

void
ticker_tui_grid_fill(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	gunichar        glyph,
	TickerTuiStyle  style
){
	gint i;
	gint j;

	for (j = 0; j < height; j++)
		for (i = 0; i < width; i++) {
			TickerTuiCell *cell = ticker_tui_grid_cell(grid, x + i, y + j);

			if (cell != NULL) {
				cell->glyph = glyph;
				cell->style = style;
				cell->bold = FALSE;
			}
		}
}

/* a frame around the rectangle, rounded when @unicode */
void
ticker_tui_grid_box(
	TickerTuiGrid  *grid,
	gint            x,
	gint            y,
	gint            width,
	gint            height,
	TickerTuiStyle  style,
	gboolean        unicode
){
	gunichar h = unicode ? 0x2500 : '-';
	gunichar v = unicode ? 0x2502 : '|';
	gint i;

	if (width < 2 || height < 2)
		return;
	ticker_tui_grid_fill(grid, x + 1, y, width - 2, 1, h, style);
	ticker_tui_grid_fill(grid, x + 1, y + height - 1, width - 2, 1, h, style);
	for (i = 1; i < height - 1; i++) {
		ticker_tui_grid_fill(grid, x, y + i, 1, 1, v, style);
		ticker_tui_grid_fill(grid, x + width - 1, y + i, 1, 1, v, style);
	}
	ticker_tui_grid_fill(grid, x, y, 1, 1, unicode ? 0x256D : '+', style);
	ticker_tui_grid_fill(grid, x + width - 1, y, 1, 1, unicode ? 0x256E : '+', style);
	ticker_tui_grid_fill(grid, x, y + height - 1, 1, 1, unicode ? 0x2570 : '+', style);
	ticker_tui_grid_fill(grid, x + width - 1, y + height - 1, 1, 1, unicode ? 0x256F : '+', style);
}

/* the grid as plain text: one line a row, trailing spaces dropped */
gchar *
ticker_tui_grid_to_text(
	const TickerTuiGrid *grid
){
	GString *out = g_string_new(NULL);
	guint x;
	guint y;

	for (y = 0; y < grid->height; y++) {
		gsize start = out->len;

		for (x = 0; x < grid->width; x++) {
			gunichar c = grid->cells[(gsize)y * grid->width + x].glyph;

			if (c != 0)
				g_string_append_unichar(out, c);
		}
		while (out->len > start && out->str[out->len - 1] == ' ')
			g_string_truncate(out, out->len - 1);
		g_string_append_c(out, '\n');
	}
	return g_string_free(out, FALSE);
}

/* a style's foreground and background, 0xRRGGBB, from @theme */
void
ticker_tui_style_colours(
	const TickerTheme *theme,
	TickerTuiStyle     style,
	guint             *fg,
	guint             *bg
){
	*bg = theme->background;
	switch (style) {
	case TICKER_TUI_STYLE_NORMAL:
		*fg = theme->foreground;
		break;
	case TICKER_TUI_STYLE_MUTED:
		*fg = theme->muted;
		break;
	case TICKER_TUI_STYLE_TITLE:
		*fg = theme->foreground;
		break;
	case TICKER_TUI_STYLE_ACCENT:
		*fg = theme->accent;
		break;
	case TICKER_TUI_STYLE_SELECTED:
		*fg = theme->background;
		*bg = theme->accent;
		break;
	case TICKER_TUI_STYLE_BORDER:
		*fg = theme->grid;
		break;
	case TICKER_TUI_STYLE_FOCUS:
		*fg = theme->accent;
		break;
	case TICKER_TUI_STYLE_GAIN:
		*fg = theme->gain;
		break;
	case TICKER_TUI_STYLE_LOSS:
		*fg = theme->loss;
		break;
	case TICKER_TUI_STYLE_WARN:
		*fg = theme->warning;
		break;
	case TICKER_TUI_STYLE_PANEL:
		*fg = theme->foreground;
		*bg = theme->panel;
		break;
	case TICKER_TUI_STYLE_HEADER:
		*fg = theme->foreground;
		*bg = theme->surface;
		break;
	case TICKER_TUI_STYLE_BAND:
		*fg = theme->muted;
		break;
	case TICKER_TUI_STYLE_LAST:
	default:
		if (style >= TICKER_TUI_STYLE_SERIES && style < TICKER_TUI_STYLE_LAST)
			*fg = theme->series[style - TICKER_TUI_STYLE_SERIES];
		else
			*fg = theme->foreground;
		break;
	}
}

/* the grid with 24-bit ANSI colours from @theme */
gchar *
ticker_tui_grid_to_ansi(
	const TickerTuiGrid *grid,
	const TickerTheme   *theme
){
	GString *out = g_string_new(NULL);
	guint x;
	guint y;

	for (y = 0; y < grid->height; y++) {
		gint last_style = -1;
		gboolean last_bold = FALSE;

		for (x = 0; x < grid->width; x++) {
			const TickerTuiCell *cell = &grid->cells[(gsize)y * grid->width + x];
			guint fg;
			guint bg;

			if (cell->glyph == 0)
				continue;
			if ((gint)cell->style != last_style || cell->bold != last_bold) {
				ticker_tui_style_colours(theme, (TickerTuiStyle)cell->style, &fg, &bg);
				g_string_append_printf(out, "\033[0;%s38;2;%u;%u;%u;48;2;%u;%u;%um", cell->bold ? "1;" : "",
					(fg >> 16) & 0xff, (fg >> 8) & 0xff, fg & 0xff, (bg >> 16) & 0xff, (bg >> 8) & 0xff, bg & 0xff);
				last_style = cell->style;
				last_bold = cell->bold;
			}
			g_string_append_unichar(out, cell->glyph);
		}
		g_string_append(out, "\033[0m\n");
	}
	return g_string_free(out, FALSE);
}
