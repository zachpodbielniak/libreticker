/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-importer.c - the importer interface, import batches, and the
 * choice of an importer for a file.
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_BOXED_TYPE(TickerImportBatch, ticker_import_batch, ticker_import_batch_ref, ticker_import_batch_unref)

G_DEFINE_INTERFACE(TickerImporter, ticker_importer, G_TYPE_OBJECT)

static void
ticker_importer_default_init(
	TickerImporterInterface *iface
){
	(void)iface;
}

/**
 * ticker_import_batch_new:
 * @format: the importer's name
 *
 * Returns: (transfer full): an empty batch
 */
TickerImportBatch *
ticker_import_batch_new(
	const gchar *format
){
	TickerImportBatch *self;

	self = g_new0(TickerImportBatch, 1);
	g_atomic_ref_count_init(&self->ref_count);
	self->format = g_strdup(format);
	self->transactions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_transaction_unref);
	self->transaction_accounts = g_ptr_array_new_with_free_func(g_free);
	self->accounts = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_account_unref);
	self->positions = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_position_unref);
	self->position_accounts = g_ptr_array_new_with_free_func(g_free);
	self->warnings = g_ptr_array_new_with_free_func(g_free);
	self->snapshot_day = TICKER_DAY_NONE;
	return self;
}

/**
 * ticker_import_batch_ref:
 * @self: a batch
 *
 * Returns: (transfer full): @self
 */
TickerImportBatch *
ticker_import_batch_ref(
	TickerImportBatch *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_import_batch_unref:
 * @self: a batch
 *
 * Drops a reference.
 */
void
ticker_import_batch_unref(
	TickerImportBatch *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->format);
	g_ptr_array_unref(self->transactions);
	g_ptr_array_unref(self->transaction_accounts);
	g_ptr_array_unref(self->accounts);
	g_ptr_array_unref(self->positions);
	g_ptr_array_unref(self->position_accounts);
	g_ptr_array_unref(self->warnings);
	g_free(self);
}

/**
 * ticker_import_batch_add_transaction:
 * @self: a batch
 * @transaction: (transfer full): a transaction
 * @account_key: the key of its account (see #TickerImportBatch)
 *
 * Adds a transaction.
 */
void
ticker_import_batch_add_transaction(
	TickerImportBatch *self,
	TickerTransaction *transaction,
	const gchar       *account_key
){
	g_return_if_fail(self != NULL && transaction != NULL);

	g_ptr_array_add(self->transactions, transaction);
	g_ptr_array_add(self->transaction_accounts, g_strdup(account_key != NULL ? account_key : ""));
}

/**
 * ticker_import_batch_add_account:
 * @self: a batch
 * @account: (transfer full): an account the file names
 *
 * Adds an account unless one with the same key (number, else name) is there.
 */
void
ticker_import_batch_add_account(
	TickerImportBatch *self,
	TickerAccount     *account
){
	const gchar *key;
	guint i;

	g_return_if_fail(self != NULL && account != NULL);

	key = account->number != NULL ? account->number : account->name;
	for (i = 0; i < self->accounts->len; i++) {
		TickerAccount *known = g_ptr_array_index(self->accounts, i);

		if (g_strcmp0(known->number != NULL ? known->number : known->name, key) == 0) {
			ticker_account_unref(account);
			return;
		}
	}
	g_ptr_array_add(self->accounts, account);
}

/**
 * ticker_import_batch_add_position:
 * @self: a batch
 * @position: (transfer full): a reported holding
 * @account_key: the key of its account
 *
 * Adds a reported holding.
 */
void
ticker_import_batch_add_position(
	TickerImportBatch *self,
	TickerPosition    *position,
	const gchar       *account_key
){
	g_return_if_fail(self != NULL && position != NULL);

	g_ptr_array_add(self->positions, position);
	g_ptr_array_add(self->position_accounts, g_strdup(account_key != NULL ? account_key : ""));
}

/**
 * ticker_import_batch_warn:
 * @self: a batch
 * @line: the file line, or 0
 * @format: a printf format
 * @...: its arguments
 *
 * Records why a row was not taken as it was.
 */
void
ticker_import_batch_warn(
	TickerImportBatch *self,
	guint              line,
	const gchar       *format,
	...
){
	g_autofree gchar *text = NULL;
	va_list args;

	g_return_if_fail(self != NULL && format != NULL);

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	g_ptr_array_add(self->warnings, line > 0 ? g_strdup_printf("line %u: %s", line, text) : g_strdup(text));
}

/**
 * ticker_import_fingerprint:
 * @fields: (array zero-terminated=1): what identifies a row
 * @occurrence: how many identical rows came before it in the file
 *
 * A stable identity for an imported row: the same row in a later export
 * of the same account has the same fingerprint, so importing twice adds
 * nothing; two identical rows in one file (two equal dividends on a day)
 * stay two.
 *
 * Returns: (transfer full): a hex digest
 */
gchar *
ticker_import_fingerprint(
	const gchar * const *fields,
	guint                occurrence
){
	g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
	g_autofree gchar *count = g_strdup_printf("#%u", occurrence);
	guint i;

	for (i = 0; fields[i] != NULL; i++) {
		g_autofree gchar *folded = g_ascii_strup(fields[i], -1);

		g_strstrip(folded);
		g_checksum_update(checksum, (const guchar *)folded, -1);
		g_checksum_update(checksum, (const guchar *)"\x1f", 1);
	}
	g_checksum_update(checksum, (const guchar *)count, -1);
	return g_strdup(g_checksum_get_string(checksum));
}

/* ---------------------------------------------------------------------------
 * The interface
 * ------------------------------------------------------------------------- */

/**
 * ticker_importer_get_name:
 * @self: an importer
 *
 * Returns: (transfer none): its stable name
 */
const gchar *
ticker_importer_get_name(
	TickerImporter *self
){
	g_return_val_if_fail(TICKER_IS_IMPORTER(self), NULL);

	return TICKER_IMPORTER_GET_IFACE(self)->get_name(self);
}

/**
 * ticker_importer_get_label:
 * @self: an importer
 *
 * Returns: (transfer none): its readable name
 */
const gchar *
ticker_importer_get_label(
	TickerImporter *self
){
	TickerImporterInterface *iface;

	g_return_val_if_fail(TICKER_IS_IMPORTER(self), NULL);

	iface = TICKER_IMPORTER_GET_IFACE(self);
	return iface->get_label != NULL ? iface->get_label(self) : iface->get_name(self);
}

/**
 * ticker_importer_sniff:
 * @self: an importer
 * @data: a file's bytes
 *
 * Returns: how sure the importer is that it reads @data, 0 to 100
 */
guint
ticker_importer_sniff(
	TickerImporter *self,
	GBytes         *data
){
	g_return_val_if_fail(TICKER_IS_IMPORTER(self), 0);
	g_return_val_if_fail(data != NULL, 0);

	return MIN(TICKER_IMPORTER_GET_IFACE(self)->sniff(self, data), 100u);
}

/**
 * ticker_importer_parse:
 * @self: an importer
 * @data: a file's bytes
 * @error: return location for a %TICKER_ERROR_PARSE error
 *
 * Returns: (transfer full) (nullable): what the file says
 */
TickerImportBatch *
ticker_importer_parse(
	TickerImporter  *self,
	GBytes          *data,
	GError         **error
){
	g_return_val_if_fail(TICKER_IS_IMPORTER(self), NULL);
	g_return_val_if_fail(data != NULL, NULL);

	return TICKER_IMPORTER_GET_IFACE(self)->parse(self, data, error);
}

/**
 * ticker_importer_choose:
 * @importers: (element-type TickerImporter): the candidates
 * @data: a file's bytes
 * @error: return location for a %TICKER_ERROR_UNSUPPORTED error
 *
 * Returns: (transfer none) (nullable): the importer most sure it reads
 *   @data, or %NULL when none recognises it
 */
TickerImporter *
ticker_importer_choose(
	GPtrArray  *importers,
	GBytes     *data,
	GError    **error
){
	TickerImporter *best;
	guint best_score;
	guint i;

	g_return_val_if_fail(importers != NULL && data != NULL, NULL);

	best = NULL;
	best_score = 0;
	for (i = 0; i < importers->len; i++) {
		TickerImporter *importer = g_ptr_array_index(importers, i);
		guint score = ticker_importer_sniff(importer, data);

		if (score > best_score) {
			best = importer;
			best_score = score;
		}
	}
	if (best == NULL || best_score < 30) {
		GString *names = g_string_new(NULL);

		for (i = 0; i < importers->len; i++)
			g_string_append_printf(names, "%s%s", i > 0 ? ", " : "",
				ticker_importer_get_name(g_ptr_array_index(importers, i)));
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
			"no importer recognises the file; name one with --format (%s)", names->str);
		g_string_free(names, TRUE);
		return NULL;
	}
	return best;
}
