/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-test-support.c - helpers shared by the test binaries.
 */

#include <stdarg.h>

#include "ticker-test-support.h"

void
ticker_test_wait_init(
	TickerTestWait *wait
){
	wait->result = NULL;
	wait->completed_synchronously = FALSE;
	wait->returned = FALSE;
}

/* records the result; flags a callback that ran before the call returned */
void
ticker_test_wait_callback(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	TickerTestWait *wait;

	(void)source;
	wait = user_data;
	g_assert_null(wait->result);
	wait->result = g_object_ref(result);
	if (!wait->returned)
		wait->completed_synchronously = TRUE;
}

/*
 * ticker_test_wait_run:
 * Marks the _async call as returned, iterates the thread-default context
 * until the callback ran, and asserts it did not run synchronously: the
 * GIO async contract every libticker operation keeps.
 */
GAsyncResult *
ticker_test_wait_run(
	TickerTestWait *wait
){
	GMainContext *context;

	wait->returned = TRUE;
	context = g_main_context_get_thread_default();
	while (wait->result == NULL)
		g_main_context_iteration(context, TRUE);
	g_assert_false(wait->completed_synchronously);
	return wait->result;
}

void
ticker_test_wait_clear(
	TickerTestWait *wait
){
	g_clear_object(&wait->result);
	ticker_test_wait_init(wait);
}

/* a path under tests/fixtures */
gchar *
ticker_test_fixture_path(
	const gchar *first,
	...
){
	GPtrArray *parts;
	const gchar *part;
	gchar *path;
	va_list args;

	parts = g_ptr_array_new();
	g_ptr_array_add(parts, (gpointer)TICKER_TEST_SRCDIR);
	g_ptr_array_add(parts, (gpointer)"fixtures");
	va_start(args, first);
	for (part = first; part != NULL; part = va_arg(args, const gchar *))
		g_ptr_array_add(parts, (gpointer)part);
	va_end(args);
	g_ptr_array_add(parts, NULL);
	path = g_build_filenamev((gchar **)parts->pdata);
	g_ptr_array_free(parts, TRUE);
	return path;
}

/* whether opt-in live tests should run */
gboolean
ticker_test_live(
	void
){
	return g_strcmp0(g_getenv("TICKER_TEST_LIVE"), "1") == 0;
}
