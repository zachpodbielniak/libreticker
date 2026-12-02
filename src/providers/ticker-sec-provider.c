/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-sec-provider.c - SEC EDGAR: what US companies report, free and
 * official. EDGAR asks every client to name a contact in its User-Agent
 * ("libreticker you@example.com"); without one the provider refuses
 * before sending anything.
 *
 *   GET https://www.sec.gov/files/company_tickers.json
 *       {"0": {"cik_str": 21344, "ticker": "KO", "title": "COCA COLA CO"}, ...}
 *       read once: symbol -> CIK, and the search index
 *   GET /api/xbrl/companyconcept/CIK0000021344/us-gaap/EarningsPerShareDiluted.json
 *       {"units": {"USD/shares": [{start, end, val, fy, fp, form, filed}, ...]}}
 *   GET /submissions/CIK0000021344.json
 *       {name, sicDescription, exchanges, website, ...}
 *
 * A metric is read from every XBRL concept that has carried it (revenue
 * was "Revenues" before 2018 and "RevenueFromContractWithCustomer..."
 * after) and the periods merged. Of each fact only full years (330-400
 * days, "FY") and quarters (80-100 days, "Q1".."Q4") are kept; a period
 * reported again in a later filing (as a comparative, or restated) keeps
 * the latest filing's value. fiscal_year is the calendar year the period
 * ends in.
 */

#include <string.h>

#include "ticker.h"
#include "../provider/ticker-http-provider-private.h"

#define SEC_BASE_URL     "https://data.sec.gov"
#define SEC_TICKERS_URL  "https://www.sec.gov/files/company_tickers.json"

typedef struct
{
	gint64  cik;
	gchar  *ticker;
	gchar  *title;
} Company;

struct _TickerSecProvider
{
	TickerHttpProvider parent_instance;

	GHashTable *companies;    /* TICKER -> Company; NULL until loaded */
	GPtrArray  *waiting;      /* GTask waiting for it */
	gboolean    loading;
};

static void ticker_sec_provider_iface_init(TickerProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TickerSecProvider, ticker_sec_provider, TICKER_TYPE_HTTP_PROVIDER,
	G_IMPLEMENT_INTERFACE(TICKER_TYPE_PROVIDER, ticker_sec_provider_iface_init))

/* the concepts each metric has been reported under, newest first */
static const struct {
	const gchar *metric;
	const gchar *concepts[4];
} metric_concepts[] = {
	{ "eps_diluted", { "us-gaap/EarningsPerShareDiluted", NULL } },
	{ "eps_basic", { "us-gaap/EarningsPerShareBasic", NULL } },
	{ "revenue", { "us-gaap/RevenueFromContractWithCustomerExcludingAssessedTax", "us-gaap/Revenues",
		"us-gaap/SalesRevenueNet", NULL } },
	{ "net_income", { "us-gaap/NetIncomeLoss", NULL } },
	{ "dividends_per_share", { "us-gaap/CommonStockDividendsPerShareDeclared",
		"us-gaap/CommonStockDividendsPerShareCashPaid", NULL } },
	{ "operating_cash_flow", { "us-gaap/NetCashProvidedByUsedInOperatingActivities", NULL } },
	{ "capital_expenditure", { "us-gaap/PaymentsToAcquirePropertyPlantAndEquipment", NULL } },
	{ "shares_outstanding", { "dei/EntityCommonStockSharesOutstanding", NULL } },
	/* the inputs of a REIT's FFO and AFFO (ticker-ffo.c) */
	{ "net_income_common", { "us-gaap/NetIncomeLossAvailableToCommonStockholdersBasic", NULL } },
	{ "depreciation_amortization", { "us-gaap/DepreciationDepletionAndAmortization",
		"us-gaap/DepreciationAmortizationAndAccretionNet", "us-gaap/DepreciationAndAmortization", NULL } },
	{ "real_estate_impairment", { "us-gaap/ImpairmentOfRealEstate", NULL } },
	{ "gain_on_real_estate_sales", { "us-gaap/GainsLossesOnSalesOfInvestmentRealEstate",
		"us-gaap/GainLossOnSaleOfPropertiesNetOfApplicableIncomeTaxes", "us-gaap/GainLossOnDispositionOfAssets1",
		NULL } },
	{ "diluted_shares", { "us-gaap/WeightedAverageNumberOfDilutedSharesOutstanding", NULL } },
	{ "capital_improvements", { "us-gaap/PaymentsForCapitalImprovements", NULL } },
	{ "straight_line_rent", { "us-gaap/StraightLineRent", NULL } }
};

static void
company_free(
	gpointer data
){
	Company *company;

	company = data;
	g_free(company->ticker);
	g_free(company->title);
	g_free(company);
}

/* ---------------------------------------------------------------------------
 * Jobs
 * ------------------------------------------------------------------------- */

typedef enum
{
	JOB_PROFILE,
	JOB_METRIC,
	JOB_SEARCH
} JobKind;

typedef struct
{
	JobKind             kind;
	TickerHttpCall     *call;
	gint64              cik;
	guint               concept;     /* metric: the next concept to read */
	guint               metric;      /* metric: index in metric_concepts */
	TickerMetricSeries *series;      /* metric: what has been read */
} Job;

static void
job_free(
	gpointer data
){
	Job *job;

	job = data;
	ticker_http_call_free(job->call);
	g_clear_pointer(&job->series, ticker_metric_series_unref);
	g_free(job);
}

static void job_run(GTask *task);

/* EDGAR's contact rule: a User-Agent with an e-mail address */
static gboolean
user_agent_ok(
	TickerSecProvider  *self,
	GError            **error
){
	g_autofree gchar *agent = NULL;

	g_object_get(self, "user-agent", &agent, NULL);
	if (agent != NULL && strchr(agent, '@') != NULL)
		return TRUE;
	g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_AUTH,
		"sec: EDGAR asks for a contact: set user_agent: \"libreticker you@example.com\" in config.yaml");
	return FALSE;
}

/* where the ticker map lives: www.sec.gov, or beside a test server */
static gchar *
tickers_url(
	TickerSecProvider *self
){
	const gchar *base;

	base = ticker_http_provider_get_base_url(TICKER_HTTP_PROVIDER(self));
	if (base == NULL || strcmp(base, SEC_BASE_URL) == 0)
		return g_strdup(SEC_TICKERS_URL);
	return g_strconcat(base, "/files/company_tickers.json", NULL);
}

/* SEC writes share classes with a dash: BRK-B */
static gchar *
sec_ticker(
	const gchar *symbol
){
	gchar *out;

	out = g_ascii_strup(symbol, -1);
	g_strdelimit(out, ".", '-');
	return out;
}

static void
tickers_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	TickerSecProvider *self;
	g_autoptr(GBytes) body = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GPtrArray) waiting = NULL;
	GError *error;
	guint i;

	(void)user_data;
	self = TICKER_SEC_PROVIDER(source);
	error = NULL;
	self->loading = FALSE;
	waiting = g_steal_pointer(&self->waiting);
	self->waiting = g_ptr_array_new();
	body = ticker_http_provider_get_finish(TICKER_HTTP_PROVIDER(self), result, &error);
	if (body != NULL)
		root = ticker_json_parse(body, "sec", &error);
	if (root != NULL && ticker_json_object(root) == NULL)
		g_set_error_literal(&error, TICKER_ERROR, TICKER_ERROR_PARSE, "sec: the ticker list is not an object");
	if (error == NULL) {
		g_autoptr(GList) members = json_object_get_members(ticker_json_object(root));
		GList *l;

		self->companies = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, company_free);
		for (l = members; l != NULL; l = l->next) {
			JsonObject *entry = ticker_json_get_object(ticker_json_object(root), l->data);
			const gchar *ticker = ticker_json_get_string(entry, "ticker");
			Company *company;
			gint64 cik;

			if (ticker == NULL || !ticker_json_get_int(entry, "cik_str", &cik) || cik <= 0)
				continue;
			company = g_new0(Company, 1);
			company->cik = cik;
			company->ticker = g_ascii_strup(ticker, -1);
			company->title = g_strdup(ticker_json_get_string(entry, "title"));
			/* the first listing of a ticker wins (the list is by size) */
			if (!g_hash_table_contains(self->companies, company->ticker))
				g_hash_table_insert(self->companies, company->ticker, company);
			else
				company_free(company);
		}
	}
	/* hand on to every waiting job, or fail them all (and retry next time) */
	for (i = 0; i < waiting->len; i++) {
		GTask *task = g_ptr_array_index(waiting, i);

		if (error != NULL) {
			g_task_return_error(task, g_error_copy(error));
			g_object_unref(task);
		} else {
			job_run(task);
		}
	}
	g_clear_error(&error);
}

/* runs @task once the ticker map is loaded */
static void
with_companies(
	TickerSecProvider *self,
	GTask             *task
){
	g_autofree gchar *url = NULL;

	if (self->companies != NULL) {
		job_run(task);
		return;
	}
	g_ptr_array_add(self->waiting, task);
	if (self->loading)
		return;
	self->loading = TRUE;
	url = tickers_url(self);
	/* the map is shared: it is not cancelled with the first job */
	ticker_http_provider_get_async(TICKER_HTTP_PROVIDER(self), url, NULL, tickers_done, NULL);
}

static void
start(
	TickerSecProvider   *self,
	JobKind              kind,
	TickerHttpCall      *call,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *task;
	Job *job;
	GError *error = NULL;

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, ticker_http_provider_run);
	job = g_new0(Job, 1);
	job->kind = kind;
	job->call = call;
	g_task_set_task_data(task, job, job_free);
	if (!user_agent_ok(self, &error)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	with_companies(self, task);
}

/* ---------------------------------------------------------------------------
 * Answers
 * ------------------------------------------------------------------------- */

static gpointer
parse_profile(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	TickerProfile *profile;
	JsonObject *object;
	JsonArray *exchanges;
	JsonObject *business;
	g_autofree gchar *cik = NULL;
	gint64 number;

	(void)self;
	root = ticker_json_parse(body, "sec", error);
	if (root == NULL)
		return NULL;
	object = ticker_json_object(root);
	if (ticker_json_get_string(object, "name") == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "sec has no filer for %s", call->symbol);
		return NULL;
	}
	profile = ticker_profile_new(call->symbol, TICKER_INSTRUMENT_KIND_EQUITY);
	ticker_profile_set_string(profile, "name", ticker_json_get_string(object, "name"));
	ticker_profile_set_string(profile, "industry", ticker_json_get_string(object, "sicDescription"));
	exchanges = ticker_json_get_array(object, "exchanges");
	if (exchanges != NULL && json_array_get_length(exchanges) > 0 &&
	    JSON_NODE_HOLDS_VALUE(json_array_get_element(exchanges, 0)))
		ticker_profile_set_string(profile, "exchange", json_array_get_string_element(exchanges, 0));
	ticker_profile_set_string(profile, "website", ticker_json_get_string(object, "website"));
	ticker_profile_set_string(profile, "description", ticker_json_get_string(object, "description"));
	business = ticker_json_get_object(ticker_json_get_object(object, "addresses"), "business");
	ticker_profile_set_string(profile, "country", ticker_json_get_string(business, "stateOrCountryDescription"));
	if (ticker_json_get_int(object, "cik", &number) || (ticker_json_get_string(object, "cik") != NULL &&
	    g_ascii_string_to_signed(ticker_json_get_string(object, "cik"), 10, 1, G_MAXINT64, &number, NULL))) {
		cik = g_strdup_printf("%010" G_GINT64_FORMAT, number);
		ticker_profile_set_string(profile, "cik", cik);
	}
	ticker_profile_set_string(profile, "currency", "USD");
	ticker_profile_set_string(profile, "provider", "sec");
	return profile;
}

/* adds one concept's facts to @series (full years and quarters only) */
static gboolean
read_concept(
	TickerMetricSeries  *series,
	GBytes              *body,
	GError             **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GList) units = NULL;
	JsonObject *unit_map;
	JsonArray *facts;
	const gchar *unit;
	guint i;

	root = ticker_json_parse(body, "sec", error);
	if (root == NULL)
		return FALSE;
	unit_map = ticker_json_get_object(ticker_json_object(root), "units");
	units = unit_map != NULL ? json_object_get_members(unit_map) : NULL;
	if (units == NULL)
		return TRUE;
	/* a concept can carry stray facts in another unit ("pure" beside
	 * "USD/shares"): the unit with the most facts is the real one */
	{
		GList *l;
		guint most = 0;

		unit = units->data;
		for (l = units; l != NULL; l = l->next) {
			JsonArray *list = ticker_json_get_array(unit_map, l->data);
			guint n = list != NULL ? json_array_get_length(list) : 0;

			if (n > most) {
				most = n;
				unit = l->data;
			}
		}
	}
	if (series->unit != NULL && strcmp(series->unit, unit) != 0)
		return TRUE;     /* another concept in another unit: not comparable */
	if (series->unit == NULL)
		series->unit = g_strdup(unit);
	facts = ticker_json_get_array(unit_map, unit);
	for (i = 0; facts != NULL && i < json_array_get_length(facts); i++) {
		JsonObject *fact = json_array_get_object_element(facts, i);
		TickerMetricPoint point;
		TickerDay begin;
		const gchar *fp;
		gint month;
		gint days;
		guint j;
		gboolean replaced;

		memset(&point, 0, sizeof point);
		point.period_end = ticker_json_get_day(fact, "end");
		begin = ticker_json_get_day(fact, "start");
		point.filed = ticker_json_get_day(fact, "filed");
		if (point.period_end == TICKER_DAY_NONE || !ticker_json_get_double(fact, "val", &point.value))
			continue;
		ticker_day_get_ymd(point.period_end, &point.fiscal_year, &month, NULL);
		fp = ticker_json_get_string(fact, "fp");
		if (begin == TICKER_DAY_NONE) {
			/* an instant (shares outstanding): the filing's period */
			g_strlcpy(point.fiscal_period, fp != NULL ? fp : "I", sizeof point.fiscal_period);
		} else {
			days = (gint)(point.period_end - begin);
			if (days >= 330 && days <= 400)
				g_strlcpy(point.fiscal_period, "FY", sizeof point.fiscal_period);
			else if (days >= 80 && days <= 100) {
				/* a comparative quarter carries the filing's fp, the same quarter */
				if (fp != NULL && fp[0] == 'Q' && fp[1] >= '1' && fp[1] <= '4')
					g_strlcpy(point.fiscal_period, fp, sizeof point.fiscal_period);
				else
					g_snprintf(point.fiscal_period, sizeof point.fiscal_period, "Q%d", (month - 1) / 3 + 1);
			} else {
				continue;    /* six- and nine-month year-to-date figures */
			}
		}
		/* a period reported again: the later filing (or concept read first) wins */
		replaced = FALSE;
		for (j = 0; j < ticker_metric_series_get_n_points(series); j++) {
			TickerMetricPoint *known = (TickerMetricPoint *)ticker_metric_series_get_point(series, j);

			if (known->period_end != point.period_end || strcmp(known->fiscal_period, point.fiscal_period) != 0)
				continue;
			if (point.filed > known->filed && known->filed != TICKER_DAY_NONE)
				*known = point;
			replaced = TRUE;
			break;
		}
		if (!replaced)
			ticker_metric_series_add(series, &point);
	}
	return TRUE;
}

static gpointer
parse_concept(
	TickerHttpProvider  *self,
	TickerHttpCall      *call,
	GBytes              *body,
	GError             **error
){
	(void)self;
	(void)call;
	/* the body itself goes on: read_concept needs the job's series */
	(void)error;
	return g_bytes_ref(body);
}

static gint
compare_hits(
	gconstpointer a,
	gconstpointer b
){
	const TickerSearchHit *x = *(TickerSearchHit * const *)a;
	const TickerSearchHit *y = *(TickerSearchHit * const *)b;

	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;
	return strcmp(x->symbol, y->symbol);
}

static GPtrArray *
search_companies(
	TickerSecProvider *self,
	const gchar       *query,
	guint              limit
){
	g_autofree gchar *needle = g_utf8_casefold(query, -1);
	g_autofree gchar *upper = g_ascii_strup(query, -1);
	GHashTableIter iter;
	gpointer value;
	GPtrArray *hits;

	hits = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_search_hit_unref);
	if (*needle == '\0')
		return hits;
	g_hash_table_iter_init(&iter, self->companies);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		Company *company = value;
		g_autofree gchar *title = company->title != NULL ? g_utf8_casefold(company->title, -1) : g_strdup("");
		g_autofree gchar *symbol = g_strdup(company->ticker);
		TickerSearchHit *hit;
		gdouble score;

		if (strcmp(company->ticker, upper) == 0)
			score = 1.0;
		else if (g_str_has_prefix(company->ticker, upper))
			score = 0.8;
		else if (strstr(title, needle) != NULL)
			score = 0.5;
		else
			continue;
		/* BRK-B is libreticker's BRK.B */
		g_strdelimit(symbol, "-", '.');
		if (!ticker_symbol_is_valid(symbol))
			continue;
		hit = ticker_search_hit_new(symbol, company->title, TICKER_INSTRUMENT_KIND_EQUITY, score);
		g_free(hit->provider);
		hit->provider = g_strdup("sec");
		g_ptr_array_add(hits, hit);
	}
	g_ptr_array_sort(hits, compare_hits);
	if (hits->len > limit)
		g_ptr_array_set_size(hits, limit);
	return hits;
}

/* ---------------------------------------------------------------------------
 * Running a job
 * ------------------------------------------------------------------------- */

static void concept_next(GTask *task);

static void
profile_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	TickerProfile *profile;
	GError *error = NULL;

	profile = ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	if (profile == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, profile, (GDestroyNotify)ticker_profile_unref);
}

static void
concept_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GTask *task = user_data;
	g_autoptr(GBytes) body = NULL;
	GError *error = NULL;
	Job *job;

	job = g_task_get_task_data(task);
	body = ticker_http_provider_run_finish(TICKER_HTTP_PROVIDER(source), result, &error);
	if (body == NULL) {
		/* a concept the company never used is simply absent */
		if (!g_error_matches(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND)) {
			g_task_return_error(task, error);
			g_object_unref(task);
			return;
		}
		g_error_free(error);
	} else if (!read_concept(job->series, body, &error)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	concept_next(task);
}

/* reads the job's next concept, or finishes with what was read */
static void
concept_next(
	GTask *task
){
	TickerSecProvider *self;
	const gchar *concept;
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;
	Job *job;

	self = g_task_get_source_object(task);
	job = g_task_get_task_data(task);
	concept = metric_concepts[job->metric].concepts[job->concept];
	if (concept == NULL) {
		if (ticker_metric_series_get_n_points(job->series) == 0) {
			g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "sec: %s reports no %s",
				job->call->symbol, job->call->metric);
		} else {
			ticker_metric_series_set_provider(job->series, "sec");
			g_task_return_pointer(task, ticker_metric_series_ref(job->series),
				(GDestroyNotify)ticker_metric_series_unref);
		}
		g_object_unref(task);
		return;
	}
	job->concept++;
	path = g_strdup_printf("/api/xbrl/companyconcept/CIK%010" G_GINT64_FORMAT "/%s.json", job->cik, concept);
	url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(self), path, NULL);
	ticker_http_provider_run(TICKER_HTTP_PROVIDER(self), url, ticker_http_call_new(job->call->symbol),
		parse_concept, (GDestroyNotify)g_bytes_unref, g_task_get_cancellable(task), concept_done, task);
}

static void
job_run(
	GTask *task
){
	TickerSecProvider *self;
	g_autofree gchar *ticker = NULL;
	Company *company;
	Job *job;
	guint i;

	self = g_task_get_source_object(task);
	job = g_task_get_task_data(task);
	if (g_task_return_error_if_cancelled(task)) {
		g_object_unref(task);
		return;
	}
	if (job->kind == JOB_SEARCH) {
		g_task_return_pointer(task, search_companies(self, job->call->query, job->call->limit),
			(GDestroyNotify)g_ptr_array_unref);
		g_object_unref(task);
		return;
	}
	ticker = sec_ticker(job->call->symbol);
	company = g_hash_table_lookup(self->companies, ticker);
	if (company == NULL) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "sec has no filer for %s",
			job->call->symbol);
		g_object_unref(task);
		return;
	}
	job->cik = company->cik;
	if (job->kind == JOB_PROFILE) {
		g_autofree gchar *path = g_strdup_printf("/submissions/CIK%010" G_GINT64_FORMAT ".json", job->cik);
		g_autofree gchar *url = ticker_http_provider_url(TICKER_HTTP_PROVIDER(self), path, NULL);

		ticker_http_provider_run(TICKER_HTTP_PROVIDER(self), url, ticker_http_call_new(job->call->symbol),
			parse_profile, (GDestroyNotify)ticker_profile_unref, g_task_get_cancellable(task), profile_done, task);
		return;
	}

	/* a metric: every concept it has been reported under */
	for (i = 0; i < G_N_ELEMENTS(metric_concepts); i++)
		if (g_strcmp0(metric_concepts[i].metric, job->call->metric) == 0)
			break;
	if (i == G_N_ELEMENTS(metric_concepts)) {
		g_task_return_new_error(task, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
			"sec has no metric '%s' (it has eps_diluted, eps_basic, revenue, net_income, dividends_per_share, "
			"operating_cash_flow, capital_expenditure, shares_outstanding)", job->call->metric);
		g_object_unref(task);
		return;
	}
	job->metric = i;
	job->series = ticker_metric_series_new(job->call->symbol, job->call->metric, NULL);
	concept_next(task);
}

/* ---------------------------------------------------------------------------
 * TickerProvider
 * ------------------------------------------------------------------------- */

static const gchar *
sec_get_name(
	TickerProvider *provider
){
	(void)provider;
	return "sec";
}

static const gchar *
sec_get_label(
	TickerProvider *provider
){
	(void)provider;
	return "SEC EDGAR";
}

static TickerProviderCapability
sec_get_capabilities(
	TickerProvider *provider
){
	(void)provider;
	return TICKER_PROVIDER_CAPABILITY_METRICS | TICKER_PROVIDER_CAPABILITY_PROFILE |
		TICKER_PROVIDER_CAPABILITY_SEARCH;
}

static gpointer
finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	g_return_val_if_fail(g_task_is_valid(result, provider), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
sec_fetch_metric_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	const gchar         *metric,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerHttpCall *call = ticker_http_call_new(symbol);

	call->metric = g_strdup(metric);
	start(TICKER_SEC_PROVIDER(provider), JOB_METRIC, call, cancellable, callback, user_data);
}

static TickerMetricSeries *
sec_fetch_metric_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return finish(provider, result, error);
}

static void
sec_fetch_profile_async(
	TickerProvider      *provider,
	const gchar         *symbol,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	start(TICKER_SEC_PROVIDER(provider), JOB_PROFILE, ticker_http_call_new(symbol), cancellable, callback,
		user_data);
}

static TickerProfile *
sec_fetch_profile_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return finish(provider, result, error);
}

static void
sec_search_async(
	TickerProvider      *provider,
	const gchar         *query,
	guint                limit,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	TickerHttpCall *call = ticker_http_call_new(NULL);

	call->query = g_strdup(query != NULL ? query : "");
	call->limit = limit > 0 ? limit : 10;
	start(TICKER_SEC_PROVIDER(provider), JOB_SEARCH, call, cancellable, callback, user_data);
}

static GPtrArray *
sec_search_finish(
	TickerProvider  *provider,
	GAsyncResult    *result,
	GError         **error
){
	return finish(provider, result, error);
}

static void
ticker_sec_provider_iface_init(
	TickerProviderInterface *iface
){
	iface->get_name = sec_get_name;
	iface->get_label = sec_get_label;
	iface->get_capabilities = sec_get_capabilities;
	iface->fetch_metric_async = sec_fetch_metric_async;
	iface->fetch_metric_finish = sec_fetch_metric_finish;
	iface->fetch_profile_async = sec_fetch_profile_async;
	iface->fetch_profile_finish = sec_fetch_profile_finish;
	iface->search_async = sec_search_async;
	iface->search_finish = sec_search_finish;
}

static void
ticker_sec_provider_finalize(
	GObject *object
){
	TickerSecProvider *self = TICKER_SEC_PROVIDER(object);

	g_clear_pointer(&self->companies, g_hash_table_unref);
	g_clear_pointer(&self->waiting, g_ptr_array_unref);

	G_OBJECT_CLASS(ticker_sec_provider_parent_class)->finalize(object);
}

static void
ticker_sec_provider_class_init(
	TickerSecProviderClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = ticker_sec_provider_finalize;
}

static void
ticker_sec_provider_init(
	TickerSecProvider *self
){
	self->waiting = g_ptr_array_new();
	ticker_http_provider_set_base_url(TICKER_HTTP_PROVIDER(self), SEC_BASE_URL);
	/* EDGAR allows ten requests a second */
	ticker_http_provider_set_rate_limit(TICKER_HTTP_PROVIDER(self), 480);
	ticker_http_provider_set_rate_burst(TICKER_HTTP_PROVIDER(self), 5);
}

/**
 * ticker_sec_provider_new:
 *
 * Returns: (transfer full): an SEC EDGAR provider; give it a User-Agent
 *   naming a contact with ticker_http_provider_set_user_agent()
 */
TickerSecProvider *
ticker_sec_provider_new(
	void
){
	return g_object_new(TICKER_TYPE_SEC_PROVIDER, NULL);
}
