/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-csv.c - an RFC 4180 reader for brokers' exports, and the amount
 * and date formats they write.
 */

#include <stdarg.h>
#include <string.h>

#include "ticker-csv-private.h"

void
ticker_csv_row_free(
	TickerCsvRow *row
){
	if (row == NULL)
		return;
	g_strfreev(row->fields);
	g_free(row);
}

/* a row is blank when every field is empty */
static gboolean
blank(
	GPtrArray *fields
){
	guint i;

	for (i = 0; i < fields->len; i++) {
		const gchar *field = g_ptr_array_index(fields, i);

		if (field != NULL && *field != '\0')
			return FALSE;
	}
	return TRUE;
}

static void
finish_row(
	GPtrArray *rows,
	GPtrArray *fields,
	guint      line
){
	TickerCsvRow *row;

	if (blank(fields)) {
		g_ptr_array_set_size(fields, 0);
		return;
	}
	g_ptr_array_add(fields, NULL);
	row = g_new0(TickerCsvRow, 1);
	row->fields = (GStrv)g_ptr_array_steal(fields, NULL);
	row->line = line;
	g_ptr_array_add(rows, row);
}

GPtrArray *
ticker_csv_parse(
	const gchar  *text,
	gsize         length,
	GError      **error
){
	g_autoptr(GPtrArray) rows = NULL;
	g_autoptr(GPtrArray) fields = NULL;
	g_autoptr(GString) field = NULL;
	const gchar *end;
	const gchar *p;
	gboolean quoted;
	gboolean was_quoted;
	guint line;
	guint row_line;

	if (!g_utf8_validate_len(text, length, NULL)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "the file is not UTF-8 text");
		return NULL;
	}
	rows = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_csv_row_free);
	fields = g_ptr_array_new_with_free_func(g_free);
	field = g_string_new(NULL);
	p = text;
	end = text + length;
	/* a UTF-8 byte-order mark is not part of the first header */
	if (length >= 3 && (guchar)p[0] == 0xef && (guchar)p[1] == 0xbb && (guchar)p[2] == 0xbf)
		p += 3;
	quoted = FALSE;
	was_quoted = FALSE;
	line = 1;
	row_line = 1;
	while (p < end) {
		gchar c = *p;

		if (quoted) {
			if (c == '"') {
				if (p + 1 < end && p[1] == '"') {
					g_string_append_c(field, '"');
					p += 2;
					continue;
				}
				quoted = FALSE;
			} else {
				if (c == '\n')
					line++;
				/* CRLF inside a quoted field is one line break */
				if (!(c == '\r' && p + 1 < end && p[1] == '\n'))
					g_string_append_c(field, c);
			}
			p++;
			continue;
		}
		if (c == '"' && field->len == 0 && !was_quoted) {
			quoted = TRUE;
			was_quoted = TRUE;
		} else if (c == ',') {
			g_ptr_array_add(fields, g_strdup(field->str));
			g_string_truncate(field, 0);
			was_quoted = FALSE;
		} else if (c == '\r' || c == '\n') {
			g_ptr_array_add(fields, g_strdup(field->str));
			g_string_truncate(field, 0);
			was_quoted = FALSE;
			finish_row(rows, fields, row_line);
			if (c == '\r' && p + 1 < end && p[1] == '\n')
				p++;
			line++;
			row_line = line;
		} else {
			g_string_append_c(field, c);
		}
		p++;
	}
	if (quoted) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"line %u: a quoted field is never closed (is the file cut short?)", row_line);
		return NULL;
	}
	if (field->len > 0 || fields->len > 0) {
		g_ptr_array_add(fields, g_strdup(field->str));
		finish_row(rows, fields, row_line);
	}
	return g_steal_pointer(&rows);
}

const gchar *
ticker_csv_field(
	const TickerCsvRow *row,
	gint                index
){
	gchar *field;

	if (row == NULL || index < 0 || (guint)index >= g_strv_length(row->fields))
		return "";
	/* trimmed in place: the row owns its fields */
	field = row->fields[index];
	return g_strstrip(field);
}

/* a header name, folded for comparison: lower case, no "($)" suffix */
static gchar *
fold_header(
	const gchar *text
){
	g_autofree gchar *copy = g_strstrip(g_strdup(text));
	gchar *suffix;

	suffix = strstr(copy, "($)");
	if (suffix == NULL)
		suffix = strstr(copy, "(%)");
	if (suffix != NULL)
		*suffix = '\0';
	g_strstrip(copy);
	return g_utf8_casefold(copy, -1);
}

gint
ticker_csv_column(
	const TickerCsvRow *header,
	const gchar        *first,
	...
){
	const gchar *name;
	va_list args;
	guint i;
	gint found;

	found = -1;
	va_start(args, first);
	for (name = first; name != NULL && found < 0; name = va_arg(args, const gchar *)) {
		g_autofree gchar *want = fold_header(name);

		for (i = 0; header->fields[i] != NULL; i++) {
			g_autofree gchar *have = fold_header(header->fields[i]);

			if (strcmp(have, want) == 0) {
				found = (gint)i;
				break;
			}
		}
	}
	va_end(args);
	return found;
}

gboolean
ticker_csv_amount(
	const gchar   *text,
	TickerDecimal *out,
	gboolean      *present
){
	g_autoptr(GString) clean = NULL;
	gboolean negative;
	const gchar *p;
	gchar *end;
	gdouble value;

	*out = ticker_decimal_from_units(0);
	if (present != NULL)
		*present = FALSE;
	if (text == NULL)
		return TRUE;
	clean = g_string_new(NULL);
	negative = FALSE;
	for (p = text; *p != '\0'; p++) {
		if (*p == '(' || *p == '-')
			negative = !negative;
		else if (g_ascii_isdigit(*p) || *p == '.' || *p == 'e' || *p == 'E')
			g_string_append_c(clean, *p);
		else if (*p == '$' || *p == ',' || *p == ')' || *p == '+' || *p == ' ' || *p == '%')
			continue;
		else if (g_ascii_isalpha(*p) || *p == '/')
			/* "--", "n/a", "N/A": nothing */
			return clean->len == 0 && (g_ascii_strcasecmp(text, "n/a") == 0 || g_ascii_strcasecmp(text, "na") == 0);
	}
	if (clean->len == 0)
		return TRUE;
	/* plain decimals exactly; an exponent through a double */
	if (strchr(clean->str, 'e') == NULL && strchr(clean->str, 'E') == NULL) {
		if (!ticker_decimal_parse(clean->str, out, NULL))
			return FALSE;
	} else {
		value = g_ascii_strtod(clean->str, &end);
		if (*end != '\0' || !ticker_decimal_from_double(value, out, NULL))
			return FALSE;
	}
	if (negative)
		ticker_decimal_neg(out, out, NULL);
	if (present != NULL)
		*present = TRUE;
	return TRUE;
}

static gint
month_of(
	const gchar *name
){
	static const gchar *months[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct",
		"nov", "dec" };
	guint i;

	for (i = 0; i < G_N_ELEMENTS(months); i++)
		if (g_ascii_strncasecmp(name, months[i], 3) == 0)
			return (gint)i + 1;
	return 0;
}

TickerDay
ticker_csv_date(
	const gchar *text,
	const gchar *format
){
	g_auto(GStrv) parts = NULL;
	gint64 a;
	gint64 b;
	gint64 c;
	gint year;
	gint month;
	gint day;

	if (text == NULL || *text == '\0')
		return TICKER_DAY_NONE;
	if (format == NULL || strcmp(format, "%Y-%m-%d") == 0) {
		TickerDay iso = ticker_day_parse(text, NULL);

		if (iso != TICKER_DAY_NONE || format != NULL)
			return iso;
		format = "%m/%d/%Y";
	}
	parts = g_strsplit_set(text, "/- ", 4);
	if (g_strv_length(parts) < 3)
		return TICKER_DAY_NONE;
	if (strcmp(format, "%b-%d-%Y") == 0) {
		month = month_of(parts[0]);
		if (month == 0 || !g_ascii_string_to_signed(parts[1], 10, 1, 31, &b, NULL) ||
		    !g_ascii_string_to_signed(parts[2], 10, 1900, 2999, &c, NULL))
			return TICKER_DAY_NONE;
		return ticker_day_from_ymd((gint)c, month, (gint)b);
	}
	if (!g_ascii_string_to_signed(parts[0], 10, 1, 9999, &a, NULL) ||
	    !g_ascii_string_to_signed(parts[1], 10, 1, 9999, &b, NULL) ||
	    !g_ascii_string_to_signed(parts[2], 10, 0, 9999, &c, NULL))
		return TICKER_DAY_NONE;
	if (strcmp(format, "%d/%m/%Y") == 0) {
		day = (gint)a;
		month = (gint)b;
		year = (gint)c;
	} else {
		/* "%m/%d/%Y" and "%m-%d-%Y" */
		month = (gint)a;
		day = (gint)b;
		year = (gint)c;
	}
	if (year < 100)
		year += year < 70 ? 2000 : 1900;
	if (month < 1 || month > 12 || day < 1 || day > 31)
		return TICKER_DAY_NONE;
	return g_date_valid_dmy(day, month, year) ? ticker_day_from_ymd(year, month, day) : TICKER_DAY_NONE;
}
