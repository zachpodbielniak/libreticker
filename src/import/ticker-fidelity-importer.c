/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-fidelity-importer.c - Fidelity's "Accounts History" and
 * "Portfolio Positions" CSV exports.
 *
 * Both files wrap their table in text: blank lines before the header,
 * and after the last row a few quoted disclaimers ("The data and
 * information in this spreadsheet is provided to you solely for your
 * use...") and "Date downloaded 12/01/2024 10:00 am". The table begins at
 * the row whose first field is "Run Date" (history) or "Account Number"
 * (positions) and ends at the first row that does not start like a row
 * of it.
 *
 * History columns (both the current and the older layout are read, by
 * name): Run Date, Account, Account Number, Action, Symbol, Description
 * (Security Description), Type (Security Type), Quantity, Price ($),
 * Commission ($), Fees ($), Accrued Interest ($), Amount ($), Cash
 * Balance ($), Settlement Date.
 *
 * The Action text says what happened ("YOU BOUGHT REALTY INCOME CORP (O)
 * (Cash)", "DIVIDEND RECEIVED ...", "REINVESTMENT ..."); see action_kinds
 * below for how each is read. The core money market (SPAXX, FDRXX, FZFXX,
 * SPRXX, FCASH, CORE) is cash: buying or selling it is a sweep, its
 * dividends are interest-like income. Option contracts are kept under
 * their OCC symbol ("-KO261218C70" becomes KO261218C00070000): options
 * bought are positions (100 shares a contract), closed by a sale or by
 * expiring; options written (sold to open, bought to close, expiring or
 * assigned short) count for their cash only, with a warning, as short
 * positions are not tracked. Rows still processing and rows that cannot be
 * read are left out with a warning; an Action not recognised is kept as
 * "other" (its cash counts) with a warning: nothing is dropped silently.
 */

#include <string.h>

#include "ticker.h"
#include "ticker-csv-private.h"

/* the core money-market funds: cash, not holdings */
static const gchar * const core_symbols[] = { "SPAXX", "FDRXX", "FZFXX", "SPRXX", "FCASH", "CORE", "FZDXX", NULL };

static gboolean
is_core(
	const gchar *symbol
){
	g_autofree gchar *plain = NULL;

	if (symbol == NULL)
		return FALSE;
	plain = g_strdup(symbol);
	g_strdelimit(plain, "*", ' ');
	g_strstrip(plain);
	return g_strv_contains(core_symbols, plain);
}

/* an option contract symbol: " -AAPL250117C150" or "AAPL250117C150" */
static gboolean
is_option(
	const gchar *symbol
){
	const gchar *p;
	guint digits;

	if (symbol == NULL || *symbol == '\0')
		return FALSE;
	if (symbol[0] == '-')
		return TRUE;
	for (p = symbol; *p != '\0' && g_ascii_isalpha(*p); p++)
		;
	for (digits = 0; *p != '\0' && g_ascii_isdigit(*p); p++)
		digits++;
	return digits == 6 && (*p == 'C' || *p == 'P') && g_ascii_isdigit(p[1]);
}

/* the account's number from "Individual X12345678" when there is no column */
static gchar *
number_in(
	const gchar *text
){
	g_auto(GStrv) words = g_strsplit_set(text != NULL ? text : "", " -", -1);
	guint i;

	for (i = 0; words[i] != NULL; i++) {
		const gchar *word = words[i];
		guint digits = 0;
		const gchar *p;

		for (p = word; *p != '\0'; p++)
			if (g_ascii_isdigit(*p))
				digits++;
		if (digits >= 6 && strlen(word) <= 12)
			return g_strdup(word);
	}
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Actions
 * ------------------------------------------------------------------------- */

/* the first matching pattern decides; order matters ("REINVESTMENT"
 * before "DIVIDEND", "CAP GAIN" before "DIVIDEND") */
static const struct {
	const gchar           *pattern;
	TickerTransactionKind  kind;
} action_kinds[] = {
	{ "REINVESTMENT", TICKER_TRANSACTION_KIND_REINVEST },
	{ "YOU BOUGHT", TICKER_TRANSACTION_KIND_BUY },
	{ "BOUGHT", TICKER_TRANSACTION_KIND_BUY },
	{ "YOU SOLD", TICKER_TRANSACTION_KIND_SELL },
	{ "SOLD", TICKER_TRANSACTION_KIND_SELL },
	{ "SHORT-TERM CAP GAIN", TICKER_TRANSACTION_KIND_CAPITAL_GAIN },
	{ "LONG-TERM CAP GAIN", TICKER_TRANSACTION_KIND_CAPITAL_GAIN },
	{ "CAP GAIN", TICKER_TRANSACTION_KIND_CAPITAL_GAIN },
	{ "RETURN OF CAPITAL", TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL },
	{ "MARGIN INTEREST", TICKER_TRANSACTION_KIND_FEE },
	{ "DIVIDEND RECEIVED", TICKER_TRANSACTION_KIND_DIVIDEND },
	{ "DIVIDEND", TICKER_TRANSACTION_KIND_DIVIDEND },
	{ "INTEREST EARNED", TICKER_TRANSACTION_KIND_INTEREST },
	{ "INTEREST", TICKER_TRANSACTION_KIND_INTEREST },
	{ "FOREIGN TAX", TICKER_TRANSACTION_KIND_TAX },
	{ "TAX WITHHELD", TICKER_TRANSACTION_KIND_TAX },
	{ "FED TAX", TICKER_TRANSACTION_KIND_TAX },
	{ "STATE TAX", TICKER_TRANSACTION_KIND_TAX },
	{ "ADR FEE", TICKER_TRANSACTION_KIND_FEE },
	{ "FEE CHARGED", TICKER_TRANSACTION_KIND_FEE },
	{ "STOCK SPLIT", TICKER_TRANSACTION_KIND_SPLIT },
	{ "FORWARD SPLIT", TICKER_TRANSACTION_KIND_SPLIT },
	{ "REVERSE SPLIT", TICKER_TRANSACTION_KIND_SPLIT },
	{ "SPLIT", TICKER_TRANSACTION_KIND_SPLIT },
	{ "ELECTRONIC FUNDS TRANSFER RECEIVED", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "ELECTRONIC FUNDS TRANSFER PAID", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "DIRECT DEPOSIT", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "DIRECT DEBIT", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "CONTRIBUTION", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "CASH CONTRIBUTION", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "CHECK RECEIVED", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "WIRE TRANSFER FROM", TICKER_TRANSACTION_KIND_DEPOSIT },
	{ "WIRE TRANSFER TO", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "EXPIRED", TICKER_TRANSACTION_KIND_SELL },
	{ "PARTIAL DISTRIBUTION", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "NORMAL DISTRIBUTION", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "WITHDRAWAL", TICKER_TRANSACTION_KIND_WITHDRAWAL },
	{ "TRANSFERRED FROM", TICKER_TRANSACTION_KIND_TRANSFER_IN },
	{ "TRANSFERRED TO", TICKER_TRANSACTION_KIND_TRANSFER_OUT },
	{ "TRANSFER OF ASSETS", TICKER_TRANSACTION_KIND_TRANSFER_IN },
	{ "JOURNALED", TICKER_TRANSACTION_KIND_TRANSFER_IN },
	{ "REDEMPTION FROM CORE", TICKER_TRANSACTION_KIND_SWEEP },
	{ "PURCHASE INTO CORE", TICKER_TRANSACTION_KIND_SWEEP },
	{ "REDEMPTION PAYOUT", TICKER_TRANSACTION_KIND_SELL },
	{ "IN LIEU OF FRX SHARE", TICKER_TRANSACTION_KIND_SELL }
};

static gboolean
kind_of_action(
	const gchar           *action,
	TickerTransactionKind *kind
){
	g_autofree gchar *upper = g_ascii_strup(action, -1);
	guint i;

	for (i = 0; i < G_N_ELEMENTS(action_kinds); i++) {
		if (strstr(upper, action_kinds[i].pattern) != NULL) {
			*kind = action_kinds[i].kind;
			return TRUE;
		}
	}
	return FALSE;
}

/* the table's rows: from the header whose first field is @first on */
static gint
find_header(
	GPtrArray   *rows,
	const gchar *first
){
	guint i;

	for (i = 0; i < rows->len; i++)
		if (g_ascii_strcasecmp(ticker_csv_field(g_ptr_array_index(rows, i), 0), first) == 0)
			return (gint)i;
	return -1;
}

/* how sure we are a file is Fidelity's: its header, its words */
static guint
sniff_for(
	GBytes      *data,
	const gchar *header,
	const gchar *also
){
	gsize length;
	const gchar *text = g_bytes_get_data(data, &length);
	g_autofree gchar *head = g_strndup(text, MIN(length, 4096));
	guint score = 0;

	if (strstr(head, header) != NULL)
		score += 60;
	if (also != NULL && strstr(head, also) != NULL)
		score += 30;
	if (length > 0 && g_strstr_len(text, (gssize)length, "Fidelity") != NULL)
		score += 10;
	return score;
}

/* ---------------------------------------------------------------------------
 * Accounts History
 * ------------------------------------------------------------------------- */

struct _TickerFidelityHistoryImporter
{
	GObject parent_instance;
};

static void ticker_fidelity_history_importer_iface_init(TickerImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerFidelityHistoryImporter, ticker_fidelity_history_importer, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_IMPORTER, ticker_fidelity_history_importer_iface_init))

static const gchar *
history_get_name(
	TickerImporter *self
){
	(void)self;
	return "fidelity-history";
}

static const gchar *
history_get_label(
	TickerImporter *self
){
	(void)self;
	return "Fidelity Accounts History";
}

static guint
history_sniff(
	TickerImporter *self,
	GBytes         *data
){
	(void)self;
	return sniff_for(data, "Run Date", "Action");
}

typedef struct
{
	gint run_date;
	gint account;
	gint account_number;
	gint action;
	gint symbol;
	gint description;
	gint quantity;
	gint price;
	gint commission;
	gint fees;
	gint amount;
	gint settlement;
} HistoryColumns;

static TickerImportBatch *
history_parse(
	TickerImporter  *self,
	GBytes          *data,
	GError         **error
){
	g_autoptr(GPtrArray) rows = NULL;
	g_autoptr(GHashTable) seen = NULL;
	TickerImportBatch *batch;
	TickerCsvRow *header;
	HistoryColumns c;
	gconstpointer text;
	gsize length;
	gint start;
	guint i;

	(void)self;
	text = g_bytes_get_data(data, &length);
	rows = ticker_csv_parse(text, length, error);
	if (rows == NULL)
		return NULL;
	start = find_header(rows, "Run Date");
	if (start < 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"this is not a Fidelity Accounts History export: no \"Run Date\" header");
		return NULL;
	}
	header = g_ptr_array_index(rows, start);
	c.run_date = 0;
	c.account = ticker_csv_column(header, "Account", NULL);
	c.account_number = ticker_csv_column(header, "Account Number", NULL);
	c.action = ticker_csv_column(header, "Action", NULL);
	c.symbol = ticker_csv_column(header, "Symbol", NULL);
	c.description = ticker_csv_column(header, "Description", "Security Description", NULL);
	c.quantity = ticker_csv_column(header, "Quantity", NULL);
	c.price = ticker_csv_column(header, "Price", NULL);
	c.commission = ticker_csv_column(header, "Commission", NULL);
	c.fees = ticker_csv_column(header, "Fees", NULL);
	c.amount = ticker_csv_column(header, "Amount", NULL);
	c.settlement = ticker_csv_column(header, "Settlement Date", NULL);
	if (c.action < 0 || c.amount < 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"the Fidelity export has no Action or Amount column");
		return NULL;
	}

	batch = ticker_import_batch_new("fidelity-history");
	seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (i = (guint)start + 1; i < rows->len; i++) {
		TickerCsvRow *row = g_ptr_array_index(rows, i);
		const gchar *action = ticker_csv_field(row, c.action);
		const gchar *symbol = ticker_csv_field(row, c.symbol);
		const gchar *settle_text = ticker_csv_field(row, c.settlement);
		g_autofree gchar *occ = NULL;
		gboolean written = FALSE;
		g_autofree gchar *number = NULL;
		g_autofree gchar *account_name = NULL;
		g_autofree gchar *identity = NULL;
		TickerTransaction *t;
		TickerTransactionKind kind;
		TickerDecimal quantity;
		TickerDecimal price;
		TickerDecimal amount;
		TickerDecimal commission;
		TickerDecimal fees;
		TickerDay day;
		TickerDay settle;
		gboolean has_quantity;
		gboolean known;
		guint occurrence;

		day = ticker_csv_date(ticker_csv_field(row, c.run_date), "%m/%d/%Y");
		/* the end of the table: the disclaimers and "Date downloaded" */
		if (day == TICKER_DAY_NONE) {
			if (g_ascii_strcasecmp(ticker_csv_field(row, 0), "Processing") == 0 ||
			    g_ascii_strcasecmp(ticker_csv_field(row, 0), "Pending") == 0) {
				batch->rows++;
				batch->skipped++;
				ticker_import_batch_warn(batch, row->line, "still processing: left out (import again once it settles)");
				continue;
			}
			break;
		}
		batch->rows++;

		/* the account: its number, else the name's number, else the name */
		account_name = g_strdup(ticker_csv_field(row, c.account));
		number = c.account_number >= 0 && *ticker_csv_field(row, c.account_number) != '\0' ?
			g_strdup(ticker_csv_field(row, c.account_number)) : number_in(account_name);
		g_strdelimit(number != NULL ? number : account_name, "\"", ' ');
		if (number != NULL)
			g_strstrip(number);
		{
			TickerAccount *account = ticker_account_new(*account_name != '\0' ? account_name :
				(number != NULL ? number : "Fidelity"));

			account->broker = g_strdup("fidelity");
			account->number = g_strdup(number);
			ticker_import_batch_add_account(batch, account);
		}

		/* still processing, option contracts: not yet */
		if (*settle_text != '\0' && ticker_csv_date(settle_text, "%m/%d/%Y") == TICKER_DAY_NONE) {
			batch->skipped++;
			ticker_import_batch_warn(batch, row->line, "still processing (%s): left out until it settles", settle_text);
			continue;
		}
		/* an option contract: its OCC symbol */
		if (is_option(symbol)) {
			g_autoptr(GError) unreadable = NULL;

			occ = ticker_option_normalize_symbol(symbol, &unreadable);
			if (occ == NULL) {
				batch->skipped++;
				ticker_import_batch_warn(batch, row->line, "option contract %s: %s; left out", symbol,
					unreadable->message);
				continue;
			}
			symbol = occ;
		}

		if (!ticker_csv_amount(ticker_csv_field(row, c.quantity), &quantity, &has_quantity) ||
		    !ticker_csv_amount(ticker_csv_field(row, c.price), &price, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c.amount), &amount, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c.commission), &commission, NULL) ||
		    !ticker_csv_amount(ticker_csv_field(row, c.fees), &fees, NULL)) {
			batch->skipped++;
			ticker_import_batch_warn(batch, row->line, "an amount cannot be read: left out");
			continue;
		}
		settle = ticker_csv_date(settle_text, "%m/%d/%Y");

		/* what happened */
		known = kind_of_action(action, &kind);
		if (!known) {
			kind = TICKER_TRANSACTION_KIND_OTHER;
			ticker_import_batch_warn(batch, row->line, "\"%s\" is not an activity libreticker knows: kept as "
				"\"other\" (its cash counts, not its shares)", action);
		}
		/* transfers and journals go by their sign */
		if (kind == TICKER_TRANSACTION_KIND_TRANSFER_IN &&
		    (ticker_decimal_sign(&quantity) < 0 || (!has_quantity && ticker_decimal_sign(&amount) < 0)))
			kind = TICKER_TRANSACTION_KIND_TRANSFER_OUT;
		/* options written: opened by a sale, closed by a purchase, or
		 * expiring or assigned while short (contracts coming back in) */
		if (occ != NULL) {
			gboolean opening_sale = strstr(action, "SOLD OPENING") != NULL;
			gboolean closing_buy = strstr(action, "BOUGHT CLOSING") != NULL;
			gboolean short_end = (strstr(action, "EXPIRED") != NULL || strstr(action, "ASSIGNED") != NULL) &&
				ticker_decimal_sign(&quantity) > 0;

			if (opening_sale || closing_buy || short_end || strstr(action, "ASSIGNED") != NULL) {
				written = TRUE;
				kind = TICKER_TRANSACTION_KIND_OTHER;
				ticker_import_batch_warn(batch, row->line, "option %s written: short positions are not tracked; "
					"its cash counts", symbol);
			}
		}
		/* the core money market is cash */
		if (is_core(symbol) && (kind == TICKER_TRANSACTION_KIND_BUY || kind == TICKER_TRANSACTION_KIND_SELL ||
		                        kind == TICKER_TRANSACTION_KIND_REINVEST))
			kind = TICKER_TRANSACTION_KIND_SWEEP;

		t = ticker_transaction_new(kind, day);
		t->settle_day = settle;
		/* the core fund's dividends are the cash's income: no holding */
		ticker_transaction_set_symbol(t, *symbol != '\0' && !is_core(symbol) && !written ? symbol : NULL);
		/* shares in or out, whatever sign the file used for them */
		if (kind == TICKER_TRANSACTION_KIND_BUY || kind == TICKER_TRANSACTION_KIND_REINVEST ||
		    kind == TICKER_TRANSACTION_KIND_TRANSFER_IN)
			ticker_decimal_abs(&quantity, &t->quantity, NULL);
		else if (kind == TICKER_TRANSACTION_KIND_SELL || kind == TICKER_TRANSACTION_KIND_TRANSFER_OUT) {
			ticker_decimal_abs(&quantity, &t->quantity, NULL);
			ticker_decimal_neg(&t->quantity, &t->quantity, NULL);
		} else if (kind == TICKER_TRANSACTION_KIND_SPLIT || kind == TICKER_TRANSACTION_KIND_ADJUSTMENT)
			t->quantity = quantity;
		ticker_decimal_abs(&price, &t->price, NULL);
		t->amount = amount;
		ticker_decimal_add(&commission, &fees, &t->fees, NULL);
		ticker_decimal_abs(&t->fees, &t->fees, NULL);
		ticker_transaction_set_description(t, *action != '\0' ? action : ticker_csv_field(row, c.description));
		if (kind == TICKER_TRANSACTION_KIND_SELL && ticker_decimal_is_zero(&t->quantity))
			ticker_import_batch_warn(batch, row->line, "a sale without a quantity: its shares are not removed");

		/* the identity: the row's own fields, and how many equal rows came before */
		{
			const gchar *fields[] = { number != NULL ? number : account_name, ticker_csv_field(row, c.run_date),
				action, symbol, ticker_csv_field(row, c.quantity), ticker_csv_field(row, c.price),
				ticker_csv_field(row, c.amount), settle_text, NULL };
			g_autofree gchar *key = g_strjoinv("\x1f", (gchar **)fields);

			occurrence = GPOINTER_TO_UINT(g_hash_table_lookup(seen, key));
			g_hash_table_replace(seen, g_strdup(key), GUINT_TO_POINTER(occurrence + 1));
			t->fingerprint = ticker_import_fingerprint(fields, occurrence);
		}
		ticker_import_batch_add_transaction(batch, t, number != NULL ? number : account_name);
	}
	if (batch->rows == 0)
		ticker_import_batch_warn(batch, 0, "the export holds no activity");
	return batch;
}

static void
ticker_fidelity_history_importer_iface_init(
	TickerImporterInterface *iface
){
	iface->get_name = history_get_name;
	iface->get_label = history_get_label;
	iface->sniff = history_sniff;
	iface->parse = history_parse;
}

static void
ticker_fidelity_history_importer_class_init(
	TickerFidelityHistoryImporterClass *klass
){
	(void)klass;
}

static void
ticker_fidelity_history_importer_init(
	TickerFidelityHistoryImporter *self
){
	(void)self;
}

/**
 * ticker_fidelity_history_importer_new:
 *
 * Returns: (transfer full): an importer for Fidelity's Accounts History
 */
TickerFidelityHistoryImporter *
ticker_fidelity_history_importer_new(
	void
){
	return g_object_new(TICKER_TYPE_FIDELITY_HISTORY_IMPORTER, NULL);
}

/* ---------------------------------------------------------------------------
 * Portfolio Positions
 * ------------------------------------------------------------------------- */

struct _TickerFidelityPositionsImporter
{
	GObject parent_instance;
};

static void ticker_fidelity_positions_importer_iface_init(TickerImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerFidelityPositionsImporter, ticker_fidelity_positions_importer, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_IMPORTER, ticker_fidelity_positions_importer_iface_init))

static const gchar *
positions_get_name(
	TickerImporter *self
){
	(void)self;
	return "fidelity-positions";
}

static const gchar *
positions_get_label(
	TickerImporter *self
){
	(void)self;
	return "Fidelity Portfolio Positions";
}

static guint
positions_sniff(
	TickerImporter *self,
	GBytes         *data
){
	(void)self;
	return sniff_for(data, "Account Number,Account Name", "Cost Basis");
}

/* "Date downloaded Dec-01-2024 10:00 a.m ET" (or 12/01/2024) */
static TickerDay
downloaded_day(
	GPtrArray *rows
){
	guint i;

	for (i = 0; i < rows->len; i++) {
		const gchar *field = ticker_csv_field(g_ptr_array_index(rows, i), 0);
		const gchar *date;
		g_auto(GStrv) words = NULL;
		TickerDay day;

		if (g_ascii_strncasecmp(field, "Date downloaded", 15) != 0)
			continue;
		date = field + 15;
		while (*date == ' ' || *date == ':')
			date++;
		words = g_strsplit(date, " ", 2);
		day = ticker_csv_date(words[0], "%b-%d-%Y");
		if (day == TICKER_DAY_NONE)
			day = ticker_csv_date(words[0], "%m/%d/%Y");
		return day;
	}
	return TICKER_DAY_NONE;
}

static TickerImportBatch *
positions_parse(
	TickerImporter  *self,
	GBytes          *data,
	GError         **error
){
	g_autoptr(GPtrArray) rows = NULL;
	TickerImportBatch *batch;
	TickerCsvRow *header;
	gconstpointer text;
	gsize length;
	gint start;
	gint number_column;
	gint name_column;
	gint symbol_column;
	gint quantity_column;
	gint cost_column;
	guint i;

	(void)self;
	text = g_bytes_get_data(data, &length);
	rows = ticker_csv_parse(text, length, error);
	if (rows == NULL)
		return NULL;
	start = find_header(rows, "Account Number");
	if (start < 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE,
			"this is not a Fidelity Portfolio Positions export: no \"Account Number\" header");
		return NULL;
	}
	header = g_ptr_array_index(rows, start);
	number_column = 0;
	name_column = ticker_csv_column(header, "Account Name", NULL);
	symbol_column = ticker_csv_column(header, "Symbol", NULL);
	quantity_column = ticker_csv_column(header, "Quantity", NULL);
	cost_column = ticker_csv_column(header, "Cost Basis Total", "Cost Basis", NULL);
	if (symbol_column < 0 || quantity_column < 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_PARSE, "the positions export has no Symbol or Quantity column");
		return NULL;
	}

	batch = ticker_import_batch_new("fidelity-positions");
	batch->snapshot_day = downloaded_day(rows);
	if (batch->snapshot_day == TICKER_DAY_NONE) {
		batch->snapshot_day = ticker_day_today();
		ticker_import_batch_warn(batch, 0, "no \"Date downloaded\" line: the holdings are taken as of today");
	}
	for (i = (guint)start + 1; i < rows->len; i++) {
		TickerCsvRow *row = g_ptr_array_index(rows, i);
		const gchar *number = ticker_csv_field(row, number_column);
		const gchar *symbol = ticker_csv_field(row, symbol_column);
		g_autofree gchar *occ = NULL;
		TickerPosition *position;
		TickerDecimal quantity;
		TickerDecimal cost;
		gboolean has_quantity;
		gboolean has_cost;

		/* the end of the table: the disclaimers */
		if (*number == '\0' || strchr(number, ' ') != NULL || g_strv_length(row->fields) < 4)
			break;
		batch->rows++;
		{
			TickerAccount *account = ticker_account_new(*ticker_csv_field(row, name_column) != '\0' ?
				ticker_csv_field(row, name_column) : number);

			account->broker = g_strdup("fidelity");
			account->number = g_strdup(number);
			ticker_import_batch_add_account(batch, account);
		}
		if (g_ascii_strcasecmp(symbol, "Pending Activity") == 0 || *symbol == '\0') {
			batch->skipped++;
			continue;
		}
		/* an option contract: its OCC symbol */
		if (is_option(symbol)) {
			g_autoptr(GError) unreadable = NULL;

			occ = ticker_option_normalize_symbol(symbol, &unreadable);
			if (occ == NULL) {
				batch->skipped++;
				ticker_import_batch_warn(batch, row->line, "option contract %s: %s; left out", symbol,
					unreadable->message);
				continue;
			}
			symbol = occ;
		}
		if (is_core(symbol)) {
			/* the core fund is the account's cash */
			batch->skipped++;
			continue;
		}
		if (!ticker_csv_amount(ticker_csv_field(row, quantity_column), &quantity, &has_quantity) || !has_quantity ||
		    !ticker_csv_amount(ticker_csv_field(row, cost_column), &cost, &has_cost)) {
			batch->skipped++;
			ticker_import_batch_warn(batch, row->line, "%s: the quantity or cost cannot be read: left out", symbol);
			continue;
		}
		if (occ != NULL && ticker_decimal_sign(&quantity) < 0) {
			batch->skipped++;
			ticker_import_batch_warn(batch, row->line, "option %s written: short positions are not tracked; left out",
				symbol);
			continue;
		}
		position = g_new0(TickerPosition, 1);
		g_atomic_ref_count_init(&position->ref_count);
		position->symbol = ticker_symbol_normalize(symbol);
		position->quantity = quantity;
		position->cost = cost;
		position->basis_known = has_cost;
		position->first_acquired = TICKER_DAY_NONE;
		ticker_import_batch_add_position(batch, position, number);
	}
	return batch;
}

static void
ticker_fidelity_positions_importer_iface_init(
	TickerImporterInterface *iface
){
	iface->get_name = positions_get_name;
	iface->get_label = positions_get_label;
	iface->sniff = positions_sniff;
	iface->parse = positions_parse;
}

static void
ticker_fidelity_positions_importer_class_init(
	TickerFidelityPositionsImporterClass *klass
){
	(void)klass;
}

static void
ticker_fidelity_positions_importer_init(
	TickerFidelityPositionsImporter *self
){
	(void)self;
}

/**
 * ticker_fidelity_positions_importer_new:
 *
 * Returns: (transfer full): an importer for Fidelity's Portfolio Positions
 */
TickerFidelityPositionsImporter *
ticker_fidelity_positions_importer_new(
	void
){
	return g_object_new(TICKER_TYPE_FIDELITY_POSITIONS_IMPORTER, NULL);
}
