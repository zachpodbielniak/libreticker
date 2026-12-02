/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-lql-strategy.c - strategies, backtests and projections as LQL
 * sources.
 *
 *   strategies                              every strategy and its settings
 *   backtest "A", "B", from:, to:,          each strategy month by month:
 *            initial:, monthly:             value, invested, income, cash
 *   strategy_compare "A", "B", from:, to:,  one row a strategy: growth,
 *            initial:, monthly:,            volatility, drawdown, income;
 *            target_income:, years:         with target_income:, the years
 *                                           until the projected income
 *                                           reaches it
 *   projection "A", years:, paths:, seed:,  a Monte Carlo projection, year
 *            start:, monthly:, from:        by year: percentiles of value
 *                                           and income
 *
 * Strategy names are arguments (or a list). initial: and monthly: replace
 * the strategy's own for the run. Figures are estimates (doubles).
 */

#include <math.h>
#include <string.h>

#include "ticker.h"
#include "ticker-lql-private.h"
#include "../market/ticker-market-rows-private.h"
#include "../config/ticker-yaml-private.h"

typedef enum
{
	STRATEGY_LIST = 0,
	STRATEGY_BACKTEST,
	STRATEGY_COMPARE,
	STRATEGY_PROJECTION
} StrategyKind;

static const struct {
	StrategyKind  kind;
	const gchar  *name;
	const gchar  *about;
} strategy_names[] = {
	{ STRATEGY_LIST, "strategies", "every strategy and its settings" },
	{ STRATEGY_BACKTEST, "backtest", "strategies replayed over history, month by month" },
	{ STRATEGY_COMPARE, "strategy_compare", "strategies side by side: growth, risk, income" },
	{ STRATEGY_PROJECTION, "projection", "a Monte Carlo projection of a strategy, year by year" }
};

#define TICKER_TYPE_STRATEGY_SOURCE (ticker_strategy_source_get_type())
G_DECLARE_FINAL_TYPE(TickerStrategySource, ticker_strategy_source, TICKER, STRATEGY_SOURCE, GObject)

struct _TickerStrategySource
{
	GObject parent_instance;

	StrategyKind   kind;
	TickerContext *context;   /* not owned: the context owns the environment */
};

static void ticker_strategy_source_iface_init(LqlSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerStrategySource, ticker_strategy_source, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(LQL_TYPE_SOURCE, ticker_strategy_source_iface_init))

static void
ticker_strategy_source_class_init(
	TickerStrategySourceClass *klass
){
	(void)klass;
}

static void
ticker_strategy_source_init(
	TickerStrategySource *self
){
	(void)self;
}

static const gchar *
source_get_name(
	LqlSource *source
){
	return strategy_names[TICKER_STRATEGY_SOURCE(source)->kind].name;
}

static const gchar * const percentile_names[5] = { "p10", "p25", "p50", "p75", "p90" };

static void
add_columns(
	StrategyKind  kind,
	LqlTable     *table
){
	guint i;

	switch (kind) {
	case STRATEGY_LIST:
		lql_table_add_column(table, "strategy", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "sleeves", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "rebalance", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "drip", LQL_VALUE_TYPE_BOOLEAN);
		lql_table_add_column(table, "initial", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "monthly", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "cash_yield", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "builtin", LQL_VALUE_TYPE_BOOLEAN);
		break;
	case STRATEGY_BACKTEST:
		lql_table_add_column(table, "strategy", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "date", LQL_VALUE_TYPE_TIMESTAMP);
		lql_table_add_column(table, "value", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "invested", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "income", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "cash", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "return_pct", LQL_VALUE_TYPE_DOUBLE);
		break;
	case STRATEGY_COMPARE:
		lql_table_add_column(table, "strategy", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "from", LQL_VALUE_TYPE_TIMESTAMP);
		lql_table_add_column(table, "to", LQL_VALUE_TYPE_TIMESTAMP);
		lql_table_add_column(table, "final_value", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "invested", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "cagr", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "volatility", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "max_drawdown", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "income_total", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "income_last_year", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "income_yield", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "years_to_target", LQL_VALUE_TYPE_INT);
		lql_table_add_column(table, "years_to_target_p10", LQL_VALUE_TYPE_INT);
		lql_table_add_column(table, "issues", LQL_VALUE_TYPE_STRING);
		break;
	case STRATEGY_PROJECTION:
		lql_table_add_column(table, "strategy", LQL_VALUE_TYPE_STRING);
		lql_table_add_column(table, "year", LQL_VALUE_TYPE_INT);
		for (i = 0; i < 5; i++) {
			g_autofree gchar *name = g_strdup_printf("value_%s", percentile_names[i]);

			lql_table_add_column(table, name, LQL_VALUE_TYPE_DOUBLE);
		}
		for (i = 0; i < 5; i++) {
			g_autofree gchar *name = g_strdup_printf("income_%s", percentile_names[i]);

			lql_table_add_column(table, name, LQL_VALUE_TYPE_DOUBLE);
		}
		lql_table_add_column(table, "invested", LQL_VALUE_TYPE_DOUBLE);
		lql_table_add_column(table, "depleted", LQL_VALUE_TYPE_DOUBLE);
		break;
	}
}

static GPtrArray *
source_get_columns(
	LqlSource *source
){
	g_autoptr(LqlTable) table = lql_table_new();
	GPtrArray *columns;
	guint i;

	add_columns(TICKER_STRATEGY_SOURCE(source)->kind, table);
	columns = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);
	for (i = 0; i < lql_table_get_n_columns(table); i++)
		g_ptr_array_add(columns, lql_column_ref(lql_table_get_column(table, i)));
	return columns;
}

static GPtrArray *
source_get_parameters(
	LqlSource *source
){
	StrategyKind kind = TICKER_STRATEGY_SOURCE(source)->kind;
	GPtrArray *params = g_ptr_array_new_with_free_func((GDestroyNotify)lql_column_unref);

	if (kind == STRATEGY_LIST)
		return params;
	g_ptr_array_add(params, lql_column_new("from", LQL_VALUE_TYPE_STRING,
		"The backtest's first day (default: when every sleeve can buy)"));
	g_ptr_array_add(params, lql_column_new("to", LQL_VALUE_TYPE_STRING, "The backtest's last day (default: today)"));
	g_ptr_array_add(params, lql_column_new("initial", LQL_VALUE_TYPE_DOUBLE, "What goes in at the start"));
	g_ptr_array_add(params, lql_column_new("monthly", LQL_VALUE_TYPE_DOUBLE,
		"What goes in every month (negative: comes out)"));
	if (kind == STRATEGY_COMPARE) {
		g_ptr_array_add(params, lql_column_new("target_income", LQL_VALUE_TYPE_DOUBLE,
			"A yearly income: the years until the projection reaches it"));
		g_ptr_array_add(params, lql_column_new("years", LQL_VALUE_TYPE_INT, "How far to project (default 30)"));
	}
	if (kind == STRATEGY_PROJECTION) {
		g_ptr_array_add(params, lql_column_new("years", LQL_VALUE_TYPE_INT, "How many years (default 30)"));
		g_ptr_array_add(params, lql_column_new("paths", LQL_VALUE_TYPE_INT, "How many paths (default 1000)"));
		g_ptr_array_add(params, lql_column_new("seed", LQL_VALUE_TYPE_INT, "The random seed (default 42)"));
		g_ptr_array_add(params, lql_column_new("start", LQL_VALUE_TYPE_DOUBLE,
			"What the paths start with (default: the strategy's initial)"));
	}
	return params;
}

/* ---------------------------------------------------------------------------
 * Parameters
 * ------------------------------------------------------------------------- */

static gboolean
day_param(
	LqlFetchRequest  *request,
	const gchar      *name,
	TickerDay        *out,
	GError          **error
){
	LqlValue *value = lql_fetch_request_get_param(request, name);

	*out = TICKER_DAY_NONE;
	if (value == NULL || lql_value_is_null(value))
		return TRUE;
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_TIMESTAMP) {
		*out = ticker_day_from_unix_usec(lql_value_get_timestamp(value));
		return TRUE;
	}
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING) {
		*out = ticker_day_parse_relative(lql_value_get_string(value), ticker_day_today(), NULL);
		if (*out != TICKER_DAY_NONE)
			return TRUE;
	}
	g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s: must be a date, e.g. \"2016-01-01\" or \"-10y\"",
		name);
	return FALSE;
}

/* a number parameter; FALSE (with an error) when present but not a number */
static gboolean
number_param(
	LqlFetchRequest  *request,
	const gchar      *name,
	gdouble          *out,
	gboolean         *given,
	GError          **error
){
	LqlValue *value = lql_fetch_request_get_param(request, name);

	*given = FALSE;
	if (value == NULL || lql_value_is_null(value))
		return TRUE;
	switch (lql_value_get_value_type(value)) {
	case LQL_VALUE_TYPE_INT:
		*out = (gdouble)lql_value_get_int(value);
		break;
	case LQL_VALUE_TYPE_DOUBLE:
		*out = lql_value_get_double(value);
		break;
	default:
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s: must be a number", name);
		return FALSE;
	}
	if (!isfinite(*out)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s: must be a number", name);
		return FALSE;
	}
	*given = TRUE;
	return TRUE;
}

/* the names in the arguments (strings, or lists of them) */
static gboolean
add_names(
	GPtrArray  *names,
	LqlValue   *value,
	GError    **error
){
	guint i;

	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_ARRAY) {
		GPtrArray *items = lql_value_get_array(value);

		for (i = 0; i < items->len; i++)
			if (!add_names(names, g_ptr_array_index(items, i), error))
				return FALSE;
		return TRUE;
	}
	if (lql_value_get_value_type(value) != LQL_VALUE_TYPE_STRING) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"strategies are named by strings, e.g. backtest \"30-30-30-10\", \"sp500\"");
		return FALSE;
	}
	if (*lql_value_get_string(value) != '\0')
		g_ptr_array_add(names, g_strdup(lql_value_get_string(value)));
	return TRUE;
}

/* ---------------------------------------------------------------------------
 * Running
 * ------------------------------------------------------------------------- */

typedef struct
{
	StrategyKind  kind;
	LqlTable     *table;
	GPtrArray    *strategies;   /* TickerStrategy, as run */
	GPtrArray    *backtests;    /* TickerBacktest, in step (NULL: failed) */
	GPtrArray    *failures;     /* why each failed, in step (NULL: ran) */
	guint         next;
	TickerDay     from;
	TickerDay     to;
	gdouble       target_income;
	gboolean      has_target;
	gdouble       start;
	gboolean      has_start;
	guint         years;
	guint         paths;
	guint32       seed;
} Job;

static void
job_free(
	gpointer data
){
	Job *job = data;

	g_clear_pointer(&job->table, lql_table_unref);
	g_ptr_array_unref(job->strategies);
	g_ptr_array_unref(job->backtests);
	g_ptr_array_unref(job->failures);
	g_free(job);
}

static void
backtest_free(
	gpointer data
){
	if (data != NULL)
		ticker_backtest_unref(data);
}

static LqlValue *
maybe(
	gdouble value
){
	return isfinite(value) ? lql_value_new_double(value) : lql_value_new_null();
}

/* a strategy's projection, or NULL with an error */
static TickerProjection *
project(
	Job                  *job,
	TickerStrategy       *strategy,
	const TickerBacktest *backtest,
	GError              **error
){
	return ticker_projection_run(backtest, job->has_start ? job->start : strategy->initial, strategy->monthly,
		job->years, job->paths, job->seed, error);
}

static gboolean
rows(
	Job     *job,
	GError **error
){
	guint i;
	guint j;

	for (i = 0; i < job->backtests->len; i++) {
		TickerBacktest *backtest = g_ptr_array_index(job->backtests, i);
		TickerStrategy *strategy = g_ptr_array_index(job->strategies, i);

		/* a comparison shows a strategy that could not run, and why */
		if (backtest == NULL) {
			LqlRecord *row = lql_record_new();

			for (j = 0; j < lql_table_get_n_columns(job->table); j++)
				lql_record_take(row, lql_column_get_name(lql_table_get_column(job->table, j)), lql_value_new_null());
			lql_record_take(row, "strategy", lql_value_new_string(strategy->name));
			lql_record_take(row, "issues", lql_value_new_string(g_ptr_array_index(job->failures, i)));
			lql_table_take_row(job->table, row);
			continue;
		}
		if (job->kind == STRATEGY_BACKTEST) {
			for (j = 0; j < backtest->points->len; j++) {
				TickerBacktestPoint *point = &g_array_index(backtest->points, TickerBacktestPoint, j);
				LqlRecord *row = lql_record_new();

				lql_record_take(row, "strategy", lql_value_new_string(backtest->strategy));
				lql_record_take(row, "date", ticker_rows_day(point->day));
				lql_record_take(row, "value", maybe(point->value));
				lql_record_take(row, "invested", maybe(point->invested));
				lql_record_take(row, "income", maybe(point->income));
				lql_record_take(row, "cash", maybe(point->cash));
				lql_record_take(row, "return_pct", maybe(point->return_pct));
				lql_table_take_row(job->table, row);
			}
		} else if (job->kind == STRATEGY_COMPARE) {
			LqlRecord *row = lql_record_new();
			g_autofree gchar *issues = NULL;
			g_autoptr(TickerProjection) projection = NULL;

			g_ptr_array_add(backtest->issues, NULL);
			issues = g_strjoinv("; ", (gchar **)backtest->issues->pdata);
			g_ptr_array_remove_index(backtest->issues, backtest->issues->len - 1);
			if (job->has_target) {
				GError *cause = NULL;

				projection = project(job, strategy, backtest, &cause);
				/* too little history to project from is shown, not fatal */
				if (projection == NULL) {
					g_autofree gchar *more = g_strdup_printf("%s%s%s", issues, *issues != '\0' ? "; " : "",
						cause->message);

					g_free(issues);
					issues = g_steal_pointer(&more);
					g_error_free(cause);
				}
			}
			lql_record_take(row, "strategy", lql_value_new_string(backtest->strategy));
			lql_record_take(row, "from", ticker_rows_day(backtest->from));
			lql_record_take(row, "to", ticker_rows_day(backtest->to));
			lql_record_take(row, "final_value", maybe(backtest->final_value));
			lql_record_take(row, "invested", maybe(backtest->invested));
			lql_record_take(row, "cagr", maybe(backtest->cagr));
			lql_record_take(row, "volatility", maybe(backtest->volatility));
			lql_record_take(row, "max_drawdown", maybe(backtest->max_drawdown));
			lql_record_take(row, "income_total", maybe(backtest->income_total));
			lql_record_take(row, "income_last_year", maybe(backtest->income_last_year));
			lql_record_take(row, "income_yield", maybe(backtest->income_yield));
			if (projection != NULL) {
				guint median = ticker_projection_year_reaching(projection, job->target_income, 50);
				guint likely = ticker_projection_year_reaching(projection, job->target_income, 10);

				lql_record_take(row, "years_to_target", median > 0 ? lql_value_new_int(median) : lql_value_new_null());
				lql_record_take(row, "years_to_target_p10", likely > 0 ? lql_value_new_int(likely) :
					lql_value_new_null());
			} else {
				lql_record_take(row, "years_to_target", lql_value_new_null());
				lql_record_take(row, "years_to_target_p10", lql_value_new_null());
			}
			lql_record_take(row, "issues", *issues != '\0' ? lql_value_new_string(issues) : lql_value_new_null());
			lql_table_take_row(job->table, row);
		} else if (job->kind == STRATEGY_PROJECTION) {
			g_autoptr(TickerProjection) projection = project(job, strategy, backtest, error);

			if (projection == NULL)
				return FALSE;
			for (j = 0; j < projection->years->len; j++) {
				TickerProjectionYear *year = &g_array_index(projection->years, TickerProjectionYear, j);
				LqlRecord *row = lql_record_new();
				guint k;

				lql_record_take(row, "strategy", lql_value_new_string(projection->strategy));
				lql_record_take(row, "year", lql_value_new_int(year->year));
				for (k = 0; k < 5; k++) {
					g_autofree gchar *value = g_strdup_printf("value_%s", percentile_names[k]);
					g_autofree gchar *income = g_strdup_printf("income_%s", percentile_names[k]);

					lql_record_take(row, value, maybe(year->value[k]));
					lql_record_take(row, income, maybe(year->income[k]));
				}
				lql_record_take(row, "invested", maybe(year->invested));
				lql_record_take(row, "depleted", maybe(year->depleted));
				lql_table_take_row(job->table, row);
			}
		}
	}
	return TRUE;
}

static void run_next(GTask *task);

static void
backtested(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	Job *job = g_task_get_task_data(task);
	TickerBacktest *backtest;
	GError *error = NULL;

	backtest = ticker_backtest_finish(TICKER_MARKET_SERVICE(source), result, &error);
	/* one strategy that cannot run fails a backtest or a projection; a
	 * comparison shows it with the reason */
	if (backtest == NULL && (job->kind != STRATEGY_COMPARE ||
	                         g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_ptr_array_add(job->backtests, backtest);
	g_ptr_array_add(job->failures, error != NULL ? g_strdup(error->message) : NULL);
	g_clear_error(&error);
	run_next(task);
}

/* the next strategy's backtest, or the rows once all are in */
static void
run_next(
	GTask *task
){
	TickerStrategySource *self = TICKER_STRATEGY_SOURCE(g_task_get_source_object(task));
	Job *job = g_task_get_task_data(task);
	GError *error = NULL;

	if (job->next < job->strategies->len) {
		TickerStrategy *strategy = g_ptr_array_index(job->strategies, job->next++);

		ticker_backtest_async(ticker_context_get_market(self->context), ticker_context_get_collections(self->context),
			strategy, job->from, job->to, TICKER_FETCH_CACHED, g_task_get_cancellable(task), backtested, task);
		return;
	}
	if (!rows(job, &error))
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
	g_object_unref(task);
}

/* @strategy with initial: and monthly: applied (a copy when changed) */
static TickerStrategy *
with_overrides(
	TickerStrategy  *strategy,
	LqlFetchRequest *request,
	GError         **error
){
	g_autofree gchar *yaml = NULL;
	TickerStrategy *copy;
	gdouble initial = 0;
	gdouble monthly = 0;
	gboolean has_initial;
	gboolean has_monthly;

	if (!number_param(request, "initial", &initial, &has_initial, error) ||
	    !number_param(request, "monthly", &monthly, &has_monthly, error))
		return NULL;
	if (!has_initial && !has_monthly)
		return ticker_strategy_ref(strategy);
	if (has_initial && initial < 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "initial: must be 0 or more");
		return NULL;
	}
	yaml = ticker_strategy_to_yaml(strategy);
	copy = ticker_strategy_new_from_yaml(yaml, strategy->origin, error);
	if (copy == NULL)
		return NULL;
	if (has_initial)
		copy->initial = initial;
	if (has_monthly)
		copy->monthly = monthly;
	return copy;
}

static void
source_fetch_async(
	LqlSource           *source,
	LqlFetchRequest     *request,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerStrategySource *self = TICKER_STRATEGY_SOURCE(source);
	g_autoptr(GTask) task = NULL;
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	Job *job;
	GError *error = NULL;
	gdouble number;
	gboolean given;
	guint i;

	task = g_task_new(source, cancellable, callback, user_data);
	job = g_new0(Job, 1);
	job->kind = self->kind;
	job->table = lql_table_new();
	job->strategies = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_strategy_unref);
	job->backtests = g_ptr_array_new_with_free_func(backtest_free);
	job->failures = g_ptr_array_new_with_free_func(g_free);
	job->years = 30;
	job->paths = 1000;
	job->seed = 42;
	g_task_set_task_data(task, job, job_free);
	add_columns(self->kind, job->table);

	if (self->kind == STRATEGY_LIST) {
		g_autoptr(GPtrArray) all = ticker_context_list_strategies(self->context);

		for (i = 0; i < all->len; i++) {
			TickerStrategy *strategy = g_ptr_array_index(all, i);
			LqlRecord *row = lql_record_new();
			g_autoptr(GString) sleeves = g_string_new(NULL);
			guint j;

			for (j = 0; j < strategy->targets->len; j++) {
				TickerTarget *target = g_ptr_array_index(strategy->targets, j);

				g_string_append_printf(sleeves, "%s%s %g%%", j > 0 ? ", " : "", target->sleeve, target->weight * 100);
			}
			lql_record_take(row, "strategy", lql_value_new_string(strategy->name));
			lql_record_take(row, "label", ticker_rows_string(strategy->label));
			lql_record_take(row, "sleeves", lql_value_new_string(sleeves->str));
			lql_record_take(row, "rebalance", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_REBALANCE,
				strategy->rebalance)));
			lql_record_take(row, "drip", lql_value_new_boolean(strategy->drip));
			lql_record_take(row, "initial", lql_value_new_double(strategy->initial));
			lql_record_take(row, "monthly", lql_value_new_double(strategy->monthly));
			lql_record_take(row, "cash_yield", lql_value_new_double(strategy->cash_yield));
			lql_record_take(row, "builtin", lql_value_new_boolean(strategy->builtin));
			lql_table_take_row(job->table, row);
		}
		g_task_return_pointer(task, g_steal_pointer(&job->table), (GDestroyNotify)lql_table_unref);
		return;
	}

	/* the strategies, with initial: and monthly: applied */
	for (i = 0; i < lql_fetch_request_get_n_args(request); i++)
		if (!add_names(names, lql_fetch_request_get_arg(request, i), &error))
			goto fail;
	if (names->len == 0) {
		g_set_error(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "%s needs a strategy: %s \"30-30-30-10\"",
			strategy_names[self->kind].name, strategy_names[self->kind].name);
		goto fail;
	}
	if (self->kind == STRATEGY_PROJECTION && names->len > 1) {
		g_set_error_literal(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "projection takes one strategy");
		goto fail;
	}
	for (i = 0; i < names->len; i++) {
		g_autoptr(TickerStrategy) found = ticker_context_find_strategy(self->context, g_ptr_array_index(names, i),
			&error);
		TickerStrategy *strategy;

		if (found == NULL)
			goto fail;
		strategy = with_overrides(found, request, &error);
		if (strategy == NULL)
			goto fail;
		g_ptr_array_add(job->strategies, strategy);
	}

	/* the window and the projection's settings */
	if (!day_param(request, "from", &job->from, &error) || !day_param(request, "to", &job->to, &error))
		goto fail;
	if (!number_param(request, "target_income", &job->target_income, &job->has_target, &error) ||
	    !number_param(request, "start", &job->start, &job->has_start, &error))
		goto fail;
	if (!number_param(request, "years", &number, &given, &error))
		goto fail;
	if (given) {
		if (number < 1 || number > 100) {
			g_set_error_literal(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "years: 1 to 100");
			goto fail;
		}
		job->years = (guint)number;
	}
	if (!number_param(request, "paths", &number, &given, &error))
		goto fail;
	if (given) {
		if (number < 10 || number > 100000) {
			g_set_error_literal(&error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "paths: 10 to 100000");
			goto fail;
		}
		job->paths = (guint)number;
	}
	if (!number_param(request, "seed", &number, &given, &error))
		goto fail;
	if (given)
		job->seed = (guint32)(gint64)number;

	run_next(g_steal_pointer(&task));
	return;

fail:
	g_task_return_error(task, error);
}

static LqlTable *
source_fetch_finish(
	LqlSource     *source,
	GAsyncResult  *result,
	GError       **error
){
	(void)source;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static gchar *
source_explain(
	LqlSource       *source,
	LqlFetchRequest *request
){
	(void)request;
	return g_strdup_printf("libreticker %s (%s)", strategy_names[TICKER_STRATEGY_SOURCE(source)->kind].name,
		strategy_names[TICKER_STRATEGY_SOURCE(source)->kind].about);
}

static void
ticker_strategy_source_iface_init(
	LqlSourceInterface *iface
){
	iface->get_name = source_get_name;
	iface->get_columns = source_get_columns;
	iface->get_parameters = source_get_parameters;
	iface->explain = source_explain;
	iface->fetch_async = source_fetch_async;
	iface->fetch_finish = source_fetch_finish;
}

gboolean
ticker_lql_register_strategies(
	TickerContext   *context,
	LqlEnvironment  *environment,
	GError         **error
){
	guint i;

	for (i = 0; i < G_N_ELEMENTS(strategy_names); i++) {
		g_autoptr(TickerStrategySource) source = g_object_new(TICKER_TYPE_STRATEGY_SOURCE, NULL);

		source->kind = strategy_names[i].kind;
		source->context = context;
		if (!lql_environment_register_source_command(environment, strategy_names[i].name, LQL_SOURCE(source),
				error))
			return FALSE;
	}
	return TRUE;
}
