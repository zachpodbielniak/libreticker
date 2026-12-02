/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ledger-rows.c - accounts, transactions and holdings as LQL rows.
 */

#include <math.h>

#include "ticker-ledger-rows-private.h"
#include "../market/ticker-market-rows-private.h"
#include "../config/ticker-yaml-private.h"

/* a string LQL value taking @text, or null */
static LqlValue *
take_string(
	gchar *text
){
	return text != NULL ? lql_value_new_string_take(text) : lql_value_new_null();
}

void
ticker_rows_account_columns(
	LqlTable *table
){
	lql_table_add_column(table, "account", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "broker", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "number", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "type", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "cost_method", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "currency", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "opened", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "closed", LQL_VALUE_TYPE_TIMESTAMP);
}

LqlRecord *
ticker_rows_account(
	const TickerAccount *account
){
	LqlRecord *row;

	row = lql_record_new();
	lql_record_take(row, "account", lql_value_new_string(account->name));
	lql_record_take(row, "id", lql_value_new_int(account->id));
	lql_record_take(row, "broker", ticker_rows_string(account->broker));
	/* account numbers are never shown whole */
	lql_record_take(row, "number", take_string(ticker_account_redacted_number(account)));
	lql_record_take(row, "type", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_ACCOUNT_TYPE, account->type)));
	lql_record_take(row, "cost_method", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_COST_METHOD, account->cost_method)));
	lql_record_take(row, "currency", lql_value_new_string(account->currency));
	lql_record_take(row, "opened", ticker_rows_day(account->opened));
	lql_record_take(row, "closed", ticker_rows_day(account->closed));
	return row;
}

void
ticker_rows_transaction_columns(
	LqlTable *table
){
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "date", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "account", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "quantity", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "amount", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "fees", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "settled", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
}

LqlRecord *
ticker_rows_transaction(
	const TickerTransaction *t,
	const gchar             *account
){
	LqlRecord *row;

	row = lql_record_new();
	lql_record_take(row, "id", lql_value_new_int(t->id));
	lql_record_take(row, "date", ticker_rows_day(t->day));
	lql_record_take(row, "account", ticker_rows_string(account));
	lql_record_take(row, "kind", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_TRANSACTION_KIND, t->kind)));
	lql_record_take(row, "symbol", ticker_rows_string(t->symbol));
	lql_record_take(row, "quantity", ticker_rows_decimal(&t->quantity));
	lql_record_take(row, "price", ticker_rows_decimal(&t->price));
	lql_record_take(row, "amount", ticker_rows_decimal(&t->amount));
	lql_record_take(row, "fees", ticker_rows_decimal(&t->fees));
	lql_record_take(row, "settled", ticker_rows_day(t->settle_day));
	lql_record_take(row, "description", ticker_rows_string(t->description));
	return row;
}

void
ticker_rows_holding_columns(
	LqlTable *table
){
	lql_table_add_column(table, "account", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "quantity", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "average_cost", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "gain", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "gain_pct", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "day_change", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "weight", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "income", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "realized", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "first_acquired", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "basis_known", LQL_VALUE_TYPE_BOOLEAN);
}

LqlRecord *
ticker_rows_holding(
	const TickerPosition *position,
	const gchar          *account,
	const TickerQuote    *quote
){
	LqlRecord *row;
	TickerDecimal average;
	gdouble quantity;
	gdouble cost;

	quantity = ticker_decimal_to_double(&position->quantity);
	cost = ticker_decimal_to_double(&position->cost);
	row = lql_record_new();
	lql_record_take(row, "account", ticker_rows_string(account));
	lql_record_take(row, "symbol", lql_value_new_string(position->symbol));
	lql_record_take(row, "quantity", lql_value_new_double(quantity));
	lql_record_take(row, "cost", position->basis_known ? lql_value_new_double(cost) : lql_value_new_null());
	lql_record_take(row, "average_cost", position->basis_known && ticker_position_average_cost(position, &average) ?
		ticker_rows_decimal(&average) : lql_value_new_null());
	if (quote != NULL) {
		TickerDecimal multiplier;
		gdouble price = ticker_decimal_to_double(&quote->price);
		gdouble value;

		/* contracts count their multiplier */
		ticker_symbol_get_multiplier(position->symbol, &multiplier);
		value = price * quantity * ticker_decimal_to_double(&multiplier);

		lql_record_take(row, "price", lql_value_new_double(price));
		lql_record_take(row, "value", lql_value_new_double(value));
		lql_record_take(row, "gain", position->basis_known ? lql_value_new_double(value - cost) : lql_value_new_null());
		lql_record_take(row, "gain_pct", position->basis_known && cost > 0 ?
			lql_value_new_double(100.0 * (value - cost) / cost) : lql_value_new_null());
		if (quote->has_previous_close) {
			TickerDecimal change;

			ticker_decimal_sub(&quote->price, &quote->previous_close, &change, NULL);
			lql_record_take(row, "day_change", lql_value_new_double(ticker_decimal_to_double(&change) * quantity *
				ticker_decimal_to_double(&multiplier)));
		} else {
			lql_record_take(row, "day_change", lql_value_new_null());
		}
	} else {
		lql_record_take(row, "price", lql_value_new_null());
		lql_record_take(row, "value", lql_value_new_null());
		lql_record_take(row, "gain", lql_value_new_null());
		lql_record_take(row, "gain_pct", lql_value_new_null());
		lql_record_take(row, "day_change", lql_value_new_null());
	}
	lql_record_take(row, "weight", lql_value_new_null());
	lql_record_take(row, "income", ticker_rows_decimal(&position->income));
	lql_record_take(row, "realized", ticker_rows_decimal(&position->realized));
	lql_record_take(row, "first_acquired", ticker_rows_day(position->first_acquired));
	lql_record_take(row, "basis_known", lql_value_new_boolean(position->basis_known));
	return row;
}

void
ticker_rows_holdings_weigh(
	LqlTable *table
){
	gdouble total;
	gdouble value;
	guint i;

	total = 0;
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		LqlValue *cell = lql_record_get(lql_table_get_row(table, i), "value");

		if (cell != NULL && lql_value_get_number(cell, &value))
			total += value;
	}
	if (!(total > 0))
		return;
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		LqlRecord *row = lql_table_get_row(table, i);
		LqlValue *cell = lql_record_get(row, "value");

		if (cell != NULL && lql_value_get_number(cell, &value))
			lql_record_take(row, "weight", lql_value_new_double(100.0 * value / total));
	}
}

GHashTable *
ticker_rows_account_names(
	TickerLedger *ledger
){
	g_autoptr(GPtrArray) accounts = ticker_ledger_list_accounts(ledger, NULL);
	GHashTable *names;
	guint i;

	names = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
	for (i = 0; accounts != NULL && i < accounts->len; i++) {
		TickerAccount *account = g_ptr_array_index(accounts, i);

		g_hash_table_insert(names, g_memdup2(&account->id, sizeof account->id), g_strdup(account->name));
	}
	return names;
}
