/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-mapped-importer.c - any broker's CSV, described in YAML.
 *
 *   name: schwab                        # what --format names it
 *   label: Charles Schwab
 *   header: Date                        # the header row's first field
 *   sniff: ["Date,Action,Symbol", "Fees & Comm"]   # text a file of it holds
 *   date_format: "%m/%d/%Y"             # %m/%d/%Y, %Y-%m-%d, %d/%m/%Y, %m-%d-%Y, %b-%d-%Y
 *   account: "Schwab Brokerage"         # the account, when no column names it
 *   columns:                            # field -> header text
 *     date: Date
 *     action: Action
 *     symbol: Symbol
 *     description: Description
 *     quantity: Quantity
 *     price: Price
 *     fees: "Fees & Comm"
 *     amount: Amount
 *     account: Account                  # optional
 *   actions:                            # first match wins (case-insensitive substring)
 *     - { match: "Reinvest Shares", kind: reinvest }
 *     - { match: "Qualified Dividend", kind: dividend }
 *     - { match: "Buy", kind: buy }
 *
 * Kinds are the transaction kinds (buy, sell, dividend, reinvest,
 * interest, capital-gain, return-of-capital, fee, tax, deposit,
 * withdrawal, split, transfer-in, transfer-out, sweep, adjustment). The
 * table ends at the first row whose date cannot be read; an action no
 * rule matches is kept as "other" with a warning, as Fidelity's are.
 * Files live in ~/.config/libreticker/importers/ (and built in under
 * data/importers/); `libreticker import formats` lists them.
 */

#include <string.h>

#include "ticker.h"
#include "ticker-csv-private.h"
#include "../config/ticker-yaml-private.h"
#include "../config/ticker-catalog-private.h"
#include "ticker-import-private.h"

typedef struct
{
	gchar                 *match;
	TickerTransactionKind  kind;
} Rule;

struct _TickerMappedImporter
{
	GObject parent_instance;

	gchar     *name;
	gchar     *label;
	gchar     *header;
	gchar     *date_format;
	gchar     *account;
	GStrv      sniff;
	GHashTable *columns;    /* field -> header text */
	GArray    *rules;       /* Rule */
};

static void ticker_mapped_importer_iface_init(TickerImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerMappedImporter, ticker_mapped_importer, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_IMPORTER, ticker_mapped_importer_iface_init))

static void
rule_clear(
	gpointer data
){
	g_free(((Rule *)data)->match);
}

static void
ticker_mapped_importer_finalize(
	GObject *object
){
	TickerMappedImporter *self = TICKER_MAPPED_IMPORTER(object);

	g_free(self->name);
	g_free(self->label);
	g_free(self->header);
	g_free(self->date_format);
	g_free(self->account);
	g_strfreev(self->sniff);
	g_hash_table_unref(self->columns);
	g_array_unref(self->rules);

	G_OBJECT_CLASS(ticker_mapped_importer_parent_class)->finalize(object);
}

static void
ticker_mapped_importer_class_init(
	TickerMappedImporterClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_mapped_importer_finalize;
}

static void
ticker_mapped_importer_init(
	TickerMappedImporter *self
){
	self->columns = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->rules = g_array_new(FALSE, TRUE, sizeof(Rule));
	g_array_set_clear_func(self->rules, rule_clear);
}

/* an importer from its parsed description */
static TickerMappedImporter *
from_mapping(
	YamlMapping  *map,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(TickerMappedImporter) self = NULL;
	static const gchar * const fields[] = { "date", "action", "symbol", "description", "quantity", "price",
		"fees", "amount", "account", NULL };
	YamlMapping *columns;
	YamlSequence *actions;
	guint i;

	self = g_object_new(TICKER_TYPE_MAPPED_IMPORTER, NULL);
	self->name = g_strdup(ticker_yaml_string(map, "name"));
	self->label = g_strdup(ticker_yaml_string(map, "label"));
	self->header = g_strdup(ticker_yaml_string(map, "header"));
	self->date_format = g_strdup(ticker_yaml_string(map, "date_format") != NULL ?
		ticker_yaml_string(map, "date_format") : "%m/%d/%Y");
	self->account = g_strdup(ticker_yaml_string(map, "account"));
	self->sniff = ticker_yaml_strv(map, "sniff");
	if (self->name == NULL || self->header == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: an importer needs 'name' and 'header'", origin);
		return NULL;
	}
	columns = ticker_yaml_mapping(map, "columns");
	for (i = 0; fields[i] != NULL; i++) {
		const gchar *header = ticker_yaml_string(columns, fields[i]);

		if (header != NULL)
			g_hash_table_insert(self->columns, g_strdup(fields[i]), g_strdup(header));
	}
	if (!g_hash_table_contains(self->columns, "date") || !g_hash_table_contains(self->columns, "amount") ||
	    !g_hash_table_contains(self->columns, "action")) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: columns needs at least 'date', 'action' and 'amount'", origin);
		return NULL;
	}
	actions = ticker_yaml_sequence(map, "actions");
	for (i = 0; actions != NULL && i < yaml_sequence_get_length(actions); i++) {
		YamlMapping *entry = yaml_sequence_get_mapping_element(actions, i);
		const gchar *match = ticker_yaml_string(entry, "match");
		Rule rule;
		gint kind;

		if (match == NULL || !ticker_enum_from_nick(TICKER_TYPE_TRANSACTION_KIND, ticker_yaml_string(entry, "kind"),
				&kind)) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
				"%s: actions[%u] needs 'match' and a 'kind' such as buy, sell, dividend", origin, i);
			return NULL;
		}
		rule.match = g_ascii_strup(match, -1);
		rule.kind = (TickerTransactionKind)kind;
		g_array_append_val(self->rules, rule);
	}
	return g_steal_pointer(&self);
}

/**
 * ticker_mapped_importer_new_from_data:
 * @yaml: the description (see ticker-mapped-importer.c)
 * @origin: where it came from, for messages
 * @error: return location for a %TICKER_ERROR_PARSE error naming the key
 *
 * Returns: (transfer full) (nullable): the importer
 */
TickerMappedImporter *
ticker_mapped_importer_new_from_data(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
){
	g_autoptr(YamlNode) root = NULL;
	YamlMapping *map;

	g_return_val_if_fail(yaml != NULL, NULL);

	root = ticker_yaml_load_data(yaml, -1, origin, error);
	if (root == NULL)
		return NULL;
	map = ticker_yaml_as_mapping(root, origin, "an importer", error);
	if (map == NULL)
		return NULL;
	return from_mapping(map, origin, error);
}

static gpointer
load_one(
	YamlMapping  *root,
	const gchar  *origin,
	gboolean      builtin,
	GError      **error
){
	(void)builtin;
	return from_mapping(root, origin, error);
}

static const gchar *
name_of(
	gpointer item
){
	return TICKER_MAPPED_IMPORTER(item)->name;
}

GPtrArray *
ticker_mapped_importers_load(
	const gchar *user_dir,
	GPtrArray   *problems
){
	return ticker_catalog_load("importers", user_dir, load_one, name_of, g_object_unref, problems);
}

static const gchar *
mapped_get_name(
	TickerImporter *importer
){
	return TICKER_MAPPED_IMPORTER(importer)->name;
}

static const gchar *
mapped_get_label(
	TickerImporter *importer
){
	TickerMappedImporter *self = TICKER_MAPPED_IMPORTER(importer);

	return self->label != NULL ? self->label : self->name;
}

static guint
mapped_sniff(
	TickerImporter *importer,
	GBytes         *data
){
	TickerMappedImporter *self = TICKER_MAPPED_IMPORTER(importer);
	gsize length;
	const gchar *text = g_bytes_get_data(data, &length);
	g_autofree gchar *head = g_strndup(text, MIN(length, 4096));
	guint score;
	guint i;

	/* a description without sniff text is only chosen by name */
	if (self->sniff == NULL || self->sniff[0] == NULL)
		return 0;
	score = 0;
	for (i = 0; self->sniff[i] != NULL; i++)
		if (strstr(head, self->sniff[i]) != NULL)
			score += 90 / g_strv_length(self->sniff);
	return score;
}

static gint
column(
	TickerMappedImporter *self,
	TickerCsvRow         *header,
	const gchar          *field
){
	const gchar *name = g_hash_table_lookup(self->columns, field);

	return name != NULL ? ticker_csv_column(header, name, NULL) : -1;
}

static TickerImportBatch *
mapped_parse(
	TickerImporter  *importer,
	GBytes          *data,
	GError         **error
){
	TickerMappedImporter *self = TICKER_MAPPED_IMPORTER(importer);
	g_autoptr(GPtrArray) rows = NULL;
	g_autoptr(GHashTable) seen = NULL;
	TickerImportBatch *batch;
	TickerCsvRow *header;
	gconstpointer text;
	gsize length;
	gint start;
	gint c_date;
	gint c_action;
	gint c_symbol;
	gint c_description;
	gint c_quantity;
	gint c_price;
	gint c_fees;
	gint c_amount;
	gint c_account;
	guint i;
	guint j;

	text = g_bytes_get_data(data, &length);
	rows = ticker_csv_parse(text, length, error);
	if (rows == NULL)
		return NULL;
	start = -1;
	for (i = 0; i < rows->len && start < 0; i++)
		if (g_ascii_strcasecmp(ticker_csv_field(g_ptr_array_index(rows, i), 0), self->header) == 0)
			start = (gint)i;
	if (start < 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE, "%s: no header row starting with \"%s\"", self->name,
			self->header);
		return NULL;
	}
	header = g_ptr_array_index(rows, start);
	c_date = column(self, header, "date");
	c_action = column(self, header, "action");
	c_symbol = column(self, header, "symbol");
	c_description = column(self, header, "description");
	c_quantity = column(self, header, "quantity");
	c_price = column(self, header, "price");
	c_fees = column(self, header, "fees");
	c_amount = column(self, header, "amount");
	c_account = column(self, header, "account");
	if (c_date < 0 || c_action < 0 || c_amount < 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"%s: the file lacks the date, action or amount column the description names", self->name);
		return NULL;
	}

	batch = ticker_import_batch_new(self->name);
	seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (i = (guint)start + 1; i < rows->len; i++) {
		TickerCsvRow *row = g_ptr_array_index(rows, i);
		const gchar *action = ticker_csv_field(row, c_action);
		const gchar *symbol = ticker_csv_field(row, c_symbol);
		const gchar *account = c_account >= 0 && *ticker_csv_field(row, c_account) != '\0' ?
			ticker_csv_field(row, c_account) : (self->account != NULL ? self->account : self->name);
		g_autofree gchar *upper = g_ascii_strup(action, -1);
		TickerTransactionKind kind = TICKER_TRANSACTION_KIND_OTHER;
		TickerTransaction *t;
		TickerDecimal quantity;
		TickerDecimal price;
		TickerDecimal fees;
		TickerDecimal amount;
		TickerDay day;
		gboolean matched;
		guint occurrence;

		day = ticker_csv_date(ticker_csv_field(row, c_date), self->date_format);
		if (day == TICKER_DAY_NONE)
			break;    /* the end of the table */
		batch->rows++;
		if (!ticker_csv_amount(ticker_csv_field(row, c_quantity), &quantity, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c_price), &price, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c_fees), &fees, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c_amount), &amount, NULL)) {
			batch->skipped++;
			ticker_import_batch_warn(batch, row->line, "an amount cannot be read: left out");
			continue;
		}
		matched = FALSE;
		for (j = 0; j < self->rules->len && !matched; j++) {
			Rule *rule = &g_array_index(self->rules, Rule, j);

			if (strstr(upper, rule->match) != NULL) {
				kind = rule->kind;
				matched = TRUE;
			}
		}
		if (!matched)
			ticker_import_batch_warn(batch, row->line, "\"%s\" matches no action of %s: kept as \"other\"", action,
				self->name);
		{
			TickerAccount *record = ticker_account_new(account);

			record->broker = g_strdup(self->name);
			ticker_import_batch_add_account(batch, record);
		}
		t = ticker_transaction_new(kind, day);
		ticker_transaction_set_symbol(t, *symbol != '\0' ? symbol : NULL);
		if (kind == TICKER_TRANSACTION_KIND_BUY || kind == TICKER_TRANSACTION_KIND_REINVEST ||
		    kind == TICKER_TRANSACTION_KIND_TRANSFER_IN)
			ticker_decimal_abs(&quantity, &t->quantity, NULL);
		else if (kind == TICKER_TRANSACTION_KIND_SELL || kind == TICKER_TRANSACTION_KIND_TRANSFER_OUT) {
			ticker_decimal_abs(&quantity, &t->quantity, NULL);
			ticker_decimal_neg(&t->quantity, &t->quantity, NULL);
		} else if (kind == TICKER_TRANSACTION_KIND_SPLIT || kind == TICKER_TRANSACTION_KIND_ADJUSTMENT)
			t->quantity = quantity;
		ticker_decimal_abs(&price, &t->price, NULL);
		ticker_decimal_abs(&fees, &t->fees, NULL);
		t->amount = amount;
		ticker_transaction_set_description(t, c_description >= 0 && *ticker_csv_field(row, c_description) != '\0' ?
			ticker_csv_field(row, c_description) : action);
		{
			const gchar *fields[] = { account, ticker_csv_field(row, c_date), action, symbol,
				ticker_csv_field(row, c_quantity), ticker_csv_field(row, c_price), ticker_csv_field(row, c_amount), NULL };
			g_autofree gchar *key = g_strjoinv("\x1f", (gchar **)fields);

			occurrence = GPOINTER_TO_UINT(g_hash_table_lookup(seen, key));
			g_hash_table_replace(seen, g_strdup(key), GUINT_TO_POINTER(occurrence + 1));
			t->fingerprint = ticker_import_fingerprint(fields, occurrence);
		}
		ticker_import_batch_add_transaction(batch, t, account);
	}
	return batch;
}

static void
ticker_mapped_importer_iface_init(
	TickerImporterInterface *iface
){
	iface->get_name = mapped_get_name;
	iface->get_label = mapped_get_label;
	iface->sniff = mapped_sniff;
	iface->parse = mapped_parse;
}
