/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-fixture-provider.c - market data from YAML files, one per symbol.
 *
 * <directory>/<SYMBOL>.yaml holds everything known about one symbol:
 *
 *   name: Realty Income
 *   kind: equity                  # equity, fund, cash-equivalent, index
 *   exchange: NYSE
 *   currency: USD
 *   sector: Real Estate
 *   industry: REIT - Retail
 *   quote: { price: "57.31", previous_close: "57.02", volume: 3400000 }
 *   bars:                         # date,open,high,low,close[,adj_close[,volume]]
 *     - 2026-11-27,57.00,57.50,56.80,57.02,57.02,3000000
 *   dividends:
 *     - { ex: 2026-10-31, pay: 2026-11-14, amount: "0.2690", frequency: monthly }
 *   splits:
 *     - { day: 2020-08-31, ratio: "4:1" }
 *   fundamentals: { pe_ttm: 52.1, dividend_yield: 0.056 }
 *   metrics:
 *     eps_diluted:
 *       unit: USD/shares
 *       points: [ { end: 2025-12-31, period: FY, year: 2025, value: 1.04 } ]
 *
 * A file is parsed the first time its symbol is asked for and kept, so a
 * broken file only fails requests for its own symbol. With no quote
 * section, the quote is the last bar (and the one before it the previous
 * close), which keeps small fixtures small.
 */

#include <string.h>

#include "ticker.h"
#include "../config/ticker-yaml-private.h"

typedef struct
{
	TickerProfile      *profile;
	TickerQuote        *quote;
	TickerBarSeries    *bars;
	GPtrArray          *dividends;
	GPtrArray          *splits;
	TickerFundamentals *fundamentals;
	GHashTable         *metrics;
	GError             *error;
} FixtureEntry;

struct _TickerFixtureProvider
{
	TickerLocalProvider parent_instance;

	gchar      *directory;
	GHashTable *files;     /* SYMBOL -> path, built on first use */
	GHashTable *entries;   /* SYMBOL -> FixtureEntry, parsed on demand */
};

G_DEFINE_FINAL_TYPE(TickerFixtureProvider, ticker_fixture_provider, TICKER_TYPE_LOCAL_PROVIDER)

static void
fixture_entry_free(
	gpointer data
){
	FixtureEntry *entry;

	entry = data;
	g_clear_pointer(&entry->profile, ticker_profile_unref);
	g_clear_pointer(&entry->quote, ticker_quote_unref);
	g_clear_pointer(&entry->bars, ticker_bar_series_unref);
	g_clear_pointer(&entry->dividends, g_ptr_array_unref);
	g_clear_pointer(&entry->splits, g_ptr_array_unref);
	g_clear_pointer(&entry->fundamentals, ticker_fundamentals_unref);
	g_clear_pointer(&entry->metrics, g_hash_table_unref);
	g_clear_error(&entry->error);
	g_free(entry);
}

/* ---------------------------------------------------------------------------
 * Parsing
 * ------------------------------------------------------------------------- */

/*
 * parse_bar_text:
 * One compact bar, "date,open,high,low,close[,adj_close[,volume]]".
 */
static gboolean
parse_bar_text(
	const gchar  *text,
	TickerBar    *bar,
	const gchar  *origin,
	GError      **error
){
	g_auto(GStrv) fields = NULL;
	TickerDecimal *slots[5];
	guint n;
	guint i;

	fields = g_strsplit(text, ",", -1);
	n = g_strv_length(fields);
	if (n < 5 || n > 7)
		goto bad;

	bar->day = ticker_day_parse(fields[0], NULL);
	if (bar->day == TICKER_DAY_NONE)
		goto bad;
	slots[0] = &bar->open;
	slots[1] = &bar->high;
	slots[2] = &bar->low;
	slots[3] = &bar->close;
	slots[4] = &bar->adj_close;
	for (i = 1; i < 5; i++)
		if (!ticker_decimal_parse(fields[i], slots[i - 1], NULL))
			goto bad;
	bar->adj_close = bar->close;
	if (n >= 6 && !ticker_decimal_parse(fields[5], &bar->adj_close, NULL))
		goto bad;
	bar->volume = -1;
	if (n == 7 && !g_ascii_string_to_signed(g_strstrip(fields[6]), 10, 0, G_MAXINT64,
			&bar->volume, NULL))
		goto bad;
	return TRUE;

bad:
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
		"%s: bar '%s' is not date,open,high,low,close[,adj_close[,volume]]", origin, text);
	return FALSE;
}

/*
 * parse_bar_mapping:
 * One bar written as a mapping.
 */
static gboolean
parse_bar_mapping(
	YamlMapping  *map,
	TickerBar    *bar,
	const gchar  *origin,
	GError      **error
){
	GError *local;

	local = NULL;
	bar->day = TICKER_DAY_NONE;
	bar->volume = -1;
	if (!ticker_yaml_day(map, "date", &bar->day, origin, &local) ||
	    !ticker_yaml_decimal(map, "close", &bar->close, origin, &local)) {
		if (local == NULL)
			g_set_error(&local, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: a bar needs a date and a close", origin);
		g_propagate_error(error, local);
		return FALSE;
	}
	bar->open = bar->close;
	bar->high = bar->close;
	bar->low = bar->close;
	bar->adj_close = bar->close;
	ticker_yaml_decimal(map, "open", &bar->open, origin, &local);
	ticker_yaml_decimal(map, "high", &bar->high, origin, &local);
	ticker_yaml_decimal(map, "low", &bar->low, origin, &local);
	ticker_yaml_decimal(map, "adj_close", &bar->adj_close, origin, &local);
	ticker_yaml_int(map, "volume", &bar->volume, origin, &local);
	if (local != NULL) {
		g_propagate_error(error, local);
		return FALSE;
	}
	return TRUE;
}

static gboolean
parse_bars(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlSequence *sequence;
	guint i;

	sequence = ticker_yaml_sequence(root, "bars");
	if (sequence == NULL)
		return TRUE;
	entry->bars = ticker_bar_series_new(symbol, entry->profile->currency, TICKER_BAR_INTERVAL_DAY);
	ticker_bar_series_set_provider(entry->bars, "fixture");
	for (i = 0; i < yaml_sequence_get_length(sequence); i++) {
		YamlNode *node;
		TickerBar bar;
		gboolean ok;

		node = yaml_sequence_get_element(sequence, i);
		memset(&bar, 0, sizeof bar);
		if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR)
			ok = parse_bar_text(yaml_node_get_scalar(node), &bar, origin, error);
		else if (yaml_node_get_node_type(node) == YAML_NODE_MAPPING)
			ok = parse_bar_mapping(yaml_node_get_mapping(node), &bar, origin, error);
		else
			ok = ticker_yaml_as_mapping(node, origin, "a bar", error) != NULL;
		if (!ok)
			return FALSE;
		ticker_bar_series_add(entry->bars, &bar);
	}
	return TRUE;
}

static gboolean
parse_dividends(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlSequence *sequence;
	guint i;

	entry->dividends = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	sequence = ticker_yaml_sequence(root, "dividends");
	if (sequence == NULL)
		return TRUE;
	for (i = 0; i < yaml_sequence_get_length(sequence); i++) {
		g_autoptr(TickerDividend) dividend = NULL;
		YamlMapping *map;
		TickerDecimal amount;
		TickerDay ex;
		GError *local;
		gint value;

		map = ticker_yaml_as_mapping(yaml_sequence_get_element(sequence, i), origin,
			"a dividend", error);
		if (map == NULL)
			return FALSE;
		local = NULL;
		if (!ticker_yaml_day(map, "ex", &ex, origin, &local) ||
		    !ticker_yaml_decimal(map, "amount", &amount, origin, &local)) {
			if (local == NULL)
				g_set_error(&local, TICKER_ERROR, TICKER_ERROR_PARSE,
					"%s: dividend %u needs 'ex' and 'amount'", origin, i + 1);
			g_propagate_error(error, local);
			return FALSE;
		}
		dividend = ticker_dividend_new(symbol, entry->profile->currency, ex, &amount);
		ticker_dividend_set_provider(dividend, "fixture");
		ticker_yaml_decimal(map, "adjusted_amount", &dividend->adjusted_amount, origin, &local);
		ticker_yaml_day(map, "declared", &dividend->declared_day, origin, &local);
		ticker_yaml_day(map, "record", &dividend->record_day, origin, &local);
		ticker_yaml_day(map, "pay", &dividend->pay_day, origin, &local);
		if (ticker_yaml_enum(map, "frequency", TICKER_TYPE_DIVIDEND_FREQUENCY, &value, origin,
				&local))
			dividend->frequency = value;
		if (ticker_yaml_enum(map, "kind", TICKER_TYPE_DIVIDEND_KIND, &value, origin, &local))
			dividend->kind = value;
		if (local != NULL) {
			g_propagate_error(error, local);
			return FALSE;
		}
		g_ptr_array_add(entry->dividends, g_steal_pointer(&dividend));
	}
	g_ptr_array_sort_values(entry->dividends, (GCompareFunc)ticker_dividend_compare);
	return TRUE;
}

static gboolean
parse_splits(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlSequence *sequence;
	guint i;

	entry->splits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	sequence = ticker_yaml_sequence(root, "splits");
	if (sequence == NULL)
		return TRUE;
	for (i = 0; i < yaml_sequence_get_length(sequence); i++) {
		g_auto(GStrv) sides = NULL;
		YamlMapping *map;
		TickerSplit *split;
		TickerDay day;
		const gchar *ratio;
		guint64 numerator;
		guint64 denominator;
		GError *local;

		map = ticker_yaml_as_mapping(yaml_sequence_get_element(sequence, i), origin,
			"a split", error);
		if (map == NULL)
			return FALSE;
		local = NULL;
		day = TICKER_DAY_NONE;
		ratio = ticker_yaml_string(map, "ratio");
		if (ratio != NULL)
			sides = g_strsplit(ratio, ":", 3);
		if (!ticker_yaml_day(map, "day", &day, origin, &local) || sides == NULL ||
		    g_strv_length(sides) != 2 ||
		    !g_ascii_string_to_unsigned(sides[0], 10, 1, G_MAXUINT32, &numerator, NULL) ||
		    !g_ascii_string_to_unsigned(sides[1], 10, 1, G_MAXUINT32, &denominator, NULL)) {
			if (local == NULL)
				g_set_error(&local, TICKER_ERROR, TICKER_ERROR_PARSE,
					"%s: split %u needs a 'day' and a 'ratio' such as \"4:1\"", origin, i + 1);
			g_propagate_error(error, local);
			return FALSE;
		}
		split = ticker_split_new(symbol, day, (guint32)numerator, (guint32)denominator);
		ticker_split_set_provider(split, "fixture");
		g_ptr_array_add(entry->splits, split);
	}
	return TRUE;
}

static gboolean
parse_metrics(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlMapping *metrics;
	guint i;

	entry->metrics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)ticker_metric_series_unref);
	metrics = ticker_yaml_mapping(root, "metrics");
	if (metrics == NULL)
		return TRUE;
	for (i = 0; i < yaml_mapping_get_size(metrics); i++) {
		g_autoptr(TickerMetricSeries) series = NULL;
		YamlMapping *spec;
		YamlSequence *points;
		const gchar *name;
		guint j;

		name = yaml_mapping_get_key(metrics, i);
		spec = ticker_yaml_mapping(metrics, name);
		if (spec == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: metric '%s' must be a mapping with 'points'", origin, name);
			return FALSE;
		}
		series = ticker_metric_series_new(symbol, name, ticker_yaml_string(spec, "unit"));
		ticker_metric_series_set_provider(series, "fixture");
		points = ticker_yaml_sequence(spec, "points");
		for (j = 0; points != NULL && j < yaml_sequence_get_length(points); j++) {
			TickerMetricPoint point;
			YamlMapping *map;
			const gchar *period;
			gint64 year;
			GError *local;

			map = ticker_yaml_as_mapping(yaml_sequence_get_element(points, j), origin,
				"a metric point", error);
			if (map == NULL)
				return FALSE;
			memset(&point, 0, sizeof point);
			point.filed = TICKER_DAY_NONE;
			local = NULL;
			if (!ticker_yaml_day(map, "end", &point.period_end, origin, &local) ||
			    !ticker_yaml_double(map, "value", &point.value, origin, &local)) {
				if (local == NULL)
					g_set_error(&local, TICKER_ERROR, TICKER_ERROR_PARSE,
						"%s: a point of '%s' needs 'end' and 'value'", origin, name);
				g_propagate_error(error, local);
				return FALSE;
			}
			year = 0;
			ticker_yaml_int(map, "year", &year, origin, &local);
			ticker_yaml_day(map, "filed", &point.filed, origin, &local);
			if (local != NULL) {
				g_propagate_error(error, local);
				return FALSE;
			}
			point.fiscal_year = (gint)year;
			period = ticker_yaml_string(map, "period");
			g_strlcpy(point.fiscal_period, period != NULL ? period : "", sizeof point.fiscal_period);
			ticker_metric_series_add(series, &point);
		}
		g_hash_table_insert(entry->metrics, g_strdup(name), g_steal_pointer(&series));
	}
	return TRUE;
}

static gboolean
parse_fundamentals(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlMapping *map;
	guint i;

	map = ticker_yaml_mapping(root, "fundamentals");
	if (map == NULL)
		return TRUE;
	entry->fundamentals = ticker_fundamentals_new(symbol);
	ticker_fundamentals_set_provider(entry->fundamentals, "fixture");
	for (i = 0; i < yaml_mapping_get_size(map); i++) {
		const gchar *key;
		gdouble value;

		key = yaml_mapping_get_key(map, i);
		if (strcmp(key, "as_of") == 0) {
			if (!ticker_yaml_day(map, key, &entry->fundamentals->as_of, origin, error))
				return FALSE;
			continue;
		}
		if (!ticker_yaml_double(map, key, &value, origin, error)) {
			if (error != NULL && *error != NULL)
				return FALSE;
			continue;
		}
		ticker_fundamentals_set(entry->fundamentals, key, value);
	}
	return TRUE;
}

static gboolean
parse_quote(
	FixtureEntry  *entry,
	YamlMapping   *root,
	const gchar   *symbol,
	const gchar   *origin,
	GError       **error
){
	YamlMapping *map;
	TickerDecimal price;
	guint n;

	map = ticker_yaml_mapping(root, "quote");
	if (map != NULL) {
		GError *local;
		gint64 volume;

		local = NULL;
		if (!ticker_yaml_decimal(map, "price", &price, origin, &local)) {
			if (local == NULL)
				g_set_error(&local, TICKER_ERROR, TICKER_ERROR_PARSE,
					"%s: the quote needs a 'price'", origin);
			g_propagate_error(error, local);
			return FALSE;
		}
		entry->quote = ticker_quote_new(symbol, entry->profile->currency, &price);
		entry->quote->has_previous_close = ticker_yaml_decimal(map, "previous_close",
			&entry->quote->previous_close, origin, &local);
		entry->quote->has_range =
			ticker_yaml_decimal(map, "open", &entry->quote->open, origin, &local) &&
			ticker_yaml_decimal(map, "high", &entry->quote->high, origin, &local) &&
			ticker_yaml_decimal(map, "low", &entry->quote->low, origin, &local);
		if (ticker_yaml_int(map, "volume", &volume, origin, &local))
			entry->quote->volume = volume;
		if (local != NULL) {
			g_propagate_error(error, local);
			return FALSE;
		}
	} else if (entry->bars != NULL && (n = ticker_bar_series_get_n_bars(entry->bars)) > 0) {
		const TickerBar *last;

		last = ticker_bar_series_get_bar(entry->bars, n - 1);
		entry->quote = ticker_quote_new(symbol, entry->profile->currency, &last->close);
		entry->quote->open = last->open;
		entry->quote->high = last->high;
		entry->quote->low = last->low;
		entry->quote->has_range = TRUE;
		entry->quote->volume = last->volume;
		entry->quote->market_time = ticker_day_to_unix_usec(last->day);
		if (n > 1) {
			entry->quote->previous_close = ticker_bar_series_get_bar(entry->bars, n - 2)->close;
			entry->quote->has_previous_close = TRUE;
		}
	}
	if (entry->quote != NULL)
		ticker_quote_set_provider(entry->quote, "fixture");
	return TRUE;
}

/*
 * parse_file:
 * Everything in one fixture file. Any error is kept in the entry.
 */
static FixtureEntry *
parse_file(
	const gchar *path,
	const gchar *symbol
){
	g_autoptr(YamlNode) root_node = NULL;
	FixtureEntry *entry;
	YamlMapping *root;
	GError *error;
	gint kind;
	gint fund_kind;
	static const gchar *strings[] = {
		"name", "exchange", "currency", "sector", "industry", "country",
		"description", "website", "cik", "cusip", "isin"
	};
	guint i;

	entry = g_new0(FixtureEntry, 1);
	error = NULL;
	root_node = ticker_yaml_load_file(path, &error);
	root = root_node != NULL ? ticker_yaml_as_mapping(root_node, path, "the document", &error) : NULL;
	if (root == NULL) {
		entry->error = error;
		return entry;
	}

	kind = TICKER_INSTRUMENT_KIND_EQUITY;
	ticker_yaml_enum(root, "kind", TICKER_TYPE_INSTRUMENT_KIND, &kind, path, &error);
	entry->profile = ticker_profile_new(symbol, kind);
	if (ticker_yaml_enum(root, "fund_kind", TICKER_TYPE_FUND_KIND, &fund_kind, path, &error))
		entry->profile->fund_kind = fund_kind;
	for (i = 0; i < G_N_ELEMENTS(strings); i++)
		ticker_profile_set_string(entry->profile, strings[i], ticker_yaml_string(root, strings[i]));
	ticker_profile_set_string(entry->profile, "provider", "fixture");
	if (ticker_yaml_string(root, "currency") != NULL &&
	    !ticker_currency_is_valid(ticker_yaml_string(root, "currency")) && error == NULL)
		g_set_error(&error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: '%s' is not a currency code",
			path, ticker_yaml_string(root, "currency"));

	if (error == NULL)
		parse_bars(entry, root, symbol, path, &error);
	if (error == NULL)
		parse_dividends(entry, root, symbol, path, &error);
	if (error == NULL)
		parse_splits(entry, root, symbol, path, &error);
	if (error == NULL)
		parse_fundamentals(entry, root, symbol, path, &error);
	if (error == NULL)
		parse_metrics(entry, root, symbol, path, &error);
	if (error == NULL)
		parse_quote(entry, root, symbol, path, &error);
	entry->error = error;
	return entry;
}

/* ---------------------------------------------------------------------------
 * The index
 * ------------------------------------------------------------------------- */

/*
 * ensure_files:
 * Lists <directory>/<SYMBOL>.yaml once. A missing directory is an empty
 * provider, not an error: the configured fixture directory may not exist
 * until the person puts data there.
 */
static void
ensure_files(
	TickerFixtureProvider *self
){
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	if (self->files != NULL)
		return;
	self->files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	dir = g_dir_open(self->directory, 0, NULL);
	if (dir == NULL)
		return;
	while ((name = g_dir_read_name(dir)) != NULL) {
		gchar *stem;
		gchar *symbol;

		if (g_str_has_suffix(name, ".yaml"))
			stem = g_strndup(name, strlen(name) - 5);
		else if (g_str_has_suffix(name, ".yml"))
			stem = g_strndup(name, strlen(name) - 4);
		else
			continue;
		symbol = ticker_symbol_normalize(stem);
		g_free(stem);
		if (!ticker_symbol_is_valid(symbol)) {
			g_free(symbol);
			continue;
		}
		g_hash_table_insert(self->files, symbol, g_build_filename(self->directory, name, NULL));
	}
}

/*
 * lookup_entry:
 * The parsed entry of @symbol, or NULL with NOT_FOUND / the parse error.
 */
static FixtureEntry *
lookup_entry(
	TickerFixtureProvider  *self,
	const gchar            *symbol,
	GError                **error
){
	g_autofree gchar *normal = NULL;
	FixtureEntry *entry;
	const gchar *path;

	normal = ticker_symbol_normalize(symbol);
	entry = g_hash_table_lookup(self->entries, normal);
	if (entry == NULL) {
		ensure_files(self);
		path = g_hash_table_lookup(self->files, normal);
		if (path == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
				"no fixture for '%s' in %s", normal, self->directory);
			return NULL;
		}
		entry = parse_file(path, normal);
		g_hash_table_insert(self->entries, g_strdup(normal), entry);
	}
	if (entry->error != NULL) {
		g_propagate_error(error, g_error_copy(entry->error));
		return NULL;
	}
	return entry;
}

/* the requested part of an entry is absent */
static gpointer
absent(
	const gchar  *symbol,
	const gchar  *what,
	GError      **error
){
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "the fixture for '%s' has no %s",
		symbol, what);
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Lookups
 * ------------------------------------------------------------------------- */

static TickerQuote *
fixture_lookup_quote(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	FixtureEntry *entry;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	if (entry->quote == NULL)
		return absent(symbol, "quote or bars", error);
	return ticker_quote_ref(entry->quote);
}

/* within [from, to], either end TICKER_DAY_NONE meaning unbounded */
static gboolean
in_range(
	TickerDay day,
	TickerDay from,
	TickerDay to
){
	return (from == TICKER_DAY_NONE || day >= from) && (to == TICKER_DAY_NONE || day <= to);
}

static TickerBarSeries *
fixture_lookup_history(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	FixtureEntry *entry;
	TickerBarSeries *series;
	guint i;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	if (entry->bars == NULL)
		return absent(symbol, "bars", error);

	series = ticker_bar_series_new(entry->bars->symbol, entry->bars->currency,
		TICKER_BAR_INTERVAL_DAY);
	ticker_bar_series_set_provider(series, "fixture");
	for (i = 0; i < ticker_bar_series_get_n_bars(entry->bars); i++) {
		const TickerBar *bar;

		bar = ticker_bar_series_get_bar(entry->bars, i);
		if (in_range(bar->day, from, to))
			ticker_bar_series_add(series, bar);
	}
	return series;
}

static GPtrArray *
fixture_lookup_dividends(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	FixtureEntry *entry;
	GPtrArray *result;
	guint i;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	result = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dividend_unref);
	for (i = 0; i < entry->dividends->len; i++) {
		TickerDividend *dividend;

		dividend = g_ptr_array_index(entry->dividends, i);
		if (in_range(dividend->ex_day, from, to))
			g_ptr_array_add(result, ticker_dividend_ref(dividend));
	}
	return result;
}

static GPtrArray *
fixture_lookup_splits(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	TickerDay             from,
	TickerDay             to,
	GError              **error
){
	FixtureEntry *entry;
	GPtrArray *result;
	guint i;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	result = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_split_unref);
	for (i = 0; i < entry->splits->len; i++) {
		TickerSplit *split;

		split = g_ptr_array_index(entry->splits, i);
		if (in_range(split->day, from, to))
			g_ptr_array_add(result, ticker_split_ref(split));
	}
	return result;
}

static TickerFundamentals *
fixture_lookup_fundamentals(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	FixtureEntry *entry;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	if (entry->fundamentals == NULL)
		return absent(symbol, "fundamentals", error);
	return ticker_fundamentals_ref(entry->fundamentals);
}

static TickerMetricSeries *
fixture_lookup_metric(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	const gchar          *metric,
	GError              **error
){
	FixtureEntry *entry;
	TickerMetricSeries *series;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	series = g_hash_table_lookup(entry->metrics, metric);
	if (series == NULL)
		return absent(symbol, metric, error);
	return ticker_metric_series_ref(series);
}

static TickerProfile *
fixture_lookup_profile(
	TickerLocalProvider  *provider,
	const gchar          *symbol,
	GError              **error
){
	FixtureEntry *entry;

	entry = lookup_entry(TICKER_FIXTURE_PROVIDER(provider), symbol, error);
	if (entry == NULL)
		return NULL;
	return ticker_profile_ref(entry->profile);
}

/* sort hits by score, then symbol */
static gint
compare_hits(
	gconstpointer a,
	gconstpointer b
){
	const TickerSearchHit *x;
	const TickerSearchHit *y;

	x = *(TickerSearchHit * const *)a;
	y = *(TickerSearchHit * const *)b;
	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;
	return g_strcmp0(x->symbol, y->symbol);
}

/*
 * fixture_search:
 * Case-insensitive matching on symbol and name: an exact symbol scores 1,
 * a symbol prefix 0.8, a name containing the query 0.5. Files that fail to
 * parse are skipped: a search is a best-effort listing.
 */
static GPtrArray *
fixture_search(
	TickerLocalProvider  *provider,
	const gchar          *query,
	guint                 limit,
	GError              **error
){
	TickerFixtureProvider *self;
	g_autofree gchar *needle = NULL;
	g_autofree gchar *upper = NULL;
	GPtrArray *hits;
	GHashTableIter iter;
	gpointer key;

	(void)error;
	self = TICKER_FIXTURE_PROVIDER(provider);
	needle = g_utf8_casefold(query, -1);
	upper = ticker_symbol_normalize(query);
	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	ensure_files(self);

	g_hash_table_iter_init(&iter, self->files);
	while (g_hash_table_iter_next(&iter, &key, NULL)) {
		g_autofree gchar *folded = NULL;
		FixtureEntry *entry;
		TickerSearchHit *hit;
		gdouble score;

		entry = lookup_entry(self, key, NULL);
		if (entry == NULL)
			continue;
		score = 0.0;
		if (g_strcmp0(key, upper) == 0)
			score = 1.0;
		else if (g_str_has_prefix(key, upper))
			score = 0.8;
		else if (entry->profile->name != NULL) {
			folded = g_utf8_casefold(entry->profile->name, -1);
			if (strstr(folded, needle) != NULL)
				score = 0.5;
		}
		if (score == 0.0)
			continue;
		hit = ticker_search_hit_new(key, entry->profile->name, entry->profile->kind, score);
		hit->exchange = g_strdup(entry->profile->exchange);
		hit->provider = g_strdup("fixture");
		g_ptr_array_add(hits, hit);
	}
	g_ptr_array_sort(hits, compare_hits);
	if (limit > 0 && hits->len > limit)
		g_ptr_array_set_size(hits, limit);
	return hits;
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_fixture_provider_finalize(
	GObject *object
){
	TickerFixtureProvider *self;

	self = TICKER_FIXTURE_PROVIDER(object);
	g_free(self->directory);
	g_clear_pointer(&self->files, g_hash_table_unref);
	g_clear_pointer(&self->entries, g_hash_table_unref);

	G_OBJECT_CLASS(ticker_fixture_provider_parent_class)->finalize(object);
}

static void
ticker_fixture_provider_class_init(
	TickerFixtureProviderClass *klass
){
	TickerLocalProviderClass *local_class;

	G_OBJECT_CLASS(klass)->finalize = ticker_fixture_provider_finalize;

	local_class = TICKER_LOCAL_PROVIDER_CLASS(klass);
	local_class->lookup_quote = fixture_lookup_quote;
	local_class->lookup_history = fixture_lookup_history;
	local_class->lookup_dividends = fixture_lookup_dividends;
	local_class->lookup_splits = fixture_lookup_splits;
	local_class->lookup_fundamentals = fixture_lookup_fundamentals;
	local_class->lookup_metric = fixture_lookup_metric;
	local_class->lookup_profile = fixture_lookup_profile;
	local_class->search = fixture_search;
}

static void
ticker_fixture_provider_init(
	TickerFixtureProvider *self
){
	self->entries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, fixture_entry_free);
}

/**
 * ticker_fixture_provider_new:
 * @directory: a directory of <SYMBOL>.yaml files; it need not exist yet
 *
 * A provider named "fixture" serving the files in @directory.
 *
 * Returns: (transfer full): the provider
 */
TickerFixtureProvider *
ticker_fixture_provider_new(
	const gchar *directory
){
	TickerFixtureProvider *self;

	g_return_val_if_fail(directory != NULL, NULL);

	self = g_object_new(TICKER_TYPE_FIXTURE_PROVIDER, "name", "fixture",
		"label", "Local fixture files", NULL);
	self->directory = g_strdup(directory);
	return self;
}

/**
 * ticker_fixture_provider_get_directory:
 * @self: a fixture provider
 *
 * Returns: (transfer none): the directory it serves
 */
const gchar *
ticker_fixture_provider_get_directory(
	TickerFixtureProvider *self
){
	g_return_val_if_fail(TICKER_IS_FIXTURE_PROVIDER(self), NULL);

	return self->directory;
}

/**
 * ticker_fixture_provider_reload:
 * @self: a fixture provider
 *
 * Forgets every parsed file, so edited or added files are read again.
 */
void
ticker_fixture_provider_reload(
	TickerFixtureProvider *self
){
	g_return_if_fail(TICKER_IS_FIXTURE_PROVIDER(self));

	g_clear_pointer(&self->files, g_hash_table_unref);
	g_hash_table_remove_all(self->entries);
}
