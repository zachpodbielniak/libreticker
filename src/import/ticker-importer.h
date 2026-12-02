/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-importer.h - reading a broker's export into transactions.
 *
 * An importer recognises the files it reads (sniff: a confidence from 0
 * to 100) and parses one into a TickerImportBatch: the transactions it
 * holds, each with the key of the account it belongs to (the account
 * number, or the account's name when the file has no numbers), the
 * accounts the file names, the positions a holdings export reports (for
 * reconciliation), and a warning for every row it could not take as it
 * was. An importer never touches the store: the ledger applies a batch
 * (ticker_ledger_import()), so a dry run is the same parse with nothing
 * written.
 */

#ifndef TICKER_IMPORTER_H
#define TICKER_IMPORTER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../ledger/ticker-ledger-types.h"

G_BEGIN_DECLS

/**
 * TickerImportBatch:
 * @format: the importer that read it ("fidelity-history")
 * @transactions: (element-type TickerTransaction): the transactions, in
 *   file order, with fingerprints
 * @transaction_accounts: (element-type utf8): the account key of each transaction
 * @accounts: (element-type TickerAccount): the accounts the file names
 *   (id 0), keyed by number (or name)
 * @positions: (element-type TickerPosition): reported holdings
 * @position_accounts: (element-type utf8): the account key of each position
 * @snapshot_day: the day the holdings are as of, or %TICKER_DAY_NONE
 * @warnings: (element-type utf8): "line 12: ..." for every row not taken as is
 * @rows: data rows read
 * @skipped: rows left out (pending, options, unreadable)
 *
 * What one file says.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gchar     *format;
	GPtrArray *transactions;
	GPtrArray *transaction_accounts;
	GPtrArray *accounts;
	GPtrArray *positions;
	GPtrArray *position_accounts;
	TickerDay  snapshot_day;
	GPtrArray *warnings;
	guint      rows;
	guint      skipped;
} TickerImportBatch;

GType
ticker_import_batch_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_IMPORT_BATCH (ticker_import_batch_get_type())

TickerImportBatch *
ticker_import_batch_new(
	const gchar *format
);

TickerImportBatch *
ticker_import_batch_ref(
	TickerImportBatch *self
);

void
ticker_import_batch_unref(
	TickerImportBatch *self
);

void
ticker_import_batch_add_transaction(
	TickerImportBatch *self,
	TickerTransaction *transaction,
	const gchar       *account_key
);

void
ticker_import_batch_add_account(
	TickerImportBatch *self,
	TickerAccount     *account
);

void
ticker_import_batch_add_position(
	TickerImportBatch *self,
	TickerPosition    *position,
	const gchar       *account_key
);

void
ticker_import_batch_warn(
	TickerImportBatch *self,
	guint              line,
	const gchar       *format,
	...
) G_GNUC_PRINTF(3, 4);

gchar *
ticker_import_fingerprint(
	const gchar * const *fields,
	guint                occurrence
);

#define TICKER_TYPE_IMPORTER (ticker_importer_get_type())

G_DECLARE_INTERFACE(TickerImporter, ticker_importer, TICKER, IMPORTER, GObject)

/**
 * TickerImporterInterface:
 * @g_iface: the parent interface
 * @get_name: the stable name ("fidelity-history"); required
 * @get_label: a readable name; optional
 * @sniff: how sure the importer is that it reads @data (0: not at all,
 *   100: certain); required
 * @parse: reads @data into a batch; required
 *
 * The importer interface.
 */
struct _TickerImporterInterface
{
	GTypeInterface g_iface;

	const gchar *
	(*get_name)(
		TickerImporter *self
	);

	const gchar *
	(*get_label)(
		TickerImporter *self
	);

	guint
	(*sniff)(
		TickerImporter *self,
		GBytes         *data
	);

	TickerImportBatch *
	(*parse)(
		TickerImporter  *self,
		GBytes          *data,
		GError         **error
	);

	/*< private >*/
	gpointer padding[8];
};

const gchar *
ticker_importer_get_name(
	TickerImporter *self
);

const gchar *
ticker_importer_get_label(
	TickerImporter *self
);

guint
ticker_importer_sniff(
	TickerImporter *self,
	GBytes         *data
);

TickerImportBatch *
ticker_importer_parse(
	TickerImporter  *self,
	GBytes          *data,
	GError         **error
);

TickerImporter *
ticker_importer_choose(
	GPtrArray  *importers,
	GBytes     *data,
	GError    **error
);

/* the built-in importers */

#define TICKER_TYPE_FIDELITY_HISTORY_IMPORTER (ticker_fidelity_history_importer_get_type())
G_DECLARE_FINAL_TYPE(TickerFidelityHistoryImporter, ticker_fidelity_history_importer, TICKER,
	FIDELITY_HISTORY_IMPORTER, GObject)

TickerFidelityHistoryImporter *
ticker_fidelity_history_importer_new(
	void
);

#define TICKER_TYPE_FIDELITY_POSITIONS_IMPORTER (ticker_fidelity_positions_importer_get_type())
G_DECLARE_FINAL_TYPE(TickerFidelityPositionsImporter, ticker_fidelity_positions_importer, TICKER,
	FIDELITY_POSITIONS_IMPORTER, GObject)

TickerFidelityPositionsImporter *
ticker_fidelity_positions_importer_new(
	void
);

#define TICKER_TYPE_MAPPED_IMPORTER (ticker_mapped_importer_get_type())
G_DECLARE_FINAL_TYPE(TickerMappedImporter, ticker_mapped_importer, TICKER, MAPPED_IMPORTER, GObject)

TickerMappedImporter *
ticker_mapped_importer_new_from_data(
	const gchar  *yaml,
	const gchar  *origin,
	GError      **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerImportBatch, ticker_import_batch_unref)

G_END_DECLS

#endif /* TICKER_IMPORTER_H */
