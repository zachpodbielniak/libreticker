/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-ffo.c - funds from operations of REITs (see ticker-ffo.h).
 *
 * For each symbol, one after another through the market service (so each
 * input comes from the cache or the providers, SEC EDGAR among them):
 *
 *   dividends (whole history)  -- the trailing twelve months' dividends
 *   metrics, one by one        -- net income to common, depreciation and
 *                                 amortization, impairments of real estate,
 *                                 gains on sales of real estate, diluted
 *                                 shares, capital improvements,
 *                                 straight-line rent, diluted EPS
 *   compute
 *
 * A metric that cannot be had is unknown, never zero, except the two that
 * many REITs rarely report (impairments, gains): those count as none, with
 * a note. A symbol whose dividends cannot be had is a failure.
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "../market/ticker-derived-private.h"

G_DEFINE_BOXED_TYPE(TickerFfo, ticker_ffo, ticker_ffo_ref, ticker_ffo_unref)

/* the metrics asked for, in order: where each goes, whether it is a flow
 * (a trailing year) or a level (the latest period) */
typedef enum
{
	INPUT_NET_INCOME = 0,
	INPUT_DEPRECIATION,
	INPUT_IMPAIRMENTS,
	INPUT_GAINS,
	INPUT_SHARES,
	INPUT_CAPITAL_IMPROVEMENTS,
	INPUT_STRAIGHT_LINE_RENT,
	INPUT_EPS,
	N_INPUTS
} Input;

static const struct
{
	const gchar *metric;
	const gchar *fallback;   /* asked when the first is not reported */
	gboolean     level;
} inputs[N_INPUTS] = {
	{ "net_income_common", "net_income", FALSE },
	{ "depreciation_amortization", NULL, FALSE },
	{ "real_estate_impairment", NULL, FALSE },
	{ "gain_on_real_estate_sales", NULL, FALSE },
	{ "diluted_shares", "shares_outstanding", TRUE },
	{ "capital_improvements", NULL, FALSE },
	{ "straight_line_rent", NULL, FALSE },
	{ "eps_diluted", NULL, FALSE },
};

/* ---------------------------------------------------------------------------
 * The value
 * ------------------------------------------------------------------------- */

/**
 * ticker_ffo_new:
 * @symbol: the symbol
 *
 * Returns: (transfer full): an FFO record with every figure unknown
 */
TickerFfo *
ticker_ffo_new(
	const gchar *symbol
){
	TickerFfo *self = g_new0(TickerFfo, 1);

	g_atomic_ref_count_init(&self->ref_count);
	self->symbol = g_strdup(symbol);
	self->as_of = TICKER_DAY_NONE;
	self->net_income = self->depreciation = self->impairments = self->gains = NAN;
	self->ffo = self->shares = self->ffo_per_share = NAN;
	self->capital_improvements = self->straight_line_rent = self->affo = self->affo_per_share = NAN;
	self->eps = self->dividends_ttm = NAN;
	self->eps_payout_ratio = self->ffo_payout_ratio = self->affo_payout_ratio = NAN;
	self->notes = g_new0(gchar *, 1);
	return self;
}

/**
 * ticker_ffo_ref:
 * @self: an FFO record
 *
 * Returns: (transfer full): @self
 */
TickerFfo *
ticker_ffo_ref(
	TickerFfo *self
){
	g_return_val_if_fail(self != NULL, NULL);

	g_atomic_ref_count_inc(&self->ref_count);
	return self;
}

/**
 * ticker_ffo_unref:
 * @self: an FFO record
 *
 * Drops a reference.
 */
void
ticker_ffo_unref(
	TickerFfo *self
){
	g_return_if_fail(self != NULL);

	if (!g_atomic_ref_count_dec(&self->ref_count))
		return;
	g_free(self->symbol);
	g_strfreev(self->notes);
	g_free(self);
}

static void
note(
	TickerFfo   *self,
	const gchar *text
){
	guint n = g_strv_length(self->notes);

	self->notes = g_renew(gchar *, self->notes, n + 2);
	self->notes[n] = g_strdup(text);
	self->notes[n + 1] = NULL;
}

/* @numerator over @denominator, when that means something */
static gdouble
ratio(
	gdouble numerator,
	gdouble denominator
){
	return isfinite(numerator) && isfinite(denominator) && denominator > 0 ? numerator / denominator : NAN;
}

/**
 * ticker_ffo_compute:
 * @self: an FFO record whose inputs are set (net income, depreciation,
 *   impairments, gains, shares, capital improvements, straight-line rent,
 *   EPS, dividends over the last twelve months)
 *
 * Works out FFO, AFFO, both per share, and the three payout ratios from
 * the inputs, and notes what was missing or assumed. Computing again
 * starts the notes afresh.
 */
void
ticker_ffo_compute(
	TickerFfo *self
){
	gdouble impairments;
	gdouble gains;

	g_return_if_fail(self != NULL);

	g_strfreev(self->notes);
	self->notes = g_new0(gchar *, 1);
	self->ffo = self->ffo_per_share = self->affo = self->affo_per_share = NAN;
	self->eps_payout_ratio = self->ffo_payout_ratio = self->affo_payout_ratio = NAN;

	/* FFO: net income and depreciation are needed; the rest counts as none */
	impairments = isfinite(self->impairments) ? self->impairments : 0.0;
	gains = isfinite(self->gains) ? self->gains : 0.0;
	if (!isfinite(self->net_income) || !isfinite(self->depreciation)) {
		note(self, !isfinite(self->net_income) ? "no net income reported: FFO unknown" :
			"no depreciation reported: FFO unknown");
	} else {
		if (!isfinite(self->impairments))
			note(self, "no real estate impairments reported: counted as none");
		if (!isfinite(self->gains))
			note(self, "no gains on sales of real estate reported: counted as none");
		self->ffo = self->net_income + self->depreciation + impairments - gains;
		self->ffo_per_share = ratio(self->ffo, self->shares);
		if (!isfinite(self->shares) || self->shares <= 0)
			note(self, "no share count reported: nothing per share");

		/* AFFO: what XBRL carries of what each REIT adjusts */
		self->affo = self->ffo - (isfinite(self->capital_improvements) ? self->capital_improvements : 0.0) -
			(isfinite(self->straight_line_rent) ? self->straight_line_rent : 0.0);
		if (!isfinite(self->capital_improvements))
			note(self, "AFFO without capital improvements: none reported");
		if (!isfinite(self->straight_line_rent))
			note(self, "AFFO without straight-line rent: none reported");
		self->affo_per_share = ratio(self->affo, self->shares);
	}

	/* the payout ratios: twelve months of dividends over each */
	self->eps_payout_ratio = ratio(self->dividends_ttm, self->eps);
	self->ffo_payout_ratio = ratio(self->dividends_ttm, self->ffo_per_share);
	self->affo_payout_ratio = ratio(self->dividends_ttm, self->affo_per_share);
	if (!isfinite(self->dividends_ttm) || self->dividends_ttm <= 0)
		note(self, "no dividends in the last twelve months: no payout ratios");
	else if (isfinite(self->ffo_per_share) && self->ffo_per_share <= 0)
		note(self, "FFO is negative: the dividend is not covered by it");
}

/* ---------------------------------------------------------------------------
 * Fetching
 * ------------------------------------------------------------------------- */

typedef struct
{
	GStrv              symbols;
	guint              next;
	TickerDay          today;
	TickerFetchPolicy  policy;
	GPtrArray         *results;    /* TickerFfo */
	GPtrArray         *failures;   /* gchar* */
	/* the symbol in progress */
	TickerFfo         *ffo;
	guint              input;
	gboolean           fallback;   /* the input's fallback metric is being asked */
} Job;

static void
job_free(
	gpointer data
){
	Job *job = data;

	g_strfreev(job->symbols);
	g_ptr_array_unref(job->results);
	g_ptr_array_unref(job->failures);
	g_clear_pointer(&job->ffo, ticker_ffo_unref);
	g_free(job);
}

static void next_symbol(GTask *task);
static void next_input(GTask *task);

/* the latest period's value (a level: shares) */
static gdouble
latest_value(
	TickerMetricSeries *series,
	TickerDay          *period_end
){
	const TickerMetricPoint *best = NULL;
	guint i;

	for (i = 0; i < ticker_metric_series_get_n_points(series); i++) {
		const TickerMetricPoint *point = ticker_metric_series_get_point(series, i);

		if (best == NULL || point->period_end > best->period_end)
			best = point;
	}
	if (best == NULL)
		return NAN;
	if (period_end != NULL)
		*period_end = best->period_end;
	return best->value;
}

static void
set_input(
	Job                *job,
	Input               input,
	TickerMetricSeries *series
){
	TickerDay end = TICKER_DAY_NONE;
	gdouble value = inputs[input].level ? latest_value(series, NULL) : ticker_metric_trailing_year(series);

	switch (input) {
	case INPUT_NET_INCOME:
		job->ffo->net_income = value;
		latest_value(series, &end);
		job->ffo->as_of = end;
		break;
	case INPUT_DEPRECIATION:
		job->ffo->depreciation = value;
		break;
	case INPUT_IMPAIRMENTS:
		job->ffo->impairments = value;
		break;
	case INPUT_GAINS:
		job->ffo->gains = value;
		break;
	case INPUT_SHARES:
		job->ffo->shares = value;
		break;
	case INPUT_CAPITAL_IMPROVEMENTS:
		job->ffo->capital_improvements = value;
		break;
	case INPUT_STRAIGHT_LINE_RENT:
		job->ffo->straight_line_rent = value;
		break;
	case INPUT_EPS:
		job->ffo->eps = value;
		break;
	case N_INPUTS:
		break;
	}
}

static void
input_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Job *job = g_task_get_task_data(task);
	g_autoptr(TickerMetricSeries) series = NULL;
	g_autoptr(GError) error = NULL;

	series = ticker_market_service_metric_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	/* not reported under its first name: its fallback, if it has one */
	if (series == NULL && !job->fallback && inputs[job->input].fallback != NULL) {
		job->fallback = TRUE;
		ticker_market_service_metric_async(TICKER_MARKET_SERVICE(source), job->ffo->symbol,
			inputs[job->input].fallback, job->policy, g_task_get_cancellable(task), input_done, task);
		return;
	}
	if (series != NULL)
		set_input(job, (Input)job->input, series);
	job->input++;
	job->fallback = FALSE;
	next_input(task);
}

static void
next_input(
	GTask *task
){
	Job *job = g_task_get_task_data(task);

	if (job->input < N_INPUTS) {
		ticker_market_service_metric_async(g_task_get_source_object(task), job->ffo->symbol,
			inputs[job->input].metric, job->policy, g_task_get_cancellable(task), input_done, task);
		return;
	}
	ticker_ffo_compute(job->ffo);
	g_ptr_array_add(job->results, g_steal_pointer(&job->ffo));
	next_symbol(task);
}

static void
dividends_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Job *job = g_task_get_task_data(task);
	g_autoptr(GPtrArray) dividends = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *symbol = job->symbols[job->next - 1];

	dividends = ticker_market_service_dividends_finish(TICKER_MARKET_SERVICE(source), result, &error);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	if (dividends == NULL) {
		g_ptr_array_add(job->failures, g_strdup_printf("%s: %s", symbol, error->message));
		next_symbol(task);
		return;
	}
	job->ffo = ticker_ffo_new(symbol);
	{
		g_autoptr(TickerDividendStats) stats = ticker_dividend_stats_compute(symbol, dividends, job->today, NULL, NAN);

		job->ffo->dividends_ttm = stats != NULL ? ticker_decimal_to_double(&stats->ttm) : NAN;
	}
	job->input = 0;
	job->fallback = FALSE;
	next_input(task);
}

static void
next_symbol(
	GTask *task
){
	Job *job = g_task_get_task_data(task);

	if (job->symbols[job->next] == NULL) {
		g_task_return_boolean(task, TRUE);
		g_object_unref(task);
		return;
	}
	ticker_market_service_dividends_async(g_task_get_source_object(task), job->symbols[job->next++], TICKER_DAY_NONE,
		job->today, job->policy, g_task_get_cancellable(task), dividends_done, task);
}

/**
 * ticker_ffo_fetch_async:
 * @market: the market service
 * @symbols: (array zero-terminated=1): the symbols
 * @today: the day the trailing twelve months end on; %TICKER_DAY_NONE for today
 * @policy: what may be fetched
 * @cancellable: (nullable): a cancellable
 * @callback: called when done
 * @user_data: for @callback
 *
 * Works out each symbol's FFO and AFFO from what its filings report (see
 * the file comment). Meaningful for REITs; for any other company the
 * figures exist but say little.
 */
void
ticker_ffo_fetch_async(
	TickerMarketService *market,
	const gchar * const *symbols,
	TickerDay            today,
	TickerFetchPolicy    policy,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	Job *job;
	guint i;

	g_return_if_fail(TICKER_IS_MARKET_SERVICE(market));

	task = g_task_new(market, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_ffo_fetch_async);
	job = g_new0(Job, 1);
	job->symbols = g_new0(gchar *, symbols != NULL ? g_strv_length((gchar **)symbols) + 1 : 1);
	for (i = 0; symbols != NULL && symbols[i] != NULL; i++)
		job->symbols[i] = ticker_symbol_normalize(symbols[i]);
	job->today = today != TICKER_DAY_NONE ? today : ticker_day_today();
	job->policy = policy;
	job->results = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_ffo_unref);
	job->failures = g_ptr_array_new_with_free_func(g_free);
	g_task_set_task_data(task, job, job_free);
	next_symbol(task);
}

/**
 * ticker_ffo_fetch_finish:
 * @market: the market service
 * @result: the result
 * @failures: (out) (optional) (transfer full): one message per symbol
 *   left out
 * @error: return location for an error (only cancellation)
 *
 * Returns: (transfer full) (element-type TickerFfo) (nullable): a record
 *   per symbol, in the order asked
 */
GPtrArray *
ticker_ffo_fetch_finish(
	TickerMarketService  *market,
	GAsyncResult         *result,
	GStrv                *failures,
	GError              **error
){
	Job *job;

	g_return_val_if_fail(g_task_is_valid(result, market), NULL);

	if (!g_task_propagate_boolean(G_TASK(result), error))
		return NULL;
	job = g_task_get_task_data(G_TASK(result));
	if (failures != NULL) {
		GStrvBuilder *builder = g_strv_builder_new();
		guint i;

		for (i = 0; i < job->failures->len; i++)
			g_strv_builder_add(builder, g_ptr_array_index(job->failures, i));
		*failures = g_strv_builder_end(builder);
		g_strv_builder_unref(builder);
	}
	return g_ptr_array_ref(job->results);
}
