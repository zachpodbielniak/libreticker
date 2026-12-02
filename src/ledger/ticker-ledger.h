/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger.h - accounts and their transactions, stored; holdings,
 * income and reconciliation computed from them.
 *
 * The ledger is the one place accounts and transactions are written. It
 * applies import batches (idempotently: a transaction whose fingerprint
 * the account already has is a duplicate, not a second record), keeps
 * the holdings a positions export reports, and answers what is held,
 * what it cost, what it paid and whether the broker agrees. Every change
 * emits ::changed.
 */

#ifndef TICKER_LEDGER_H
#define TICKER_LEDGER_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <gio/gio.h>

#include "../store/ticker-store.h"
#include "../import/ticker-importer.h"
#include "ticker-ledger-types.h"

G_BEGIN_DECLS

/**
 * TickerImportReport:
 * @import_id: the stored import, or 0 for a dry run
 * @format: the importer's name
 * @rows: data rows in the file
 * @added: transactions added
 * @duplicates: transactions already in their account
 * @skipped: rows the importer left out
 * @positions: reported holdings saved
 * @accounts_created: (element-type utf8): accounts the import created
 * @warnings: (element-type utf8): the importer's warnings
 * @dry_run: whether nothing was written
 *
 * What an import did (or, for a dry run, would do).
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64     import_id;
	gchar     *format;
	guint      rows;
	guint      added;
	guint      duplicates;
	guint      skipped;
	guint      positions;
	GPtrArray *accounts_created;
	GPtrArray *warnings;
	gboolean   dry_run;
} TickerImportReport;

GType
ticker_import_report_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_IMPORT_REPORT (ticker_import_report_get_type())

TickerImportReport *
ticker_import_report_ref(
	TickerImportReport *self
);

void
ticker_import_report_unref(
	TickerImportReport *self
);

/**
 * TickerReconcileItem:
 * @account_id: the account
 * @symbol: the security
 * @reported: shares the broker reported
 * @computed: shares the ledger holds on that day
 * @reported_cost: the cost basis the broker reported
 * @computed_cost: the ledger's cost basis
 * @agrees: whether the share counts agree (to a thousandth of a share)
 *
 * One security of a reconciliation.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64        account_id;
	gchar        *symbol;
	TickerDecimal reported;
	TickerDecimal computed;
	TickerDecimal reported_cost;
	TickerDecimal computed_cost;
	gboolean      agrees;
} TickerReconcileItem;

GType
ticker_reconcile_item_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_RECONCILE_ITEM (ticker_reconcile_item_get_type())

TickerReconcileItem *
ticker_reconcile_item_ref(
	TickerReconcileItem *self
);

void
ticker_reconcile_item_unref(
	TickerReconcileItem *self
);

#define TICKER_TYPE_LEDGER (ticker_ledger_get_type())

G_DECLARE_FINAL_TYPE(TickerLedger, ticker_ledger, TICKER, LEDGER, GObject)

TickerLedger *
ticker_ledger_new(
	TickerStore *store
);

/* accounts */

GPtrArray *
ticker_ledger_list_accounts(
	TickerLedger  *self,
	GError       **error
);

TickerAccount *
ticker_ledger_find_account(
	TickerLedger  *self,
	const gchar   *name_or_number,
	GError       **error
);

TickerAccount *
ticker_ledger_get_account(
	TickerLedger  *self,
	gint64         id,
	GError       **error
);

gboolean
ticker_ledger_add_account(
	TickerLedger   *self,
	TickerAccount  *account,
	GError        **error
);

gboolean
ticker_ledger_update_account(
	TickerLedger   *self,
	TickerAccount  *account,
	GError        **error
);

gboolean
ticker_ledger_delete_account(
	TickerLedger  *self,
	gint64         id,
	GError       **error
);

/* transactions */

gboolean
ticker_ledger_add_transaction(
	TickerLedger       *self,
	TickerTransaction  *transaction,
	GError            **error
);

gboolean
ticker_ledger_delete_transaction(
	TickerLedger  *self,
	gint64         id,
	GError       **error
);

GPtrArray *
ticker_ledger_list_transactions(
	TickerLedger  *self,
	gint64         account_id,
	const gchar   *symbol,
	TickerDay      from,
	TickerDay      to,
	GError       **error
);

/* holdings, income, reconciliation */

TickerLedgerState *
ticker_ledger_compute(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay      as_of,
	GError       **error
);

GPtrArray *
ticker_ledger_list_income(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay      from,
	TickerDay      to,
	GError       **error
);

GPtrArray *
ticker_ledger_reconcile(
	TickerLedger  *self,
	gint64         account_id,
	TickerDay     *day,
	GError       **error
);

/* imports */

TickerImportReport *
ticker_ledger_import(
	TickerLedger       *self,
	TickerImportBatch  *batch,
	TickerAccount      *into,
	const gchar        *file,
	gboolean            dry_run,
	GError            **error
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerImportReport, ticker_import_report_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerReconcileItem, ticker_reconcile_item_unref)

G_END_DECLS

#endif /* TICKER_LEDGER_H */
