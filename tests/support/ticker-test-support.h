/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-test-support.h - helpers shared by the test binaries.
 */

#ifndef TICKER_TEST_SUPPORT_H
#define TICKER_TEST_SUPPORT_H

#include <ticker.h>

G_BEGIN_DECLS

/*
 * TickerTestWait:
 * Collects one asynchronous result: pass ticker_test_wait_callback and the
 * waiter as the callback and its data, then ticker_test_wait_run().
 */
typedef struct
{
	GAsyncResult *result;
	gboolean      completed_synchronously;
	gboolean      returned;
} TickerTestWait;

void
ticker_test_wait_init(
	TickerTestWait *wait
);

void
ticker_test_wait_callback(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
);

GAsyncResult *
ticker_test_wait_run(
	TickerTestWait *wait
);

void
ticker_test_wait_clear(
	TickerTestWait *wait
);

gchar *
ticker_test_fixture_path(
	const gchar *first,
	...
) G_GNUC_NULL_TERMINATED;

gboolean
ticker_test_live(
	void
);

G_END_DECLS

#endif /* TICKER_TEST_SUPPORT_H */
