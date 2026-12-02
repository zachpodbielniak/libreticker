/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-version.c - version macros, run-time version and the error domain.
 */

#include <ticker.h>

/* the run-time version matches the headers the test was compiled with */
static void
test_version_matches(
	void
){
	g_assert_cmpstr(ticker_version_string(), ==, TICKER_VERSION_STRING);
	g_assert_true(TICKER_CHECK_VERSION(0, 0, 0));
	g_assert_true(TICKER_CHECK_VERSION(TICKER_MAJOR_VERSION,
		TICKER_MINOR_VERSION, TICKER_MICRO_VERSION));
	g_assert_false(TICKER_CHECK_VERSION(TICKER_MAJOR_VERSION + 1, 0, 0));
	g_assert_nonnull(ticker_version_git_sha());
}

/* every code has a nick; a foreign code does not crash */
static void
test_error_nicks(
	void
){
	g_assert_cmpstr(ticker_error_code_nick(TICKER_ERROR_NOT_FOUND), ==, "not-found");
	g_assert_cmpstr(ticker_error_code_nick(TICKER_ERROR_CONFIG), ==, "config");
	g_assert_cmpstr(ticker_error_code_nick(9999), ==, "unknown");
	g_assert_cmpstr(ticker_error_code_nick(-1), ==, "unknown");
}

/* only transient failures are retryable */
static void
test_error_retryable(
	void
){
	g_autoptr(GError) rate = NULL;
	g_autoptr(GError) parse = NULL;
	g_autoptr(GError) timeout = NULL;

	rate = g_error_new_literal(TICKER_ERROR, TICKER_ERROR_RATE_LIMITED, "429");
	parse = g_error_new_literal(TICKER_ERROR, TICKER_ERROR_PARSE, "bad");
	timeout = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "slow");

	g_assert_true(ticker_error_is_retryable(rate));
	g_assert_false(ticker_error_is_retryable(parse));
	g_assert_true(ticker_error_is_retryable(timeout));
	g_assert_false(ticker_error_is_retryable(NULL));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/version/matches", test_version_matches);
	g_test_add_func("/error/nicks", test_error_nicks);
	g_test_add_func("/error/retryable", test_error_retryable);

	return g_test_run();
}
