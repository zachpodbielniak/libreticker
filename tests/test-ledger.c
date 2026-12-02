/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-ledger.c - accounts, transactions, the lot engine, CSV reading,
 * the importers, idempotent imports and reconciliation.
 *
 * The Fidelity fixtures (tests/fixtures/import/) are shaped like the real
 * exports, with the edges that break naive readers: a byte-order mark,
 * CRLF, blank lines before the header, quoted commas and a line break
 * inside a field, a row still processing, an option contract, an
 * activity nobody knows, a dividend and its reinvestment, the core money
 * market, two identical dividends on one day, a split, a transfer in
 * without a cost, a negative amount in parentheses and the disclaimers
 * after the table.
 */

#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"
#include "import/ticker-csv-private.h"

static TickerDay
day(
	const gchar *text
){
	return ticker_day_parse(text, NULL);
}

static TickerDecimal
dec(
	const gchar *text
){
	TickerDecimal value;

	g_assert_true(ticker_decimal_parse(text, &value, NULL));
	return value;
}

static void
assert_decimal(
	const TickerDecimal *value,
	const gchar         *text
){
	TickerDecimal expected = dec(text);
	g_autofree gchar *shown = ticker_decimal_to_string(value);

	if (!ticker_decimal_equal(value, &expected))
		g_error("expected %s, got %s", text, shown);
}

static GBytes *
fixture(
	const gchar *name
){
	g_autofree gchar *path = ticker_test_fixture_path("import", name, NULL);
	gchar *contents;
	gsize length;

	g_assert_true(g_file_get_contents(path, &contents, &length, NULL));
	return g_bytes_new_take(contents, length);
}

/* a transaction for the lot engine */
static TickerTransaction *
tx(
	const gchar           *when,
	TickerTransactionKind  kind,
	const gchar           *symbol,
	const gchar           *quantity,
	const gchar           *amount
){
	static gint64 next_id = 1;
	TickerTransaction *t = ticker_transaction_new(kind, day(when));

	t->id = next_id++;
	t->account_id = 1;
	ticker_transaction_set_symbol(t, symbol);
	t->quantity = dec(quantity);
	t->amount = dec(amount);
	return t;
}

/* ---------------------------------------------------------------------------
 * CSV
 * ------------------------------------------------------------------------- */

static void
test_csv(
	void
){
	static const gchar text[] =
		"\xef\xbb\xbf" "a,b,c\r\n"
		"\r\n"
		"1,\"two, with comma\",\"three \"\"quoted\"\"\"\r\n"
		"\"multi\nline\",x\n"
		"last,row,without,newline";
	g_autoptr(GPtrArray) rows = NULL;
	g_autoptr(GError) error = NULL;
	TickerCsvRow *row;
	TickerDecimal value;
	gboolean present;

	rows = ticker_csv_parse(text, sizeof text - 1, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(rows->len, ==, 4);
	row = g_ptr_array_index(rows, 0);
	g_assert_cmpstr(row->fields[0], ==, "a");          /* no byte-order mark */
	row = g_ptr_array_index(rows, 1);
	g_assert_cmpuint(row->line, ==, 3);
	g_assert_cmpstr(row->fields[1], ==, "two, with comma");
	g_assert_cmpstr(row->fields[2], ==, "three \"quoted\"");
	row = g_ptr_array_index(rows, 2);
	g_assert_cmpstr(row->fields[0], ==, "multi\nline");
	g_assert_cmpstr(ticker_csv_field(row, 7), ==, "");  /* past the end */
	row = g_ptr_array_index(rows, 3);
	g_assert_cmpuint(row->line, ==, 6);
	g_assert_cmpuint(g_strv_length(row->fields), ==, 4);
	g_assert_cmpint(ticker_csv_column(g_ptr_array_index(rows, 0), "B", NULL), ==, 1);
	g_assert_cmpint(ticker_csv_column(g_ptr_array_index(rows, 0), "nope", "c", NULL), ==, 2);

	/* an unterminated quote is a cut-short file */
	g_clear_pointer(&rows, g_ptr_array_unref);
	rows = ticker_csv_parse("a,\"never closed\n", 16, &error);
	g_assert_null(rows);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
	/* not UTF-8 */
	rows = ticker_csv_parse("a,\xff\xfe", 4, &error);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);

	/* amounts as brokers write them */
	g_assert_true(ticker_csv_amount("$1,234.50", &value, &present));
	assert_decimal(&value, "1234.5");
	g_assert_true(present);
	g_assert_true(ticker_csv_amount("(12.00)", &value, NULL));
	assert_decimal(&value, "-12");
	g_assert_true(ticker_csv_amount("-$0.03", &value, NULL));
	assert_decimal(&value, "-0.03");
	g_assert_true(ticker_csv_amount("+3", &value, NULL));
	assert_decimal(&value, "3");
	g_assert_true(ticker_csv_amount("1.2E3", &value, NULL));
	assert_decimal(&value, "1200");
	g_assert_true(ticker_csv_amount("0.471", &value, NULL));
	assert_decimal(&value, "0.471");
	g_assert_true(ticker_csv_amount("--", &value, &present));
	g_assert_false(present);
	g_assert_true(ticker_csv_amount("", &value, &present));
	g_assert_false(present);
	g_assert_true(ticker_csv_amount("n/a", &value, &present));
	g_assert_false(present);
	g_assert_false(ticker_csv_amount("twelve", &value, NULL));

	/* dates */
	g_assert_cmpint(ticker_csv_date("11/27/2026", "%m/%d/%Y"), ==, day("2026-11-27"));
	g_assert_cmpint(ticker_csv_date("27/11/2026", "%d/%m/%Y"), ==, day("2026-11-27"));
	g_assert_cmpint(ticker_csv_date("Dec-02-2026", "%b-%d-%Y"), ==, day("2026-12-02"));
	g_assert_cmpint(ticker_csv_date("2026-11-27", "%Y-%m-%d"), ==, day("2026-11-27"));
	g_assert_cmpint(ticker_csv_date("02/30/2026", "%m/%d/%Y"), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_csv_date("Processing", "%m/%d/%Y"), ==, TICKER_DAY_NONE);
	g_assert_cmpint(ticker_csv_date("11/27/26", "%m/%d/%Y"), ==, day("2026-11-27"));
}

/* ---------------------------------------------------------------------------
 * The lot engine
 * ------------------------------------------------------------------------- */

static void
test_lots_fifo(
	void
){
	g_autoptr(GPtrArray) list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_transaction_unref);
	g_autoptr(TickerLedgerState) state = NULL;
	TickerPosition *position;

	g_ptr_array_add(list, tx("2026-01-01", TICKER_TRANSACTION_KIND_DEPOSIT, NULL, "0", "5000"));
	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_BUY, "KO", "10", "-600"));
	g_ptr_array_add(list, tx("2026-02-02", TICKER_TRANSACTION_KIND_BUY, "KO", "10", "-700"));
	/* sells 15: all of the first lot (600) and half the second (350) */
	g_ptr_array_add(list, tx("2026-03-02", TICKER_TRANSACTION_KIND_SELL, "KO", "-15", "1125"));
	g_ptr_array_add(list, tx("2026-03-10", TICKER_TRANSACTION_KIND_DIVIDEND, "KO", "0", "2.55"));
	/* a same-day round trip: the purchase is replayed before the sale */
	g_ptr_array_add(list, tx("2026-04-01", TICKER_TRANSACTION_KIND_SELL, "PEP", "-5", "800"));
	g_ptr_array_add(list, tx("2026-04-01", TICKER_TRANSACTION_KIND_BUY, "PEP", "5", "-750"));

	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	position = ticker_ledger_state_find(state, "KO");
	assert_decimal(&position->quantity, "5");
	assert_decimal(&position->cost, "350");
	assert_decimal(&position->realized, "175");     /* 1125 - 950 */
	assert_decimal(&position->income, "2.55");
	g_assert_cmpint(position->first_acquired, ==, day("2026-02-02"));
	position = ticker_ledger_state_find(state, "PEP");
	assert_decimal(&position->quantity, "0");
	assert_decimal(&position->realized, "50");
	g_assert_cmpuint(state->issues->len, ==, 0);
	/* cash: 5000 - 600 - 700 + 1125 + 2.55 + 800 - 750 */
	assert_decimal(&state->cash, "4877.55");
	assert_decimal(&state->realized, "225");
	g_clear_pointer(&state, ticker_ledger_state_unref);

	/* as of a day: what was held then */
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, day("2026-02-15"));
	assert_decimal(&ticker_ledger_state_find(state, "KO")->quantity, "20");
	g_assert_null(ticker_ledger_state_find(state, "PEP"));
}

static void
test_lots_average_and_edges(
	void
){
	g_autoptr(GPtrArray) list = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_transaction_unref);
	g_autoptr(TickerLedgerState) state = NULL;
	TickerPosition *position;
	TickerTransaction *t;

	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_BUY, "VTI", "10", "-1000"));
	g_ptr_array_add(list, tx("2026-02-02", TICKER_TRANSACTION_KIND_BUY, "VTI", "10", "-1200"));
	/* average cost 110: selling 5 costs 550 */
	g_ptr_array_add(list, tx("2026-03-02", TICKER_TRANSACTION_KIND_SELL, "VTI", "-5", "600"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_AVERAGE, TICKER_DAY_NONE);
	position = ticker_ledger_state_find(state, "VTI");
	assert_decimal(&position->quantity, "15");
	assert_decimal(&position->cost, "1650");
	assert_decimal(&position->realized, "50");
	g_assert_cmpuint(state->lots->len, ==, 1);
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_set_size(list, 0);

	/* a 2:1 split (10 shares added) and a 1:10 reverse split (removing 18) */
	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_BUY, "ACME", "4", "-400"));
	g_ptr_array_add(list, tx("2026-01-03", TICKER_TRANSACTION_KIND_BUY, "ACME", "6", "-660"));
	g_ptr_array_add(list, tx("2026-02-01", TICKER_TRANSACTION_KIND_SPLIT, "ACME", "10", "0"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	position = ticker_ledger_state_find(state, "ACME");
	assert_decimal(&position->quantity, "20");
	assert_decimal(&position->cost, "1060");
	assert_decimal(&((TickerLot *)g_ptr_array_index(state->lots, 0))->quantity, "8");
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_add(list, tx("2026-03-01", TICKER_TRANSACTION_KIND_SPLIT, "ACME", "-18", "0"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "ACME")->quantity, "2");
	assert_decimal(&ticker_ledger_state_find(state, "ACME")->cost, "1060");
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_set_size(list, 0);

	/* return of capital lowers the basis; beyond it, a gain */
	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_BUY, "MLP", "10", "-100"));
	g_ptr_array_add(list, tx("2026-02-02", TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL, "MLP", "0", "30"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "MLP")->cost, "70");
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_add(list, tx("2026-03-02", TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL, "MLP", "0", "100"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "MLP")->cost, "0");
	assert_decimal(&ticker_ledger_state_find(state, "MLP")->realized, "30");
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_set_size(list, 0);

	/* selling more than is held: what was held goes, and it is reported */
	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_BUY, "X", "5", "-50"));
	g_ptr_array_add(list, tx("2026-01-03", TICKER_TRANSACTION_KIND_SELL, "X", "-8", "96"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "X")->quantity, "0");
	g_assert_cmpuint(state->issues->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(state->issues, 0), "only 5"));
	g_clear_pointer(&state, ticker_ledger_state_unref);
	g_ptr_array_set_size(list, 0);

	/* a transfer in without cash: priced when it has a price, else unknown */
	t = tx("2026-01-02", TICKER_TRANSACTION_KIND_TRANSFER_IN, "Y", "10", "0");
	t->price = dec("12.5");
	g_ptr_array_add(list, t);
	g_ptr_array_add(list, tx("2026-01-02", TICKER_TRANSACTION_KIND_TRANSFER_IN, "Z", "3", "0"));
	g_ptr_array_add(list, tx("2026-01-03", TICKER_TRANSACTION_KIND_SWEEP, NULL, "0", "-99"));
	state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
	assert_decimal(&ticker_ledger_state_find(state, "Y")->cost, "125");
	g_assert_true(ticker_ledger_state_find(state, "Y")->basis_known);
	g_assert_false(ticker_ledger_state_find(state, "Z")->basis_known);
	g_assert_cmpuint(state->issues->len, ==, 1);
	/* sweeps move no cash */
	assert_decimal(&state->cash, "0");
}

/* ---------------------------------------------------------------------------
 * Importers
 * ------------------------------------------------------------------------- */

static TickerTransaction *
find_tx(
	TickerImportBatch     *batch,
	TickerTransactionKind  kind,
	const gchar           *symbol,
	guint                  nth
){
	guint i;

	for (i = 0; i < batch->transactions->len; i++) {
		TickerTransaction *t = g_ptr_array_index(batch->transactions, i);

		if (t->kind == kind && g_strcmp0(t->symbol, symbol) == 0 && nth-- == 0)
			return t;
	}
	return NULL;
}

static void
test_fidelity_history(
	void
){
	g_autoptr(TickerFidelityHistoryImporter) importer = ticker_fidelity_history_importer_new();
	g_autoptr(TickerFidelityPositionsImporter) positions = ticker_fidelity_positions_importer_new();
	g_autoptr(GBytes) data = fixture("fidelity-history.csv");
	g_autoptr(GBytes) old = fixture("fidelity-history-old.csv");
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(GError) error = NULL;
	TickerTransaction *t;
	TickerTransaction *second;
	guint i;
	gboolean unknown_warned;

	g_assert_cmpuint(ticker_importer_sniff(TICKER_IMPORTER(importer), data), >=, 60);
	g_assert_cmpuint(ticker_importer_sniff(TICKER_IMPORTER(positions), data), <, 30);
	batch = ticker_importer_parse(TICKER_IMPORTER(importer), data, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(batch->format, ==, "fidelity-history");
	g_assert_cmpuint(batch->rows, ==, 21);
	g_assert_cmpuint(batch->skipped, ==, 1);          /* processing */
	g_assert_cmpuint(batch->transactions->len, ==, 20);
	g_assert_cmpuint(batch->accounts->len, ==, 2);
	g_assert_cmpstr(((TickerAccount *)g_ptr_array_index(batch->accounts, 0))->number, ==, "X12345678");

	/* a purchase: shares in, cash out, settlement kept */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_BUY, "O", 0);
	g_assert_nonnull(t);
	assert_decimal(&t->quantity, "10");
	assert_decimal(&t->amount, "-573.10");
	g_assert_cmpint(t->settle_day, ==, day("2026-12-03"));
	/* a sale: shares out whatever the file's sign, fees summed */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_SELL, "KO", 0);
	assert_decimal(&t->quantity, "-5");
	assert_decimal(&t->fees, "0.03");
	/* a dividend and its reinvestment, fractional shares */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_REINVEST, "O", 0);
	assert_decimal(&t->quantity, "0.471");
	g_assert_nonnull(find_tx(batch, TICKER_TRANSACTION_KIND_DIVIDEND, "O", 0));
	/* the core fund: its dividend is the cash's, its reinvestment a sweep */
	g_assert_nonnull(find_tx(batch, TICKER_TRANSACTION_KIND_DIVIDEND, NULL, 0));
	g_assert_nonnull(find_tx(batch, TICKER_TRANSACTION_KIND_SWEEP, NULL, 0));
	g_assert_null(find_tx(batch, TICKER_TRANSACTION_KIND_REINVEST, "SPAXX", 0));
	/* two identical dividends on a day stay two, with different fingerprints */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_DIVIDEND, "KO", 0);
	second = find_tx(batch, TICKER_TRANSACTION_KIND_DIVIDEND, "KO", 1);
	g_assert_nonnull(second);
	g_assert_cmpstr(t->fingerprint, !=, second->fingerprint);
	/* tax, a split, a deposit, a transfer in, parentheses */
	assert_decimal(&find_tx(batch, TICKER_TRANSACTION_KIND_TAX, "RY", 0)->amount, "-1.23");
	assert_decimal(&find_tx(batch, TICKER_TRANSACTION_KIND_SPLIT, "ACME", 0)->quantity, "10");
	g_assert_nonnull(find_tx(batch, TICKER_TRANSACTION_KIND_DEPOSIT, NULL, 0));
	assert_decimal(&find_tx(batch, TICKER_TRANSACTION_KIND_TRANSFER_IN, "SCHD", 0)->quantity, "40");
	assert_decimal(&find_tx(batch, TICKER_TRANSACTION_KIND_DIVIDEND, "SCHD", 0)->amount, "-12.50");
	/* the unknown activity: kept as other, with a warning naming its line */
	g_assert_nonnull(find_tx(batch, TICKER_TRANSACTION_KIND_OTHER, NULL, 0));
	unknown_warned = FALSE;
	for (i = 0; i < batch->warnings->len; i++)
		if (strstr(g_ptr_array_index(batch->warnings, i), "SOMETHING NEW") != NULL &&
		    g_str_has_prefix(g_ptr_array_index(batch->warnings, i), "line "))
			unknown_warned = TRUE;
	g_assert_true(unknown_warned);
	g_assert_cmpuint(batch->warnings->len, ==, 3);   /* processing, the written call, the unknown */

	/* options bought: under their OCC symbol, opened, closed, expired */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_BUY, "O260918P00050000", 0);
	g_assert_nonnull(t);
	assert_decimal(&t->quantity, "2");
	assert_decimal(&t->price, "1.25");
	assert_decimal(&t->amount, "-251.30");
	/* newest first: the expiry (nothing back), then the sale */
	t = find_tx(batch, TICKER_TRANSACTION_KIND_SELL, "O260918P00050000", 0);
	g_assert_nonnull(t);
	assert_decimal(&t->quantity, "-1");
	assert_decimal(&t->amount, "0");
	t = find_tx(batch, TICKER_TRANSACTION_KIND_SELL, "O260918P00050000", 1);
	assert_decimal(&t->quantity, "-1");
	assert_decimal(&t->amount, "179.35");
	/* ... replayed: 251.30 for two, one sold for 179.35, one expired worthless */
	{
		g_autoptr(GPtrArray) list = g_ptr_array_new();
		g_autoptr(TickerLedgerState) state = NULL;
		const TickerPosition *put;

		/* the file is newest first: replay it oldest first */
		for (i = batch->transactions->len; i > 0; i--) {
			TickerTransaction *each = g_ptr_array_index(batch->transactions, i - 1);

			if (g_strcmp0(each->symbol, "O260918P00050000") == 0)
				g_ptr_array_add(list, each);
		}
		state = ticker_lots_compute(list, TICKER_COST_METHOD_FIFO, TICKER_DAY_NONE);
		g_assert_cmpuint(state->issues->len, ==, 0);
		put = ticker_ledger_state_find(state, "O260918P00050000");
		if (put != NULL) {
			assert_decimal(&put->quantity, "0");
			assert_decimal(&put->realized, "-71.95");
		}
	}
	/* an option written: its cash, no position, a warning */
	g_assert_null(find_tx(batch, TICKER_TRANSACTION_KIND_SELL, "KO261218C00075000", 0));
	t = find_tx(batch, TICKER_TRANSACTION_KIND_OTHER, NULL, 0);
	g_assert_nonnull(t);
	{
		gboolean written_warned = FALSE;

		for (i = 0; i < batch->warnings->len; i++)
			written_warned |= strstr(g_ptr_array_index(batch->warnings, i),
				"option KO261218C00075000 written: short positions are not tracked") != NULL;
		g_assert_true(written_warned);
	}
	g_clear_pointer(&batch, ticker_import_batch_unref);

	/* parsing twice gives the same fingerprints */
	{
		g_autoptr(TickerImportBatch) again = ticker_importer_parse(TICKER_IMPORTER(importer), data, &error);
		g_autoptr(TickerImportBatch) first = ticker_importer_parse(TICKER_IMPORTER(importer), data, &error);

		for (i = 0; i < first->transactions->len; i++)
			g_assert_cmpstr(((TickerTransaction *)g_ptr_array_index(first->transactions, i))->fingerprint, ==,
				((TickerTransaction *)g_ptr_array_index(again->transactions, i))->fingerprint);
	}

	/* the older single-account layout: "Security Description", no account */
	batch = ticker_importer_parse(TICKER_IMPORTER(importer), old, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(batch->transactions->len, ==, 2);
	g_assert_cmpstr(((TickerAccount *)g_ptr_array_index(batch->accounts, 0))->name, ==, "Fidelity");
	assert_decimal(&find_tx(batch, TICKER_TRANSACTION_KIND_BUY, "VYM", 0)->quantity, "2.5");
	g_clear_pointer(&batch, ticker_import_batch_unref);

	/* not Fidelity, a truncated file */
	{
		g_autoptr(GBytes) other = g_bytes_new_static("Date,Thing\n1,2\n", 15);
		g_autoptr(GBytes) cut = g_bytes_new_static("Run Date,Action,Amount\n\"11/27/2026,oops", 38);

		g_assert_null(ticker_importer_parse(TICKER_IMPORTER(importer), other, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
		g_clear_error(&error);
		g_assert_null(ticker_importer_parse(TICKER_IMPORTER(importer), cut, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
		g_assert_nonnull(strstr(error->message, "cut short"));
		g_clear_error(&error);
	}
}

static void
test_fidelity_positions(
	void
){
	g_autoptr(TickerFidelityPositionsImporter) importer = ticker_fidelity_positions_importer_new();
	g_autoptr(GBytes) data = fixture("fidelity-positions.csv");
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(GError) error = NULL;
	TickerPosition *position;

	g_assert_cmpuint(ticker_importer_sniff(TICKER_IMPORTER(importer), data), >=, 60);
	batch = ticker_importer_parse(TICKER_IMPORTER(importer), data, &error);
	g_assert_no_error(error);
	g_assert_cmpint(batch->snapshot_day, ==, day("2026-12-02"));
	/* the core fund and pending activity are not holdings */
	g_assert_cmpuint(batch->positions->len, ==, 5);
	g_assert_cmpuint(batch->skipped, ==, 3);         /* the core fund, pending, a written call */
	position = g_ptr_array_index(batch->positions, 0);
	g_assert_cmpstr(position->symbol, ==, "O");
	assert_decimal(&position->quantity, "10.471");
	assert_decimal(&position->cost, "599.96");
	/* an option held: its OCC symbol, contracts, cost */
	position = g_ptr_array_index(batch->positions, 3);
	g_assert_cmpstr(position->symbol, ==, "O270115P00050000");
	assert_decimal(&position->quantity, "2");
	assert_decimal(&position->cost, "251.30");
	/* "--" is an unknown cost */
	position = g_ptr_array_index(batch->positions, 4);
	g_assert_cmpstr(position->symbol, ==, "SCHD");
	g_assert_false(position->basis_known);
	g_assert_cmpstr(g_ptr_array_index(batch->position_accounts, 4), ==, "Y87654321");
}

static void
test_mapped_importer(
	void
){
	g_autoptr(GBytes) schwab_file = fixture("schwab.csv");
	g_autofree gchar *path = g_build_filename(TICKER_TEST_SRCDIR, "..", "data", "importers", "schwab.yaml", NULL);
	g_autofree gchar *yaml = NULL;
	g_autoptr(TickerMappedImporter) importer = NULL;
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) all = g_ptr_array_new_with_free_func(g_object_unref);
	TickerTransaction *t;

	g_assert_true(g_file_get_contents(path, &yaml, NULL, NULL));
	importer = ticker_mapped_importer_new_from_data(yaml, "schwab.yaml", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_importer_get_name(TICKER_IMPORTER(importer)), ==, "schwab");
	batch = ticker_importer_parse(TICKER_IMPORTER(importer), schwab_file, &error);
	g_assert_no_error(error);
	/* the preamble before the header and the "Transactions Total" row after */
	g_assert_cmpuint(batch->transactions->len, ==, 3);
	t = g_ptr_array_index(batch->transactions, 1);
	g_assert_cmpint(t->kind, ==, TICKER_TRANSACTION_KIND_BUY);
	assert_decimal(&t->quantity, "10");
	assert_decimal(&t->amount, "-272");
	g_assert_cmpint(((TickerTransaction *)g_ptr_array_index(batch->transactions, 0))->kind, ==,
		TICKER_TRANSACTION_KIND_DIVIDEND);
	g_assert_cmpint(((TickerTransaction *)g_ptr_array_index(batch->transactions, 2))->kind, ==,
		TICKER_TRANSACTION_KIND_OTHER);
	g_assert_cmpuint(batch->warnings->len, ==, 1);

	/* the choice of an importer */
	g_ptr_array_add(all, ticker_fidelity_history_importer_new());
	g_ptr_array_add(all, ticker_fidelity_positions_importer_new());
	g_ptr_array_add(all, g_object_ref(importer));
	g_assert_true(ticker_importer_choose(all, schwab_file, &error) == TICKER_IMPORTER(importer));
	{
		g_autoptr(GBytes) unknown = g_bytes_new_static("x,y\n1,2\n", 8);

		g_assert_null(ticker_importer_choose(all, unknown, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED);
		g_clear_error(&error);
	}

	/* descriptions with mistakes say what is wrong */
	g_clear_object(&importer);
	importer = ticker_mapped_importer_new_from_data("name: x\nheader: Date\ncolumns: { date: Date }\n", "bad.yaml", &error);
	g_assert_null(importer);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_assert_nonnull(strstr(error->message, "amount"));
	g_clear_error(&error);
	importer = ticker_mapped_importer_new_from_data("name: x\nheader: Date\ncolumns: { date: D, action: A, amount: M }\n"
		"actions:\n  - { match: Buy, kind: purchase }\n", "bad.yaml", &error);
	g_assert_null(importer);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
}

/* ---------------------------------------------------------------------------
 * The ledger
 * ------------------------------------------------------------------------- */

static void
test_ledger_import(
	void
){
	g_autoptr(TickerStore) store = ticker_store_new(":memory:", NULL);
	g_autoptr(TickerLedger) ledger = ticker_ledger_new(store);
	g_autoptr(TickerFidelityHistoryImporter) history = ticker_fidelity_history_importer_new();
	g_autoptr(TickerFidelityPositionsImporter) holdings = ticker_fidelity_positions_importer_new();
	g_autoptr(GBytes) data = fixture("fidelity-history.csv");
	g_autoptr(GBytes) report_data = fixture("fidelity-positions.csv");
	g_autoptr(TickerImportBatch) batch = NULL;
	g_autoptr(TickerImportReport) report = NULL;
	g_autoptr(GPtrArray) accounts = NULL;
	g_autoptr(GPtrArray) items = NULL;
	g_autoptr(GPtrArray) income = NULL;
	g_autoptr(TickerLedgerState) state = NULL;
	g_autoptr(TickerAccount) individual = NULL;
	g_autoptr(GError) error = NULL;
	TickerDay reported;
	guint changes = 0;
	guint i;

	batch = ticker_importer_parse(TICKER_IMPORTER(history), data, &error);
	g_assert_no_error(error);

	/* a dry run writes nothing */
	report = ticker_ledger_import(ledger, batch, NULL, "history.csv", TRUE, &error);
	g_assert_no_error(error);
	g_assert_true(report->dry_run);
	g_assert_cmpuint(report->added, ==, 20);
	g_assert_cmpuint(report->accounts_created->len, ==, 2);
	accounts = ticker_ledger_list_accounts(ledger, &error);
	g_assert_cmpuint(accounts->len, ==, 0);
	g_clear_pointer(&accounts, g_ptr_array_unref);
	g_clear_pointer(&report, ticker_import_report_unref);

	/* the import, then the same file again: nothing added */
	report = ticker_ledger_import(ledger, batch, NULL, "history.csv", FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(report->added, ==, 20);
	g_assert_cmpuint(report->duplicates, ==, 0);
	g_assert_cmpint(report->import_id, >, 0);
	g_clear_pointer(&report, ticker_import_report_unref);
	report = ticker_ledger_import(ledger, batch, NULL, "history.csv", FALSE, &error);
	g_assert_cmpuint(report->added, ==, 0);
	g_assert_cmpuint(report->duplicates, ==, 20);
	g_assert_cmpuint(report->accounts_created->len, ==, 0);
	g_clear_pointer(&report, ticker_import_report_unref);
	/* a dry run now sees duplicates */
	report = ticker_ledger_import(ledger, batch, NULL, "history.csv", TRUE, &error);
	g_assert_cmpuint(report->duplicates, ==, 20);
	g_clear_pointer(&report, ticker_import_report_unref);

	accounts = ticker_ledger_list_accounts(ledger, &error);
	g_assert_cmpuint(accounts->len, ==, 2);
	individual = ticker_ledger_find_account(ledger, "5678", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(individual->name, ==, "Individual");
	g_assert_cmpstr(individual->broker, ==, "fidelity");

	/* what the transactions add up to */
	state = ticker_ledger_compute(ledger, individual->id, TICKER_DAY_NONE, &error);
	g_assert_no_error(error);
	assert_decimal(&ticker_ledger_state_find(state, "O")->quantity, "10.471");
	assert_decimal(&ticker_ledger_state_find(state, "KO")->quantity, "15");
	assert_decimal(&ticker_ledger_state_find(state, "ACME")->quantity, "20");
	g_assert_null(ticker_ledger_state_find(state, "SCHD"));     /* the other account's */
	g_clear_pointer(&state, ticker_ledger_state_unref);

	/* income: dividends (core fund's too), not the tax or the deposit */
	income = ticker_ledger_list_income(ledger, 0, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(income->len, ==, 5);
	for (i = 0; i < income->len; i++)
		g_assert_true(ticker_transaction_kind_is_income(((TickerTransaction *)g_ptr_array_index(income, i))->kind));

	/* the broker's holdings agree with the ledger's */
	g_clear_pointer(&batch, ticker_import_batch_unref);
	batch = ticker_importer_parse(TICKER_IMPORTER(holdings), report_data, &error);
	report = ticker_ledger_import(ledger, batch, NULL, "positions.csv", FALSE, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(report->positions, ==, 5);
	items = ticker_ledger_reconcile(ledger, individual->id, &reported, &error);
	g_assert_no_error(error);
	g_assert_cmpint(reported, ==, day("2026-12-02"));
	/* O, KO and ACME agree; the put the broker reports has no trades in this history */
	for (i = 0; i < items->len; i++) {
		TickerReconcileItem *item = g_ptr_array_index(items, i);

		g_assert_true(item->agrees == (g_strcmp0(item->symbol, "O270115P00050000") != 0));
	}
	g_assert_cmpuint(items->len, ==, 4);
	(void)changes;
}

static void
test_ledger_accounts(
	void
){
	g_autoptr(TickerStore) store = ticker_store_new(":memory:", NULL);
	g_autoptr(TickerLedger) ledger = ticker_ledger_new(store);
	g_autoptr(TickerAccount) roth = ticker_account_new("Roth");
	g_autoptr(TickerAccount) again = ticker_account_new("Roth");
	g_autoptr(TickerAccount) found = NULL;
	g_autoptr(TickerTransaction) t = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *redacted = NULL;

	roth->type = TICKER_ACCOUNT_TYPE_ROTH_IRA;
	roth->number = g_strdup("Z99887766");
	g_assert_true(ticker_ledger_add_account(ledger, roth, &error));
	g_assert_cmpint(roth->id, >, 0);
	redacted = ticker_account_redacted_number(roth);
	g_assert_cmpstr(redacted, ==, "****7766");

	/* names are unique */
	g_assert_false(ticker_ledger_add_account(ledger, again, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT);
	g_clear_error(&error);

	/* found by name in any case, number, last digits, id; or not at all */
	found = ticker_ledger_find_account(ledger, "roth", &error);
	g_assert_cmpint(found->type, ==, TICKER_ACCOUNT_TYPE_ROTH_IRA);
	g_clear_pointer(&found, ticker_account_unref);
	found = ticker_ledger_find_account(ledger, "7766", &error);
	g_assert_nonnull(found);
	g_clear_pointer(&found, ticker_account_unref);
	g_assert_null(ticker_ledger_find_account(ledger, "nope", &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* a transaction by hand; then the account deleted with it */
	t = ticker_transaction_new(TICKER_TRANSACTION_KIND_BUY, day("2026-01-02"));
	t->account_id = roth->id;
	ticker_transaction_set_symbol(t, "schd");
	t->quantity = dec("10");
	t->amount = dec("-272");
	g_assert_true(ticker_ledger_add_transaction(ledger, t, &error));
	g_assert_cmpint(t->id, >, 0);
	list = ticker_ledger_list_transactions(ledger, roth->id, "SCHD", TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(list->len, ==, 1);
	g_clear_pointer(&list, g_ptr_array_unref);

	/* a transaction in no account, without a date */
	{
		g_autoptr(TickerTransaction) orphan = ticker_transaction_new(TICKER_TRANSACTION_KIND_DEPOSIT, day("2026-01-02"));

		orphan->account_id = 999;
		g_assert_false(ticker_ledger_add_transaction(ledger, orphan, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
		g_clear_error(&error);
	}

	/* renaming keeps it; deleting takes its transactions */
	g_free(roth->name);
	roth->name = g_strdup("Roth IRA");
	g_assert_true(ticker_ledger_update_account(ledger, roth, &error));
	g_assert_true(ticker_ledger_delete_account(ledger, roth->id, &error));
	list = ticker_ledger_list_transactions(ledger, 0, NULL, TICKER_DAY_NONE, TICKER_DAY_NONE, &error);
	g_assert_cmpuint(list->len, ==, 0);
	g_assert_false(ticker_ledger_delete_transaction(ledger, t->id, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* reconciling without a report says what to do */
	{
		g_autoptr(TickerAccount) bare = ticker_account_new("Bare");

		g_assert_true(ticker_ledger_add_account(ledger, bare, &error));
		g_assert_null(ticker_ledger_reconcile(ledger, bare->id, NULL, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
		g_assert_nonnull(strstr(error->message, "positions export"));
	}
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/ledger/csv", test_csv);
	g_test_add_func("/ledger/lots/fifo", test_lots_fifo);
	g_test_add_func("/ledger/lots/average-and-edges", test_lots_average_and_edges);
	g_test_add_func("/ledger/import/fidelity-history", test_fidelity_history);
	g_test_add_func("/ledger/import/fidelity-positions", test_fidelity_positions);
	g_test_add_func("/ledger/import/mapped", test_mapped_importer);
	g_test_add_func("/ledger/store/import", test_ledger_import);
	g_test_add_func("/ledger/store/accounts", test_ledger_accounts);
	return g_test_run();
}
