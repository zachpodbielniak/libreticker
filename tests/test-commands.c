/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-commands.c - the command system: registration, argument
 * conversion and validation, the destructive-command gate, description
 * and JSON Schema, result formatting, relative dates, and the CLI parser.
 */

#include <string.h>

#include <ticker.h>

#include "support/ticker-test-support.h"
#include "ticker-cli.h"

/* ---------------------------------------------------------------------------
 * A test command that echoes its arguments
 * ------------------------------------------------------------------------- */

typedef enum
{
	TEST_COLOR_RED = 0,
	TEST_COLOR_DARK_GREEN
} TestColor;

static GType
test_color_get_type(
	void
){
	static GType type = 0;
	static const GEnumValue values[] = {
		{ TEST_COLOR_RED, "TEST_COLOR_RED", "red" },
		{ TEST_COLOR_DARK_GREEN, "TEST_COLOR_DARK_GREEN", "dark-green" },
		{ 0, NULL, NULL }
	};

	if (type == 0)
		type = g_enum_register_static("TestColor", values);
	return type;
}

static void
echo_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(LqlRecord) record = lql_record_new();
	g_autofree gchar *symbols = NULL;
	TickerDecimal amount;

	(void)user_data;
	symbols = g_strjoinv(",", (gchar **)ticker_command_invocation_get_strv(invocation, "symbols"));
	lql_record_take(record, "symbols", lql_value_new_string(symbols));
	lql_record_take(record, "day", lql_value_new_int(ticker_command_invocation_get_day(invocation, "day")));
	lql_record_take(record, "count", lql_value_new_int(ticker_command_invocation_get_int(invocation, "count")));
	lql_record_take(record, "ratio", lql_value_new_double(ticker_command_invocation_get_double(invocation, "ratio")));
	lql_record_take(record, "flag", lql_value_new_boolean(ticker_command_invocation_get_boolean(invocation, "flag")));
	lql_record_take(record, "color", lql_value_new_int(ticker_command_invocation_get_enum(invocation, "color")));
	lql_record_take(record, "amount", ticker_command_invocation_get_decimal(invocation, "amount", &amount) ?
		lql_value_new_int(amount.units) : lql_value_new_null());
	lql_record_take(record, "given_count", lql_value_new_boolean(
		ticker_command_invocation_has_arg(invocation, "count")));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

/* completes later, from an idle, to test asynchronous handlers */
static gboolean
complete_later(
	gpointer data
){
	TickerCommandInvocation *invocation = data;

	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty("done later"));
	g_object_unref(invocation);
	return G_SOURCE_REMOVE;
}

static void
later_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	GSource *source;

	(void)user_data;
	/* on the thread-default context, as every libticker completion is;
	 * g_idle_add() would target the global context and never run here */
	source = g_idle_source_new();
	g_source_set_callback(source, complete_later, g_object_ref(invocation), NULL);
	g_source_attach(source, g_main_context_get_thread_default());
	g_source_unref(source);
}

static void
wipe_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	(void)user_data;
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty("wiped"));
}

typedef struct
{
	TickerContext         *context;
	TickerCommandRegistry *registry;
} CommandFixture;

static void
command_setup(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerConfig) config = NULL;
	TickerCommand *command;

	(void)data;
	config = ticker_config_new();
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
	fixture->registry = ticker_context_get_commands(fixture->context);

	command = ticker_command_new("test.echo", "Echo arguments", TICKER_COMMAND_FLAG_READ_ONLY,
		echo_run, NULL, NULL);
	ticker_command_add_strv(command, "symbols", "Symbols", TICKER_PARAM_KIND_SYMBOLS,
		TICKER_PARAM_FLAG_POSITIONAL);
	ticker_command_add_string(command, "day", "A day", TICKER_PARAM_KIND_DAY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_int(command, "count", "A count", TICKER_PARAM_FLAG_NONE, 1, 10, 3);
	ticker_command_add_double(command, "ratio", "A ratio", TICKER_PARAM_FLAG_NONE, 0.0, 1.0, 0.5);
	ticker_command_add_boolean(command, "flag", "A switch", FALSE);
	ticker_command_add_enum(command, "color", "A color", TICKER_PARAM_FLAG_NONE, test_color_get_type(),
		TEST_COLOR_RED);
	ticker_command_add_string(command, "amount", "An amount", TICKER_PARAM_KIND_DECIMAL,
		TICKER_PARAM_FLAG_NONE, NULL);
	g_assert_true(ticker_command_registry_add(fixture->registry, command, NULL));
	g_object_unref(command);

	command = ticker_command_new("test.later", "Completes later", TICKER_COMMAND_FLAG_READ_ONLY,
		later_run, NULL, NULL);
	g_assert_true(ticker_command_registry_add(fixture->registry, command, NULL));
	g_object_unref(command);

	command = ticker_command_new("test.wipe", "Destroys things", TICKER_COMMAND_FLAG_DESTRUCTIVE,
		wipe_run, NULL, NULL);
	ticker_command_add_string(command, "target", "What to wipe", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED, NULL);
	g_assert_true(ticker_command_registry_add(fixture->registry, command, NULL));
	g_object_unref(command);
}

static void
command_teardown(
	CommandFixture *fixture,
	gconstpointer   data
){
	(void)data;
	g_clear_object(&fixture->context);
}

static TickerCommandResult *
run(
	CommandFixture        *fixture,
	TickerCommandRequest  *request,
	GError               **error
){
	return ticker_context_invoke_sync(fixture->context, request, NULL, error);
}

/* the integer field @name of a record result */
static gint64
field_int(
	TickerCommandResult *result,
	const gchar         *name
){
	return lql_value_get_int(lql_record_get(ticker_command_result_get_record(result), name));
}

/* ---------------------------------------------------------------------------
 * Tests
 * ------------------------------------------------------------------------- */

static void
test_names(
	void
){
	g_assert_true(ticker_command_name_is_valid("quote.get"));
	g_assert_true(ticker_command_name_is_valid("portfolio.add_account"));
	g_assert_true(ticker_command_name_is_valid("a.b.c2"));
	g_assert_false(ticker_command_name_is_valid("quote"));
	g_assert_false(ticker_command_name_is_valid("Quote.get"));
	g_assert_false(ticker_command_name_is_valid("quote..get"));
	g_assert_false(ticker_command_name_is_valid("quote.get."));
	g_assert_false(ticker_command_name_is_valid(".get"));
	g_assert_false(ticker_command_name_is_valid("quote.2get"));
	g_assert_false(ticker_command_name_is_valid("quote-get.x"));
	g_assert_false(ticker_command_name_is_valid(NULL));
}

static void
test_conversion(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;
	LqlRecord *record;

	(void)data;
	request = ticker_command_request_new("test.echo");
	ticker_command_request_append_text(request, "symbols", " schd , o");
	ticker_command_request_append_text(request, "symbols", "SCHD");     /* duplicate */
	ticker_command_request_append_text(request, "symbols", "ko");
	ticker_command_request_set_text(request, "day", "2026-03-15");
	ticker_command_request_set_text(request, "count", " 7 ");
	ticker_command_request_set_text(request, "ratio", "0.25");
	ticker_command_request_set_text(request, "flag", "yes");
	ticker_command_request_set_text(request, "color", "DARK_GREEN");
	ticker_command_request_set_text(request, "amount", "$1,234.50");
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	record = ticker_command_result_get_record(result);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(record, "symbols")), ==, "SCHD,O,KO");
	g_assert_cmpint(field_int(result, "day"), ==, ticker_day_from_ymd(2026, 3, 15));
	g_assert_cmpint(field_int(result, "count"), ==, 7);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(record, "ratio")), ==, 0.25);
	g_assert_true(lql_value_get_boolean(lql_record_get(record, "flag")));
	g_assert_cmpint(field_int(result, "color"), ==, TEST_COLOR_DARK_GREEN);
	g_assert_cmpint(field_int(result, "amount"), ==, 1234500000);
	g_assert_true(lql_value_get_boolean(lql_record_get(record, "given_count")));
}

static void
test_defaults_and_typed_values(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;
	LqlRecord *record;

	(void)data;
	request = ticker_command_request_new("test.echo");
	ticker_command_request_set_int(request, "count", 9);
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	record = ticker_command_result_get_record(result);
	g_assert_cmpint(field_int(result, "count"), ==, 9);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(record, "ratio")), ==, 0.5);
	g_assert_false(lql_value_get_boolean(lql_record_get(record, "flag")));
	g_assert_cmpint(field_int(result, "day"), ==, TICKER_DAY_NONE);
	g_assert_true(lql_value_is_null(lql_record_get(record, "amount")));
	g_assert_cmpstr(lql_value_get_string(lql_record_get(record, "symbols")), ==, "");
	g_clear_pointer(&result, ticker_command_result_unref);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* "given" only counts what the request set */
	request = ticker_command_request_new("test.echo");
	result = run(fixture, request, &error);
	g_assert_false(lql_value_get_boolean(lql_record_get(ticker_command_result_get_record(result), "given_count")));
}

static void
test_rejections(
	CommandFixture *fixture,
	gconstpointer   data
){
	static const struct {
		const gchar *name;
		const gchar *value;
		const gchar *expect;
	} cases[] = {
		{ "count", "11", "between 1 and 10" },
		{ "count", "0", "between 1 and 10" },
		{ "count", "3.5", "whole number" },
		{ "count", "99999999999999999999", "whole number" },
		{ "ratio", "1.5", "between 0 and 1" },
		{ "ratio", "half", "a number" },
		{ "flag", "maybe", "true or false" },
		{ "color", "blue", "red, dark-green" },
		{ "amount", "12 dollars", "amount" },
		{ "day", "2025-02-30", "day" },
		{ "symbols", "OK,BAD;SYM", "not a valid symbol" },
		{ "nonsense", "1", "it takes: symbols, day, count" }
	};
	guint i;

	(void)data;
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(TickerCommandRequest) request = NULL;
		g_autoptr(GError) error = NULL;
		TickerCommandResult *result;

		request = ticker_command_request_new("test.echo");
		ticker_command_request_set_text(request, cases[i].name, cases[i].value);
		result = run(fixture, request, &error);
		g_assert_null(result);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
		if (strstr(error->message, cases[i].expect) == NULL)
			g_error("case %u: '%s' lacks '%s'", i, error->message, cases[i].expect);
	}
}

static void
test_required_and_unknown(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	request = ticker_command_request_new("no.such");
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* a required list must have a value */
	request = ticker_command_request_new("quote.get");
	ticker_command_request_set_text(request, "symbols", " , ");
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_nonnull(strstr(error->message, "at least one"));
	g_clear_error(&error);
	g_clear_pointer(&request, ticker_command_request_unref);

	request = ticker_command_request_new("test.wipe");
	ticker_command_request_set_confirmed(request, TRUE);
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_nonnull(strstr(error->message, "target"));
}

static void
test_destructive_gate(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	request = ticker_command_request_new("test.wipe");
	ticker_command_request_set_text(request, "target", "everything");
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIRMATION_REQUIRED);
	g_clear_error(&error);

	ticker_command_request_set_confirmed(request, TRUE);
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_command_result_get_text(result), ==, "wiped");
}

static void
test_async_handler(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	request = ticker_command_request_new("test.later");
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(ticker_command_result_get_text(result), ==, "done later");
}

static void
test_request_from_record(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(LqlValue) json = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LqlRecord) nested = NULL;

	(void)data;
	/* a JSON tool call, as an MCP adapter receives it */
	json = lql_json_parse("{\"symbols\":[\"o\",\"vici\"],\"count\":4,\"flag\":true,"
		"\"amount\":12.5,\"day\":null}", -1, &error);
	g_assert_no_error(error);
	request = ticker_command_request_new("test.echo");
	g_assert_true(ticker_command_request_set_from_record(request, lql_value_get_record(json), &error));
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(ticker_command_result_get_record(result),
		"symbols")), ==, "O,VICI");
	g_assert_cmpint(field_int(result, "count"), ==, 4);
	g_assert_cmpint(field_int(result, "amount"), ==, 12500000);

	nested = lql_record_new();
	lql_record_take(nested, "x", lql_value_new_record(lql_value_get_record(json)));
	g_assert_false(ticker_command_request_set_from_record(request, nested, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
}

static void
test_describe_and_schema(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(LqlRecord) description = NULL;
	g_autoptr(LqlValue) parsed = NULL;
	g_autofree gchar *schema = NULL;
	g_autoptr(GError) error = NULL;
	TickerCommand *command;
	LqlRecord *properties;
	GPtrArray *params;

	(void)data;
	command = ticker_command_registry_lookup(fixture->registry, "test.echo");
	description = ticker_command_describe(command);
	params = lql_value_get_array(lql_record_get(description, "params"));
	g_assert_cmpuint(params->len, ==, 7);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_value_get_record(
		g_ptr_array_index(params, 0)), "kind")), ==, "symbols");

	schema = ticker_command_dup_json_schema(command);
	parsed = lql_json_parse(schema, -1, &error);
	g_assert_no_error(error);
	properties = lql_value_get_record(lql_record_get(lql_value_get_record(parsed), "properties"));
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_value_get_record(
		lql_record_get(properties, "symbols")), "type")), ==, "array");
	g_assert_cmpint(lql_value_get_int(lql_record_get(lql_value_get_record(
		lql_record_get(properties, "count")), "maximum")), ==, 10);
	g_assert_cmpuint(lql_value_get_array(lql_record_get(lql_value_get_record(
		lql_record_get(properties, "color")), "enum"))->len, ==, 2);
	g_assert_false(lql_value_get_boolean(lql_record_get(lql_value_get_record(parsed),
		"additionalProperties")));

	/* every built-in command has a summary and an example */
	{
		g_autoptr(GPtrArray) all = ticker_command_registry_list(fixture->registry);
		guint i;

		for (i = 0; i < all->len; i++) {
			TickerCommand *each = g_ptr_array_index(all, i);

			if (g_str_has_prefix(ticker_command_get_name(each), "test."))
				continue;
			g_assert_nonnull(ticker_command_get_examples(each)[0]);
		}
	}
}

static void
test_relative_days(
	void
){
	g_autoptr(GError) error = NULL;
	TickerDay today;

	today = ticker_day_from_ymd(2026, 3, 31);
	g_assert_cmpint(ticker_day_parse_relative("today", today, NULL), ==, today);
	g_assert_cmpint(ticker_day_parse_relative(" Yesterday ", today, NULL), ==, today - 1);
	g_assert_cmpint(ticker_day_parse_relative("-30d", today, NULL), ==, today - 30);
	g_assert_cmpint(ticker_day_parse_relative("+2w", today, NULL), ==, today + 14);
	g_assert_cmpint(ticker_day_parse_relative("-1m", today, NULL), ==, ticker_day_from_ymd(2026, 2, 28));
	g_assert_cmpint(ticker_day_parse_relative("-5y", today, NULL), ==, ticker_day_from_ymd(2021, 3, 31));
	g_assert_cmpint(ticker_day_parse_relative("2020-01-01", today, NULL), ==, ticker_day_from_ymd(2020, 1, 1));
	g_assert_cmpint(ticker_day_parse_relative("-5x", today, &error), ==, TICKER_DAY_NONE);
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_PARSE);
	g_clear_error(&error);
	g_assert_cmpint(ticker_day_parse_relative("-99999999y", today, &error), ==, TICKER_DAY_NONE);
	g_clear_error(&error);
	g_assert_cmpint(ticker_day_parse_relative("-d", today, &error), ==, TICKER_DAY_NONE);
}

static void
test_formatting(
	void
){
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(LqlRecord) row = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(TickerCommandResult) text = NULL;
	g_autoptr(TickerCommandResult) empty = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *json = NULL;
	g_autofree gchar *csv = NULL;
	g_autofree gchar *plain = NULL;
	g_autofree gchar *block = NULL;
	g_autofree gchar *message = NULL;

	table = lql_table_new();
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "day", LQL_VALUE_TYPE_TIMESTAMP);
	row = lql_record_new();
	/* strings YAML would misread must be quoted */
	lql_record_take(row, "name", lql_value_new_string("yes"));
	lql_record_take(row, "price", lql_value_new_double(27.1));
	lql_record_take(row, "day", lql_value_new_timestamp(ticker_day_to_unix_usec(ticker_day_from_ymd(2026, 1, 2))));
	lql_table_add_row(table, row);
	g_clear_pointer(&row, lql_record_unref);
	row = lql_record_new();
	lql_record_take(row, "name", lql_value_new_string("a, \"quoted\": value"));
	lql_record_take(row, "price", lql_value_new_null());
	lql_record_take(row, "day", lql_value_new_null());
	lql_table_add_row(table, row);
	result = ticker_command_result_new_table(table);
	ticker_command_result_add_warning(result, "first");
	ticker_command_result_add_warning(result, "second");
	g_assert_cmpstr(ticker_command_result_get_warnings(result)[1], ==, "second");
	g_assert_null(ticker_command_result_get_warnings(result)[2]);

	yaml = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_YAML);
	g_assert_cmpstr(yaml, ==,
		"- name: \"yes\"\n  price: 27.1\n  day: 2026-01-02\n"
		"- name: \"a, \\\"quoted\\\": value\"\n  price: null\n  day: null\n");
	json = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_JSON);
	g_assert_nonnull(strstr(json, "\"price\":27.1"));
	g_assert_nonnull(strstr(json, "\"day\":null"));
	csv = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_CSV);
	g_assert_cmpstr(csv, ==, "name,price,day\nyes,27.1,2026-01-02\n\"a, \"\"quoted\"\": value\",,\n");
	plain = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_TEXT);
	g_assert_nonnull(strstr(plain, "27.10"));
	g_assert_null(strstr(plain, " \n"));

	text = ticker_command_result_new_text("line one\nline two\n");
	block = ticker_command_result_format(text, TICKER_OUTPUT_FORMAT_YAML);
	g_assert_cmpstr(block, ==, "text: |\n  line one\n  line two\n");
	empty = ticker_command_result_new_empty("Done: 3 rows");
	message = ticker_command_result_format(empty, TICKER_OUTPUT_FORMAT_YAML);
	g_assert_cmpstr(message, ==, "message: \"Done: 3 rows\"\n");
}

/* the longest line of @text, in characters */
static glong
longest_line(
	const gchar *text
){
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	glong widest = 0;
	guint i;

	for (i = 0; lines[i] != NULL; i++)
		widest = MAX(widest, g_utf8_strlen(lines[i], -1));
	return widest;
}

/* text fitted to a terminal: wrapped like LQL's tables, numbers whole,
 * blocks when nothing fits, records with hanging values */
static void
test_format_width(
	void
){
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(TickerCommandResult) single = NULL;
	g_autoptr(LqlRecord) record = NULL;
	g_autofree gchar *plain = NULL;
	g_autofree gchar *fits = NULL;
	g_autofree gchar *wrapped = NULL;
	g_autofree gchar *blocks = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *yaml_width = NULL;
	g_autofree gchar *field = NULL;
	LqlRecord *row;

	table = lql_table_new();
	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "ffo_payout_ratio", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "notes", LQL_VALUE_TYPE_STRING);
	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string("O"));
	lql_record_take(row, "ffo_payout_ratio", lql_value_new_double(1234567.875));
	lql_record_take(row, "notes", lql_value_new_string(
		"no real estate impairments reported: counted as none\nsecond line"));
	lql_table_take_row(table, row);
	row = lql_record_new();
	lql_record_take(row, "symbol", lql_value_new_string("VICI"));
	lql_record_take(row, "ffo_payout_ratio", lql_value_new_null());
	lql_record_take(row, "notes", lql_value_new_string("short"));
	lql_table_take_row(table, row);
	result = ticker_command_result_new_table(table);

	/* no limit, or room enough: one line per row (a value's line breaks
	 * become spaces), the same as without a width */
	plain = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_TEXT);
	fits = ticker_command_result_format_width(result, TICKER_OUTPUT_FORMAT_TEXT, 500);
	g_assert_cmpstr(plain, ==, fits);
	g_assert_nonnull(strstr(plain, "counted as none second line"));

	/* too wide for 36: the text column wraps at spaces, its own line
	 * breaks start lines, the number stays whole and right-aligned, the
	 * header breaks after '_', a blank line between rows, nothing past 36 */
	wrapped = ticker_command_result_format_width(result, TICKER_OUTPUT_FORMAT_TEXT, 36);
	g_assert_cmpint(longest_line(wrapped), <=, 36);
	g_assert_true(g_str_has_prefix(wrapped, "symbol     ffo_payout_  notes\n                 ratio\n"));
	g_assert_nonnull(strstr(wrapped, "\nO          1234567.875  no real\n"));
	g_assert_nonnull(strstr(wrapped, "\n                        second line\n"));
	g_assert_nonnull(strstr(wrapped, "\n\nVICI"));
	g_assert_null(strstr(wrapped, " \n"));
	g_assert_true(wrapped[strlen(wrapped) - 1] == '\n');

	/* too narrow even at the narrowest: a block of "name  value" per row */
	blocks = ticker_command_result_format_width(result, TICKER_OUTPUT_FORMAT_TEXT, 24);
	g_assert_true(g_str_has_prefix(blocks, "──"));
	g_assert_nonnull(strstr(blocks, "\nsymbol            O\n"));
	g_assert_nonnull(strstr(blocks, "\nffo_payout_ratio  1234567.875\n"));
	g_assert_nonnull(strstr(blocks, "\nsymbol            VICI\n"));
	g_assert_null(strstr(blocks, " \n"));

	/* other formats ignore the width */
	yaml = ticker_command_result_format(result, TICKER_OUTPUT_FORMAT_YAML);
	yaml_width = ticker_command_result_format_width(result, TICKER_OUTPUT_FORMAT_YAML, 10);
	g_assert_cmpstr(yaml, ==, yaml_width);

	/* a record: long values wrap under themselves */
	record = lql_record_new();
	lql_record_take(record, "notes", lql_value_new_string("one two three four five six seven"));
	lql_record_take(record, "id", lql_value_new_int(7));
	single = ticker_command_result_new_record(record);
	field = ticker_command_result_format_width(single, TICKER_OUTPUT_FORMAT_TEXT, 20);
	g_assert_cmpint(longest_line(field), <=, 20);
	g_assert_true(g_str_has_prefix(field, "notes  one two three\n       four five six\n"));
	g_assert_nonnull(strstr(field, "\nid     7\n"));
}

static void
test_cli_parse(
	CommandFixture *fixture,
	gconstpointer   data
){
	static const gchar *quote[] = { "quote", "get", "schd", "--refresh", "o", "--", "-KO", NULL };
	static const gchar *dotted[] = { "dividends.list", "O", "--from=-2y", "--no-regular-only", NULL };
	static const gchar *help[] = { "history", "get", "--help", NULL };
	static const gchar *help_word[] = { "help", "quote", "get", NULL };
	static const gchar *bad_option[] = { "quote", "get", "X", "--colour", "red", NULL };
	static const gchar *extra[] = { "profile", "get", "O", "KO", NULL };
	static const gchar *missing_value[] = { "history", "get", "KO", "--from", NULL };
	static const gchar *unknown[] = { "quotes", "fetch", NULL };
	TickerCommandLine parse;
	g_autoptr(GError) error = NULL;
	gboolean is_text;
	const GValue *value;

	(void)data;
	g_assert_true(ticker_command_line_parse(fixture->registry, quote, "cli", &parse, &error));
	g_assert_cmpstr(ticker_command_request_get_command(parse.request), ==, "quote.get");
	value = ticker_command_request_get_arg(parse.request, "symbols", &is_text);
	g_assert_true(is_text);
	g_assert_cmpuint(g_strv_length(g_value_get_boxed(value)), ==, 3);
	g_assert_cmpstr(((gchar **)g_value_get_boxed(value))[2], ==, "-KO");
	g_assert_cmpstr(ticker_command_request_get_origin(parse.request), ==, "cli");
	ticker_command_line_clear(&parse);

	g_assert_true(ticker_command_line_parse(fixture->registry, dotted, "cli", &parse, &error));
	value = ticker_command_request_get_arg(parse.request, "from", NULL);
	g_assert_cmpstr(g_value_get_string(value), ==, "-2y");
	value = ticker_command_request_get_arg(parse.request, "regular_only", NULL);
	g_assert_cmpstr(g_value_get_string(value), ==, "false");
	ticker_command_line_clear(&parse);

	g_assert_true(ticker_command_line_parse(fixture->registry, help, "cli", &parse, &error));
	g_assert_null(parse.request);
	g_assert_cmpstr(ticker_command_get_name(parse.help_command), ==, "history.get");
	ticker_command_line_clear(&parse);
	g_assert_true(ticker_command_line_parse(fixture->registry, help_word, "cli", &parse, &error));
	g_assert_cmpstr(ticker_command_get_name(parse.help_command), ==, "quote.get");
	ticker_command_line_clear(&parse);

	g_assert_false(ticker_command_line_parse(fixture->registry, bad_option, "cli", &parse, &error));
	g_assert_nonnull(strstr(error->message, "--colour"));
	g_assert_nonnull(strstr(error->message, "--symbols"));
	g_clear_error(&error);
	g_assert_false(ticker_command_line_parse(fixture->registry, extra, "cli", &parse, &error));
	g_assert_nonnull(strstr(error->message, "unexpected argument 'KO'"));
	g_clear_error(&error);
	g_assert_false(ticker_command_line_parse(fixture->registry, missing_value, "cli", &parse, &error));
	g_assert_nonnull(strstr(error->message, "--from needs a value"));
	g_clear_error(&error);
	g_assert_false(ticker_command_line_parse(fixture->registry, unknown, "cli", &parse, &error));
	g_assert_cmpint(ticker_cli_exit_code(error), ==, TICKER_CLI_EXIT_USAGE);
}

static void
test_cli_help_text(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autofree gchar *help = NULL;
	g_autofree gchar *overview = NULL;

	(void)data;
	help = ticker_command_line_help(ticker_command_registry_lookup(fixture->registry, "test.echo"));
	g_assert_nonnull(strstr(help, "Usage: libreticker test echo [OPTIONS] [SYMBOLS...]"));
	g_assert_nonnull(strstr(help, "--count N"));
	g_assert_nonnull(strstr(help, "[default: 3]"));
	g_assert_nonnull(strstr(help, "one of: red dark-green"));
	overview = ticker_command_line_overview(fixture->registry);
	g_assert_nonnull(strstr(overview, "quote get"));
	g_assert_nonnull(strstr(overview, "dividends list"));
}

/* a group's own help: "dividends", "dividends --help", "help dividends";
 * a verb the group does not have names the ones it has */
static void
test_cli_group_help(
	CommandFixture *fixture,
	gconstpointer   data
){
	static const gchar *alone[] = { "dividends", NULL };
	static const gchar *long_help[] = { "Dividends", "--help", NULL };
	static const gchar *short_help[] = { "dividends", "-h", NULL };
	static const gchar *help_word[] = { "help", "dividends", NULL };
	static const gchar *bad_verb[] = { "dividends", "foo", "O", NULL };
	static const gchar *help_bad_verb[] = { "help", "dividends", "foo", NULL };
	static const gchar *not_group[] = { "divi", NULL };
	static const gchar *dotted[] = { "dividends.", NULL };
	const gchar * const *cases[] = { alone, long_help, short_help, help_word };
	g_autoptr(GPtrArray) commands = NULL;
	g_autoptr(GHashTable) groups = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *help = NULL;
	TickerCommandLine parse;
	GHashTableIter iter;
	gpointer key;
	guint i;

	(void)data;
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_assert_true(ticker_command_line_parse(fixture->registry, cases[i], "cli", &parse, &error));
		g_assert_no_error(error);
		g_assert_null(parse.request);
		g_assert_null(parse.help_command);
		g_assert_cmpstr(parse.help_group, ==, "dividends");
		ticker_command_line_clear(&parse);
		g_assert_null(parse.help_group);
	}

	/* what the help says: the purpose, every command with its usage, an
	 * example of each, where to look next */
	help = ticker_command_line_group_help(fixture->registry, "dividends");
	g_assert_true(g_str_has_prefix(help, "Usage: libreticker dividends COMMAND [OPTIONS] [ARGUMENTS]\n\nDividends: "));
	g_assert_nonnull(strstr(help, "\nCommands:\n  calendar "));
	g_assert_nonnull(strstr(help, "\n  ffo                         REIT dividend coverage by FFO and AFFO, not EPS\n"));
	g_assert_nonnull(strstr(help, "\n  libreticker dividends list [OPTIONS] SYMBOL\n"));
	g_assert_nonnull(strstr(help, "\n  libreticker dividends summary [OPTIONS] SYMBOLS...\n"));
	g_assert_nonnull(strstr(help, "\nExamples:\n  libreticker dividends calendar "));
	g_assert_nonnull(strstr(help, "Run 'libreticker dividends COMMAND --help'"));
	g_assert_null(ticker_command_line_group_help(fixture->registry, "nope"));

	/* a verb the group lacks: the error lists the verbs it has */
	g_assert_false(ticker_command_line_parse(fixture->registry, bad_verb, "cli", &parse, &error));
	g_assert_cmpstr(error->message, ==, "'dividends foo O' is not a command: 'dividends' has calendar, ffo, list, "
		"summary (see 'libreticker dividends --help')");
	g_assert_cmpint(ticker_cli_exit_code(error), ==, TICKER_CLI_EXIT_USAGE);
	g_clear_error(&error);
	g_assert_false(ticker_command_line_parse(fixture->registry, help_bad_verb, "cli", &parse, &error));
	g_assert_nonnull(strstr(error->message, "'dividends' has calendar, ffo, list, summary"));
	g_clear_error(&error);

	/* not a group: the plain error */
	g_assert_false(ticker_command_line_parse(fixture->registry, not_group, "cli", &parse, &error));
	g_assert_nonnull(strstr(error->message, "'divi' is not a command (see 'libreticker --help'"));
	g_clear_error(&error);
	g_assert_false(ticker_command_line_parse(fixture->registry, dotted, "cli", &parse, &error));
	g_clear_error(&error);

	/* every group of the real commands says what it is for */
	commands = ticker_command_registry_list(fixture->registry);
	groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (i = 0; i < commands->len; i++)
		g_hash_table_add(groups, ticker_command_dup_category(g_ptr_array_index(commands, i)));
	g_hash_table_iter_init(&iter, groups);
	while (g_hash_table_iter_next(&iter, &key, NULL)) {
		g_autofree gchar *text = NULL;

		if (strcmp(key, "test") == 0)
			continue;
		text = ticker_command_line_group_help(fixture->registry, key);
		if (strstr(text, "]\n\nCommands:") != NULL)
			g_error("the command group '%s' has no description in ticker-command-line.c", (const gchar *)key);
	}
}

static void
test_exit_codes(
	void
){
	static const struct {
		gint code;
		gint exit;
	} cases[] = {
		{ TICKER_ERROR_NOT_FOUND, TICKER_CLI_EXIT_NOT_FOUND },
		{ TICKER_ERROR_RATE_LIMITED, TICKER_CLI_EXIT_PROVIDER },
		{ TICKER_ERROR_CONFIRMATION_REQUIRED, TICKER_CLI_EXIT_CONFIRMATION },
		{ TICKER_ERROR_CONFIG, TICKER_CLI_EXIT_SETUP },
		{ TICKER_ERROR_OVERFLOW, TICKER_CLI_EXIT_FAILED }
	};
	guint i;

	g_assert_cmpint(ticker_cli_exit_code(NULL), ==, TICKER_CLI_EXIT_OK);
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(GError) error = g_error_new_literal(TICKER_ERROR, cases[i].code, "x");

		g_assert_cmpint(ticker_cli_exit_code(error), ==, cases[i].exit);
	}
}

/* docs/reference/commands.org must be what the commands generate now */
static void
test_reference_current(
	void
){
	g_autoptr(TickerCommandRegistry) registry = NULL;
	g_autofree gchar *generated = NULL;
	g_autofree gchar *saved = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(GError) error = NULL;

	registry = ticker_command_registry_new();
	ticker_command_registry_add_builtin(registry);
	generated = ticker_command_registry_to_org(registry);
	path = g_build_filename(TICKER_TEST_SRCDIR, "..", "docs", "reference", "commands.org", NULL);
	g_assert_true(g_file_get_contents(path, &saved, NULL, &error));
	if (g_strcmp0(generated, saved) != 0)
		g_error("docs/reference/commands.org is stale: run 'make docs-reference'");
}


/* the dividend commands over the demo market, and relative date defaults */
static void
test_dividend_commands(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbols[] = { "KO", "o", "NOPE", "KO", NULL };
	const gchar *nope[] = { "NOPE", NULL };
	const gchar *payers[] = { "O", "KO", "JNJ", NULL };
	LqlTable *table;
	LqlRecord *row;
	TickerDay today;
	guint i;

	(void)data;
	today = ticker_day_today();

	/* a summary: duplicates once, unknown symbols a warning */
	request = ticker_command_request_new("dividends.summary");
	ticker_command_request_set_strv(request, "symbols", symbols);
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_assert_cmpuint(g_strv_length((gchar **)ticker_command_result_get_warnings(result)), ==, 1);
	row = lql_table_get_row(table, 0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "symbol")), ==, "KO");
	g_assert_cmpint(lql_value_get_int(lql_record_get(row, "years_of_increases")), >, 10);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(row, "yield")), >, 0.0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "frequency")), ==, "quarterly");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 1), "frequency")), ==, "monthly");
	g_clear_pointer(&result, ticker_command_result_unref);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* nothing known at all: an error */
	request = ticker_command_request_new("dividends.summary");
	ticker_command_request_set_strv(request, "symbols", nope);
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* a calendar with its default window (today .. +3m) */
	request = ticker_command_request_new("dividends.calendar");
	ticker_command_request_set_strv(request, "symbols", payers);
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), >=, 4);
	for (i = 0; i < lql_table_get_n_rows(table); i++) {
		TickerDay ex;
		const gchar *status;

		row = lql_table_get_row(table, i);
		ex = ticker_day_from_unix_usec(lql_value_get_timestamp(lql_record_get(row, "ex_date")));
		status = lql_value_get_string(lql_record_get(row, "status"));
		g_assert_cmpint(ex, >=, today);
		g_assert_cmpint(ex, <=, ticker_day_add_months(today, 3));
		g_assert_true(g_strcmp0(status, "projected") == 0 || g_strcmp0(status, "announced") == 0);
	}
	g_clear_pointer(&result, ticker_command_result_unref);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* a window backwards */
	request = ticker_command_request_new("dividends.calendar");
	ticker_command_request_set_strv(request, "symbols", payers);
	ticker_command_request_set_text(request, "from", "+1m");
	ticker_command_request_set_text(request, "to", "today");
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* history's default "-1y" applies (a relative default, not all history) */
	request = ticker_command_request_new("history.get");
	ticker_command_request_set_text(request, "symbol", "KO");
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), >, 200);
	g_assert_cmpuint(lql_table_get_n_rows(table), <, 270);
	g_assert_cmpint(ticker_day_from_unix_usec(lql_value_get_timestamp(lql_record_get(lql_table_get_row(table, 0),
		"date"))), >=, ticker_day_add_years(today, -1));
}

/* a REIT's payout ratio by FFO and AFFO, over the demo market */
static void
test_ffo_commands(
	CommandFixture *fixture,
	gconstpointer   data
){
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbols[] = { "o", "VICI", "KO", "NOPE", NULL };
	const gchar *nope[] = { "NOPE", NULL };
	LqlTable *table;
	LqlRecord *row;
	gdouble eps_ratio;
	gdouble ffo_ratio;
	gdouble affo_ratio;

	(void)data;

	request = ticker_command_request_new("dividends.ffo");
	ticker_command_request_set_strv(request, "symbols", symbols);
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 3);
	g_assert_cmpuint(g_strv_length((gchar **)ticker_command_result_get_warnings(result)), ==, 1);

	/* O: depreciation makes EPS look uncovered (over 100%), FFO and AFFO
	 * show the dividend covered; AFFO is below FFO, so its ratio is higher */
	row = lql_table_get_row(table, 0);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "symbol")), ==, "O");
	eps_ratio = lql_value_get_double(lql_record_get(row, "eps_payout_ratio"));
	ffo_ratio = lql_value_get_double(lql_record_get(row, "ffo_payout_ratio"));
	affo_ratio = lql_value_get_double(lql_record_get(row, "affo_payout_ratio"));
	g_assert_cmpfloat(eps_ratio, >, 1.5);
	g_assert_cmpfloat(ffo_ratio, >, 0.5);
	g_assert_cmpfloat(ffo_ratio, <, 1.0);
	g_assert_cmpfloat(affo_ratio, >, ffo_ratio);
	g_assert_cmpfloat(affo_ratio, <, 1.0);
	g_assert_cmpfloat_with_epsilon(lql_value_get_double(lql_record_get(row, "ffo_per_share")),
		lql_value_get_double(lql_record_get(row, "ffo")) / lql_value_get_double(lql_record_get(row, "shares")), 1e-9);
	g_assert_true(lql_value_is_null(lql_record_get(row, "notes")));
	g_assert_false(lql_value_is_null(lql_record_get(row, "as_of")));

	/* KO is no REIT: no FFO inputs, the EPS ratio alone and a note */
	row = lql_table_get_row(table, 2);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(row, "symbol")), ==, "KO");
	g_assert_true(lql_value_is_null(lql_record_get(row, "ffo_payout_ratio")));
	g_assert_true(lql_value_is_null(lql_record_get(row, "affo_payout_ratio")));
	g_assert_false(lql_value_is_null(lql_record_get(row, "eps_payout_ratio")));
	g_assert_nonnull(strstr(lql_value_get_string(lql_record_get(row, "notes")), "FFO unknown"));
	g_clear_pointer(&result, ticker_command_result_unref);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* nothing known at all: an error */
	request = ticker_command_request_new("dividends.ffo");
	ticker_command_request_set_strv(request, "symbols", nope);
	g_assert_null(run(fixture, request, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_clear_pointer(&request, ticker_command_request_unref);

	/* the LQL source gives the same rows */
	request = ticker_command_request_new("query.run");
	ticker_command_request_set_text(request, "query",
		"ffo \"VICI\", \"O\" | filter ffo_payout_ratio < 1 | sort symbol | fields symbol, ffo_payout_ratio");
	result = run(fixture, request, &error);
	g_assert_no_error(error);
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 2);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "symbol")), ==, "O");
	g_assert_cmpfloat_with_epsilon(lql_value_get_double(lql_record_get(lql_table_get_row(table, 0),
		"ffo_payout_ratio")), ffo_ratio, 1e-12);
}

/* forecast.run --interval: a wider coverage, a wider band; a bad one refused */
static void
test_forecast_interval_command(
	CommandFixture *fixture,
	gconstpointer   data
){
	static const gchar *intervals[] = { "1sd", "80", "3sd" };
	/* a coverage other than 95 names the bounds after itself */
	static const gchar *suffixes[] = { "68_27", "80", "99_73" };
	gdouble widths[G_N_ELEMENTS(intervals)];
	g_autoptr(GError) error = NULL;
	guint i;

	(void)data;
	for (i = 0; i < G_N_ELEMENTS(intervals); i++) {
		g_autoptr(TickerCommandRequest) request = ticker_command_request_new("forecast.run");
		g_autoptr(TickerCommandResult) result = NULL;
		LqlTable *table;
		LqlRecord *last;
		g_autofree gchar *lower = g_strdup_printf("paid_lower_%s", suffixes[i]);
		g_autofree gchar *upper = g_strdup_printf("paid_upper_%s", suffixes[i]);

		ticker_command_request_set_text(request, "symbol", "KO");
		ticker_command_request_set_text(request, "metric", "dividends");
		ticker_command_request_set_text(request, "interval", intervals[i]);
		result = run(fixture, request, &error);
		g_assert_no_error(error);
		table = ticker_command_result_get_table(result);
		last = lql_table_get_row(table, lql_table_get_n_rows(table) - 1);
		g_assert_null(lql_table_find_column(table, "paid_lower"));
		widths[i] = lql_value_get_double(lql_record_get(last, upper)) -
			lql_value_get_double(lql_record_get(last, lower));
		g_assert_cmpfloat(lql_value_get_double(lql_record_get(last, lower)), >, 0.0);
		/* the forecast carries its chart, for --format png and every client */
		g_assert_nonnull(lql_table_get_chart(table));
	}
	g_assert_cmpfloat(widths[0], <, widths[1]);
	g_assert_cmpfloat(widths[1], <, widths[2]);
	{
		g_autoptr(TickerCommandRequest) request = ticker_command_request_new("forecast.run");

		ticker_command_request_set_text(request, "symbol", "KO");
		ticker_command_request_set_text(request, "interval", "4sd");
		g_assert_null(run(fixture, request, &error));
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	}
}

#define ADD(path, func) \
	g_test_add(path, CommandFixture, NULL, command_setup, func, command_teardown)

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/command/names", test_names);
	ADD("/command/conversion", test_conversion);
	ADD("/command/defaults", test_defaults_and_typed_values);
	ADD("/command/rejections", test_rejections);
	ADD("/command/required-and-unknown", test_required_and_unknown);
	ADD("/command/destructive-gate", test_destructive_gate);
	ADD("/command/async-handler", test_async_handler);
	ADD("/command/request-from-record", test_request_from_record);
	ADD("/command/describe-and-schema", test_describe_and_schema);
	ADD("/command/dividends", test_dividend_commands);
	ADD("/command/dividends-ffo", test_ffo_commands);
	ADD("/command/forecast-interval", test_forecast_interval_command);
	g_test_add_func("/command/relative-days", test_relative_days);
	g_test_add_func("/command/formatting", test_formatting);
	g_test_add_func("/command/format-width", test_format_width);
	ADD("/cli/parse", test_cli_parse);
	ADD("/cli/help", test_cli_help_text);
	ADD("/cli/group-help", test_cli_group_help);
	g_test_add_func("/cli/exit-codes", test_exit_codes);
	g_test_add_func("/docs/reference-current", test_reference_current);

	return g_test_run();
}
