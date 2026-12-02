/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger-types.h - accounts, transactions, lots and positions.
 *
 * A transaction records one event in an account with its cash effect
 * (@amount: negative when cash leaves the account, as a buy) and its
 * share effect (@quantity: negative when shares leave, as a sale). Every
 * position, lot, cost basis, realized gain, cash balance and received
 * dividend is computed from the transactions; nothing else is stored.
 */

#ifndef TICKER_LEDGER_TYPES_H
#define TICKER_LEDGER_TYPES_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../value/ticker-day.h"
#include "../value/ticker-decimal.h"

G_BEGIN_DECLS

/**
 * TickerAccountType:
 * @TICKER_ACCOUNT_TYPE_TAXABLE: an ordinary (individual or joint) brokerage account
 * @TICKER_ACCOUNT_TYPE_TRADITIONAL_IRA: a traditional or rollover IRA
 * @TICKER_ACCOUNT_TYPE_ROTH_IRA: a Roth IRA
 * @TICKER_ACCOUNT_TYPE_401K: a 401(k), 403(b) or similar employer plan
 * @TICKER_ACCOUNT_TYPE_HSA: a health savings account
 * @TICKER_ACCOUNT_TYPE_OTHER: anything else
 *
 * The tax treatment of an account.
 */
typedef enum
{
	TICKER_ACCOUNT_TYPE_TAXABLE = 0,
	TICKER_ACCOUNT_TYPE_TRADITIONAL_IRA,
	TICKER_ACCOUNT_TYPE_ROTH_IRA,
	TICKER_ACCOUNT_TYPE_401K,
	TICKER_ACCOUNT_TYPE_HSA,
	TICKER_ACCOUNT_TYPE_OTHER
} TickerAccountType;

GType
ticker_account_type_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ACCOUNT_TYPE (ticker_account_type_get_type())

/**
 * TickerCostMethod:
 * @TICKER_COST_METHOD_FIFO: the oldest shares are sold first
 * @TICKER_COST_METHOD_AVERAGE: every share costs the average (mutual funds)
 *
 * How sold shares are matched to what they cost.
 */
typedef enum
{
	TICKER_COST_METHOD_FIFO = 0,
	TICKER_COST_METHOD_AVERAGE
} TickerCostMethod;

GType
ticker_cost_method_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_COST_METHOD (ticker_cost_method_get_type())

/**
 * TickerTransactionKind:
 * @TICKER_TRANSACTION_KIND_BUY: shares bought (quantity > 0, amount < 0)
 * @TICKER_TRANSACTION_KIND_SELL: shares sold (quantity < 0, amount > 0)
 * @TICKER_TRANSACTION_KIND_DIVIDEND: a cash dividend received
 * @TICKER_TRANSACTION_KIND_REINVEST: a dividend used to buy shares
 *   (quantity > 0, amount < 0; the dividend itself is its own record)
 * @TICKER_TRANSACTION_KIND_INTEREST: interest received
 * @TICKER_TRANSACTION_KIND_CAPITAL_GAIN: a capital gain distribution
 * @TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL: a return of capital: lowers the basis
 * @TICKER_TRANSACTION_KIND_FEE: a fee charged
 * @TICKER_TRANSACTION_KIND_TAX: tax withheld (foreign tax on a dividend)
 * @TICKER_TRANSACTION_KIND_DEPOSIT: cash paid in
 * @TICKER_TRANSACTION_KIND_WITHDRAWAL: cash taken out
 * @TICKER_TRANSACTION_KIND_SPLIT: shares added (or removed) by a split
 * @TICKER_TRANSACTION_KIND_TRANSFER_IN: shares or cash moved in from elsewhere
 * @TICKER_TRANSACTION_KIND_TRANSFER_OUT: shares or cash moved out
 * @TICKER_TRANSACTION_KIND_SWEEP: cash moving to or from the core money
 *   market; neither cash nor positions change
 * @TICKER_TRANSACTION_KIND_ADJUSTMENT: a correction
 * @TICKER_TRANSACTION_KIND_OTHER: an activity the importer did not
 *   recognise; its cash effect counts, its shares do not
 *
 * What a transaction is.
 */
typedef enum
{
	TICKER_TRANSACTION_KIND_BUY = 0,
	TICKER_TRANSACTION_KIND_SELL,
	TICKER_TRANSACTION_KIND_DIVIDEND,
	TICKER_TRANSACTION_KIND_REINVEST,
	TICKER_TRANSACTION_KIND_INTEREST,
	TICKER_TRANSACTION_KIND_CAPITAL_GAIN,
	TICKER_TRANSACTION_KIND_RETURN_OF_CAPITAL,
	TICKER_TRANSACTION_KIND_FEE,
	TICKER_TRANSACTION_KIND_TAX,
	TICKER_TRANSACTION_KIND_DEPOSIT,
	TICKER_TRANSACTION_KIND_WITHDRAWAL,
	TICKER_TRANSACTION_KIND_SPLIT,
	TICKER_TRANSACTION_KIND_TRANSFER_IN,
	TICKER_TRANSACTION_KIND_TRANSFER_OUT,
	TICKER_TRANSACTION_KIND_SWEEP,
	TICKER_TRANSACTION_KIND_ADJUSTMENT,
	TICKER_TRANSACTION_KIND_OTHER
} TickerTransactionKind;

GType
ticker_transaction_kind_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_TRANSACTION_KIND (ticker_transaction_kind_get_type())

gboolean
ticker_transaction_kind_is_income(
	TickerTransactionKind kind
);

/**
 * TickerAccount:
 * @id: the stored id (0 before it is stored)
 * @name: a unique name ("Fidelity Roth")
 * @broker: who keeps it ("fidelity"), or %NULL
 * @number: the broker's account number, or %NULL
 * @type: its tax treatment
 * @currency: its currency
 * @cost_method: how its sales are matched to lots
 * @opened: when it was opened, or %TICKER_DAY_NONE
 * @closed: when it was closed, or %TICKER_DAY_NONE
 * @notes: free text, or %NULL
 *
 * A brokerage (or bank, or plan) account.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64            id;
	gchar            *name;
	gchar            *broker;
	gchar            *number;
	TickerAccountType type;
	gchar             currency[4];
	TickerCostMethod  cost_method;
	TickerDay         opened;
	TickerDay         closed;
	gchar            *notes;
} TickerAccount;

GType
ticker_account_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_ACCOUNT (ticker_account_get_type())

TickerAccount *
ticker_account_new(
	const gchar *name
);

TickerAccount *
ticker_account_ref(
	TickerAccount *self
);

void
ticker_account_unref(
	TickerAccount *self
);

gchar *
ticker_account_redacted_number(
	const TickerAccount *self
);

/**
 * TickerTransaction:
 * @id: the stored id (0 before it is stored)
 * @account_id: the account's id
 * @day: when it happened (the trade or run date)
 * @settle_day: when it settled, or %TICKER_DAY_NONE
 * @kind: what it is
 * @symbol: the security, or %NULL for cash
 * @quantity: shares in (> 0) or out (< 0)
 * @price: price per share, or zero
 * @amount: the cash effect: in (> 0) or out (< 0), fees included
 * @fees: fees and commissions (already part of @amount)
 * @currency: the currency
 * @description: the broker's own text
 * @fingerprint: identifies the transaction in its account, so importing
 *   the same file twice adds nothing
 * @import_id: the import that brought it, or 0
 *
 * One event in an account.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64                id;
	gint64                account_id;
	TickerDay             day;
	TickerDay             settle_day;
	TickerTransactionKind kind;
	gchar                *symbol;
	TickerDecimal         quantity;
	TickerDecimal         price;
	TickerDecimal         amount;
	TickerDecimal         fees;
	gchar                 currency[4];
	gchar                *description;
	gchar                *fingerprint;
	gint64                import_id;
} TickerTransaction;

GType
ticker_transaction_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_TRANSACTION (ticker_transaction_get_type())

TickerTransaction *
ticker_transaction_new(
	TickerTransactionKind  kind,
	TickerDay              day
);

TickerTransaction *
ticker_transaction_ref(
	TickerTransaction *self
);

void
ticker_transaction_unref(
	TickerTransaction *self
);

TickerTransaction *
ticker_transaction_dup(
	const TickerTransaction *self
);

void
ticker_transaction_set_symbol(
	TickerTransaction *self,
	const gchar       *symbol
);

void
ticker_transaction_set_description(
	TickerTransaction *self,
	const gchar       *description
);

gint
ticker_transaction_compare(
	const TickerTransaction *a,
	const TickerTransaction *b
);

/**
 * TickerLot:
 * @account_id: the account
 * @symbol: the security
 * @acquired: when the shares were acquired
 * @quantity: the shares still held
 * @cost: what those shares cost, fees included
 * @basis_known: %FALSE when the shares came in without a cost (a transfer
 *   the broker did not price): @cost is then zero
 *
 * Shares acquired together and still held.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64        account_id;
	gchar        *symbol;
	TickerDay     acquired;
	TickerDecimal quantity;
	TickerDecimal cost;
	gboolean      basis_known;
} TickerLot;

GType
ticker_lot_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_LOT (ticker_lot_get_type())

TickerLot *
ticker_lot_ref(
	TickerLot *self
);

void
ticker_lot_unref(
	TickerLot *self
);

/**
 * TickerPosition:
 * @account_id: the account, or 0 for a position across accounts
 * @symbol: the security
 * @quantity: shares held
 * @cost: their total cost basis
 * @first_acquired: when the oldest of the shares was acquired
 * @realized: gains realized by sales (and returns of capital beyond the
 *   basis) up to the day the position is computed for
 * @income: dividends, interest and distributions received from it
 * @basis_known: %FALSE when some shares have no known cost
 *
 * What is held of one security.
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	gint64        account_id;
	gchar        *symbol;
	TickerDecimal quantity;
	TickerDecimal cost;
	TickerDay     first_acquired;
	TickerDecimal realized;
	TickerDecimal income;
	gboolean      basis_known;
} TickerPosition;

GType
ticker_position_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_POSITION (ticker_position_get_type())

TickerPosition *
ticker_position_new(
	const gchar *symbol
);

TickerPosition *
ticker_position_ref(
	TickerPosition *self
);

void
ticker_position_unref(
	TickerPosition *self
);

gboolean
ticker_position_average_cost(
	const TickerPosition *self,
	TickerDecimal        *average
);

/**
 * TickerLedgerState:
 * @lots: (element-type TickerLot): the open lots
 * @positions: (element-type TickerPosition): one per symbol held (or
 *   with realized gains or income), by symbol
 * @cash: the cash balance (every amount, sweeps aside)
 * @realized: realized gains in total
 * @issues: (element-type utf8): what did not add up (a sale of more
 *   shares than held, shares without a cost)
 *
 * Holdings worked out from transactions by ticker_lots_compute().
 */
typedef struct
{
	/*< private >*/
	gatomicrefcount ref_count;

	/*< public >*/
	GPtrArray     *lots;
	GPtrArray     *positions;
	TickerDecimal  cash;
	TickerDecimal  realized;
	GPtrArray     *issues;
} TickerLedgerState;

GType
ticker_ledger_state_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_LEDGER_STATE (ticker_ledger_state_get_type())

TickerLedgerState *
ticker_lots_compute(
	GPtrArray        *transactions,
	TickerCostMethod  method,
	TickerDay         as_of
);

TickerLedgerState *
ticker_ledger_state_ref(
	TickerLedgerState *self
);

void
ticker_ledger_state_unref(
	TickerLedgerState *self
);

TickerPosition *
ticker_ledger_state_find(
	TickerLedgerState *self,
	const gchar       *symbol
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerAccount, ticker_account_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerTransaction, ticker_transaction_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerLot, ticker_lot_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerPosition, ticker_position_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerLedgerState, ticker_ledger_state_unref)

G_END_DECLS

#endif /* TICKER_LEDGER_TYPES_H */
