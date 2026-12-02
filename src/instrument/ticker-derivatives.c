/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-derivatives.c - options, futures, their symbols and the futures
 * contract catalog (see ticker-derivatives.h).
 *
 * An option or a future is built from its symbol: the instrument's
 * constructed() parses the symbol it was given, so ticker_instrument_new()
 * with the OPTION or FUTURE kind works like the dedicated constructors (it
 * just cannot report a malformed symbol; the constructors can).
 */

#include <string.h>

#include "ticker.h"

/* the multiplier of a standard US equity option: 100 shares */
#define OPTION_MULTIPLIER (100)

G_DEFINE_ENUM_TYPE(TickerOptionRight, ticker_option_right,
	G_DEFINE_ENUM_VALUE(TICKER_OPTION_CALL, "call"),
	G_DEFINE_ENUM_VALUE(TICKER_OPTION_PUT, "put"))

G_DEFINE_ENUM_TYPE(TickerOptionStyle, ticker_option_style,
	G_DEFINE_ENUM_VALUE(TICKER_OPTION_AMERICAN, "american"),
	G_DEFINE_ENUM_VALUE(TICKER_OPTION_EUROPEAN, "european"))

G_DEFINE_ENUM_TYPE(TickerFutureExpiry, ticker_future_expiry,
	G_DEFINE_ENUM_VALUE(TICKER_FUTURE_EXPIRY_UNKNOWN, "unknown"),
	G_DEFINE_ENUM_VALUE(TICKER_FUTURE_EXPIRY_THIRD_FRIDAY, "third-friday"))

/* ===========================================================================
 * Option symbols
 * ========================================================================= */

/* the parts of an option symbol */
typedef struct
{
	gchar             *underlying;
	TickerDay          expiration;
	TickerOptionRight  right;
	TickerDecimal      strike;
} OptionParts;

static void
option_parts_clear(
	OptionParts *parts
){
	g_clear_pointer(&parts->underlying, g_free);
}

/*
 * parse_option:
 * OCC, padded OCC, and the brokers' "-ROOTYYMMDDC70" / "ROOTYYMMDDP62.5".
 * The root is 1-6 letters or digits starting with a letter (adjusted
 * options carry a digit: "KO1"); the date is YYMMDD in 20YY.
 */
static gboolean
parse_option(
	const gchar  *symbol,
	OptionParts  *parts,
	GError      **error
){
	static GRegex *pattern = NULL;
	g_autoptr(GMatchInfo) match = NULL;
	g_autoptr(GString) compact = g_string_new(NULL);
	g_autofree gchar *root = NULL;
	g_autofree gchar *date = NULL;
	g_autofree gchar *right = NULL;
	g_autofree gchar *strike = NULL;
	const gchar *p;
	gint yy;
	gint mm;
	gint dd;

	if (g_once_init_enter_pointer(&pattern))
		g_once_init_leave_pointer(&pattern, g_regex_new(
			"^([A-Z][A-Z0-9]{0,5})([0-9]{6})([CP])([0-9]{1,8}(\\.[0-9]{1,3})?)$", G_REGEX_OPTIMIZE, 0, NULL));

	/* upper case, no blanks (padded OCC), no leading '-' (brokers) */
	for (p = symbol != NULL ? symbol : ""; *p != '\0'; p++)
		if (*p != ' ' && *p != '\t')
			g_string_append_c(compact, g_ascii_toupper(*p));
	if (compact->str[0] == '-')
		g_string_erase(compact, 0, 1);
	if (!g_regex_match(pattern, compact->str, 0, &match)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not an option symbol (ROOT, YYMMDD, C or P, strike: KO261218C00070000)",
			symbol != NULL ? symbol : "");
		return FALSE;
	}
	root = g_match_info_fetch(match, 1);
	date = g_match_info_fetch(match, 2);
	right = g_match_info_fetch(match, 3);
	strike = g_match_info_fetch(match, 4);

	/* the date */
	yy = (date[0] - '0') * 10 + (date[1] - '0');
	mm = (date[2] - '0') * 10 + (date[3] - '0');
	dd = (date[4] - '0') * 10 + (date[5] - '0');
	parts->expiration = ticker_day_from_ymd(2000 + yy, mm, dd);
	if (!ticker_day_is_valid(parts->expiration)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s': %s is not a date (YYMMDD)", symbol,
			date);
		return FALSE;
	}

	/* the strike: eight digits are OCC's thousandths; anything else is as written */
	if (strlen(strike) == 8 && strchr(strike, '.') == NULL) {
		gint64 thousandths = g_ascii_strtoll(strike, NULL, 10);

		parts->strike = ticker_decimal_from_units(thousandths * (TICKER_DECIMAL_SCALE / 1000));
	} else if (!ticker_decimal_parse(strike, &parts->strike, NULL)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s': %s is not a strike", symbol, strike);
		return FALSE;
	}
	if (ticker_decimal_sign(&parts->strike) <= 0) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "'%s': the strike must be above 0", symbol);
		return FALSE;
	}
	parts->underlying = g_steal_pointer(&root);
	parts->right = right[0] == 'C' ? TICKER_OPTION_CALL : TICKER_OPTION_PUT;
	return TRUE;
}

/* the OCC symbol, unpadded; NULL when the strike has more than 3 decimals or 8 digits */
static gchar *
format_option(
	const gchar         *underlying,
	TickerDay            expiration,
	TickerOptionRight    right,
	const TickerDecimal *strike
){
	gint year;
	gint month;
	gint mday;
	gint64 thousandths;

	if (strike->units % (TICKER_DECIMAL_SCALE / 1000) != 0)
		return NULL;
	thousandths = strike->units / (TICKER_DECIMAL_SCALE / 1000);
	if (thousandths <= 0 || thousandths > 99999999)
		return NULL;
	ticker_day_get_ymd(expiration, &year, &month, &mday);
	if (year < 2000 || year > 2099)
		return NULL;
	return g_strdup_printf("%s%02d%02d%02d%c%08" G_GINT64_FORMAT, underlying, year - 2000, month, mday,
		right == TICKER_OPTION_CALL ? 'C' : 'P', thousandths);
}

/**
 * ticker_option_symbol_is_valid:
 * @symbol: (nullable): a symbol
 *
 * Returns: whether @symbol reads as an option symbol, in any of the forms
 *   ticker_option_new_from_symbol() accepts
 */
gboolean
ticker_option_symbol_is_valid(
	const gchar *symbol
){
	OptionParts parts = { NULL, TICKER_DAY_NONE, TICKER_OPTION_CALL, { 0 } };
	gboolean valid = parse_option(symbol, &parts, NULL);

	option_parts_clear(&parts);
	return valid;
}

/**
 * ticker_option_normalize_symbol:
 * @symbol: an option symbol in any accepted form
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * " -KO261218C70" becomes "KO261218C00070000".
 *
 * Returns: (transfer full) (nullable): the unpadded OCC symbol
 */
gchar *
ticker_option_normalize_symbol(
	const gchar  *symbol,
	GError      **error
){
	OptionParts parts = { NULL, TICKER_DAY_NONE, TICKER_OPTION_CALL, { 0 } };
	gchar *occ = NULL;

	if (parse_option(symbol, &parts, error)) {
		occ = format_option(parts.underlying, parts.expiration, parts.right, &parts.strike);
		if (occ == NULL)
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s': OCC symbols hold strikes to 3 decimals, up to 99999.999", symbol);
	}
	option_parts_clear(&parts);
	return occ;
}

/* ===========================================================================
 * TickerOption
 * ========================================================================= */

struct _TickerOption
{
	TickerInstrument parent_instance;

	gchar             *underlying;
	TickerDay          expiration;
	TickerOptionRight  right;
	TickerDecimal      strike;
	TickerOptionStyle  style;
};

G_DEFINE_FINAL_TYPE(TickerOption, ticker_option, TICKER_TYPE_INSTRUMENT)

/* the symbol it was made with gives its terms */
static void
ticker_option_constructed(
	GObject *object
){
	TickerOption *self = TICKER_OPTION(object);
	OptionParts parts = { NULL, TICKER_DAY_NONE, TICKER_OPTION_CALL, { 0 } };

	G_OBJECT_CLASS(ticker_option_parent_class)->constructed(object);
	if (parse_option(ticker_instrument_get_symbol(TICKER_INSTRUMENT(self)), &parts, NULL)) {
		self->underlying = g_steal_pointer(&parts.underlying);
		self->expiration = parts.expiration;
		self->right = parts.right;
		self->strike = parts.strike;
	}
	option_parts_clear(&parts);
}

static void
ticker_option_finalize(
	GObject *object
){
	g_free(TICKER_OPTION(object)->underlying);

	G_OBJECT_CLASS(ticker_option_parent_class)->finalize(object);
}

/* "KO 2026-12-18 70 call" */
static gchar *
option_display_name(
	TickerInstrument *instrument
){
	TickerOption *self = TICKER_OPTION(instrument);
	g_autofree gchar *day = NULL;
	g_autofree gchar *strike = NULL;

	if (self->underlying == NULL)
		return g_strdup(ticker_instrument_get_symbol(instrument));
	day = ticker_day_to_iso(self->expiration);
	strike = ticker_decimal_to_string(&self->strike);
	return g_strdup_printf("%s %s %s %s", self->underlying, day, strike,
		self->right == TICKER_OPTION_CALL ? "call" : "put");
}

static void
option_multiplier(
	TickerInstrument *instrument,
	TickerDecimal    *multiplier
){
	(void)instrument;
	*multiplier = ticker_decimal_from_units(OPTION_MULTIPLIER * TICKER_DECIMAL_SCALE);
}

static gchar *
option_underlying(
	TickerInstrument *instrument
){
	return g_strdup(TICKER_OPTION(instrument)->underlying);
}

static void
ticker_option_class_init(
	TickerOptionClass *klass
){
	TickerInstrumentClass *instrument_class = TICKER_INSTRUMENT_CLASS(klass);

	G_OBJECT_CLASS(klass)->constructed = ticker_option_constructed;
	G_OBJECT_CLASS(klass)->finalize = ticker_option_finalize;
	instrument_class->kind = TICKER_INSTRUMENT_KIND_OPTION;
	instrument_class->get_display_name = option_display_name;
	instrument_class->get_multiplier = option_multiplier;
	instrument_class->dup_underlying_symbol = option_underlying;
}

static void
ticker_option_init(
	TickerOption *self
){
	self->expiration = TICKER_DAY_NONE;
	self->style = TICKER_OPTION_AMERICAN;
}

/**
 * ticker_option_new:
 * @underlying: the underlying's symbol (an OCC root: 1-6 letters or digits)
 * @expiration: the expiration day
 * @right: call or put
 * @strike: the strike, to 3 decimals at most
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * An American-style option with the standard multiplier of 100, whose
 * symbol is the OCC symbol of its terms.
 *
 * Returns: (transfer full) (nullable): the option
 */
TickerOption *
ticker_option_new(
	const gchar          *underlying,
	TickerDay             expiration,
	TickerOptionRight     right,
	const TickerDecimal  *strike,
	GError              **error
){
	g_autofree gchar *root = ticker_symbol_normalize(underlying);
	g_autofree gchar *occ = NULL;

	g_return_val_if_fail(strike != NULL, NULL);

	if (root == NULL || !ticker_day_is_valid(expiration) || ticker_decimal_sign(strike) <= 0 ||
	    (occ = format_option(root, expiration, right, strike)) == NULL || !ticker_option_symbol_is_valid(occ)) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"an option needs an underlying of 1-6 letters or digits, an expiration in 2000-2099 and a "
			"strike above 0 with 3 decimals at most");
		return NULL;
	}
	return g_object_new(TICKER_TYPE_OPTION, "symbol", occ, NULL);
}

/**
 * ticker_option_new_from_symbol:
 * @symbol: an option symbol (OCC, padded OCC, or a broker's form)
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Returns: (transfer full) (nullable): the option, its symbol normalised to
 *   unpadded OCC
 */
TickerOption *
ticker_option_new_from_symbol(
	const gchar  *symbol,
	GError      **error
){
	g_autofree gchar *occ = ticker_option_normalize_symbol(symbol, error);

	if (occ == NULL)
		return NULL;
	return g_object_new(TICKER_TYPE_OPTION, "symbol", occ, NULL);
}

/**
 * ticker_option_get_underlying:
 * @self: an option
 *
 * Returns: (transfer none) (nullable): the underlying's symbol
 */
const gchar *
ticker_option_get_underlying(
	TickerOption *self
){
	g_return_val_if_fail(TICKER_IS_OPTION(self), NULL);

	return self->underlying;
}

/**
 * ticker_option_get_expiration:
 * @self: an option
 *
 * Returns: its expiration day
 */
TickerDay
ticker_option_get_expiration(
	TickerOption *self
){
	g_return_val_if_fail(TICKER_IS_OPTION(self), TICKER_DAY_NONE);

	return self->expiration;
}

/**
 * ticker_option_get_right:
 * @self: an option
 *
 * Returns: call or put
 */
TickerOptionRight
ticker_option_get_right(
	TickerOption *self
){
	g_return_val_if_fail(TICKER_IS_OPTION(self), TICKER_OPTION_CALL);

	return self->right;
}

/**
 * ticker_option_get_strike:
 * @self: an option
 * @strike: (out caller-allocates): its strike
 *
 * The strike price.
 */
void
ticker_option_get_strike(
	TickerOption  *self,
	TickerDecimal *strike
){
	g_return_if_fail(TICKER_IS_OPTION(self));
	g_return_if_fail(strike != NULL);

	*strike = self->strike;
}

/**
 * ticker_option_get_style:
 * @self: an option
 *
 * Returns: American (the default) or European
 */
TickerOptionStyle
ticker_option_get_style(
	TickerOption *self
){
	g_return_val_if_fail(TICKER_IS_OPTION(self), TICKER_OPTION_AMERICAN);

	return self->style;
}

/**
 * ticker_option_set_style:
 * @self: an option
 * @style: American or European
 *
 * The symbol does not say; index options are usually European.
 */
void
ticker_option_set_style(
	TickerOption      *self,
	TickerOptionStyle  style
){
	g_return_if_fail(TICKER_IS_OPTION(self));

	self->style = style;
}

/**
 * ticker_option_days_to_expiration:
 * @self: an option
 * @today: the day counted from; %TICKER_DAY_NONE for today
 *
 * Returns: calendar days to expiration; negative once expired
 */
gint
ticker_option_days_to_expiration(
	TickerOption *self,
	TickerDay     today
){
	g_return_val_if_fail(TICKER_IS_OPTION(self), 0);

	return (gint)(self->expiration - (today != TICKER_DAY_NONE ? today : ticker_day_today()));
}

/**
 * ticker_option_intrinsic_value:
 * @self: an option
 * @spot: the underlying's price
 * @value: (out caller-allocates): what exercising now is worth per share:
 *   spot - strike for a call, strike - spot for a put, never below 0
 *
 * Returns: whether it could be worked out
 */
gboolean
ticker_option_intrinsic_value(
	TickerOption        *self,
	const TickerDecimal *spot,
	TickerDecimal       *value
){
	TickerDecimal difference;

	g_return_val_if_fail(TICKER_IS_OPTION(self), FALSE);
	g_return_val_if_fail(spot != NULL && value != NULL, FALSE);

	if (!(self->right == TICKER_OPTION_CALL ? ticker_decimal_sub(spot, &self->strike, &difference, NULL) :
	      ticker_decimal_sub(&self->strike, spot, &difference, NULL)))
		return FALSE;
	*value = ticker_decimal_sign(&difference) > 0 ? difference : ticker_decimal_from_units(0);
	return TRUE;
}

/* ===========================================================================
 * The futures catalog
 * ========================================================================= */

G_DEFINE_BOXED_TYPE(TickerFutureSpec, ticker_future_spec, ticker_future_spec_copy, ticker_future_spec_free)

/**
 * ticker_future_spec_new:
 * @root: the root symbol (1-3 upper-case letters or digits)
 * @name: the contract's name
 * @exchange: where it trades
 * @currency: its currency code
 * @multiplier: currency units per point of price
 * @tick_size: the smallest price step
 * @expiry: how its last trading day is found
 *
 * Returns: (transfer full): a specification
 */
TickerFutureSpec *
ticker_future_spec_new(
	const gchar          *root,
	const gchar          *name,
	const gchar          *exchange,
	const gchar          *currency,
	const TickerDecimal  *multiplier,
	const TickerDecimal  *tick_size,
	TickerFutureExpiry    expiry
){
	TickerFutureSpec *self;

	g_return_val_if_fail(root != NULL && multiplier != NULL && tick_size != NULL, NULL);

	self = g_new0(TickerFutureSpec, 1);
	self->root = g_strdup(root);
	self->name = g_strdup(name);
	self->exchange = g_strdup(exchange);
	g_strlcpy(self->currency, currency != NULL ? currency : "USD", sizeof(self->currency));
	self->multiplier = *multiplier;
	self->tick_size = *tick_size;
	self->expiry = expiry;
	return self;
}

/**
 * ticker_future_spec_copy:
 * @self: a specification
 *
 * Returns: (transfer full): a copy
 */
TickerFutureSpec *
ticker_future_spec_copy(
	const TickerFutureSpec *self
){
	g_return_val_if_fail(self != NULL, NULL);

	return ticker_future_spec_new(self->root, self->name, self->exchange, self->currency, &self->multiplier,
		&self->tick_size, self->expiry);
}

/**
 * ticker_future_spec_free:
 * @self: a specification
 *
 * Frees it.
 */
void
ticker_future_spec_free(
	TickerFutureSpec *self
){
	if (self == NULL)
		return;
	g_free(self->root);
	g_free(self->name);
	g_free(self->exchange);
	g_free(self);
}

/* the built-in contracts: root, name, exchange, multiplier, tick size, expiry */
static const struct
{
	const gchar        *root;
	const gchar        *name;
	const gchar        *exchange;
	const gchar        *multiplier;
	const gchar        *tick_size;
	TickerFutureExpiry  expiry;
} builtin_specs[] = {
	{ "ES", "E-mini S&P 500", "CME", "50", "0.25", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "MES", "Micro E-mini S&P 500", "CME", "5", "0.25", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "NQ", "E-mini Nasdaq-100", "CME", "20", "0.25", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "MNQ", "Micro E-mini Nasdaq-100", "CME", "2", "0.25", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "YM", "E-mini Dow ($5)", "CBOT", "5", "1", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "MYM", "Micro E-mini Dow", "CBOT", "0.5", "1", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "RTY", "E-mini Russell 2000", "CME", "50", "0.1", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "M2K", "Micro E-mini Russell 2000", "CME", "5", "0.1", TICKER_FUTURE_EXPIRY_THIRD_FRIDAY },
	{ "CL", "Crude Oil (WTI)", "NYMEX", "1000", "0.01", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "MCL", "Micro WTI Crude Oil", "NYMEX", "100", "0.01", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "NG", "Henry Hub Natural Gas", "NYMEX", "10000", "0.001", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "GC", "Gold", "COMEX", "100", "0.1", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "MGC", "Micro Gold", "COMEX", "10", "0.1", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "SI", "Silver", "COMEX", "5000", "0.005", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "HG", "Copper", "COMEX", "25000", "0.0005", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZN", "10-Year T-Note", "CBOT", "1000", "0.015625", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZB", "U.S. Treasury Bond", "CBOT", "1000", "0.03125", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZF", "5-Year T-Note", "CBOT", "1000", "0.0078125", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZC", "Corn (cents/bushel)", "CBOT", "50", "0.25", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZS", "Soybeans (cents/bushel)", "CBOT", "50", "0.25", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "ZW", "Wheat (cents/bushel)", "CBOT", "50", "0.25", TICKER_FUTURE_EXPIRY_UNKNOWN },
	{ "6E", "Euro FX", "CME", "125000", "0.00005", TICKER_FUTURE_EXPIRY_UNKNOWN },
};

static GMutex catalog_lock;
static GHashTable *catalog = NULL;   /* root -> TickerFutureSpec */

/* the catalog, with the built-in contracts on first use; call locked */
static GHashTable *
catalog_get(
	void
){
	guint i;

	if (catalog != NULL)
		return catalog;
	catalog = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)ticker_future_spec_free);
	for (i = 0; i < G_N_ELEMENTS(builtin_specs); i++) {
		TickerDecimal multiplier;
		TickerDecimal tick;
		TickerFutureSpec *spec;

		/* every built-in tick and multiplier is exact in millionths */
		ticker_decimal_parse(builtin_specs[i].multiplier, &multiplier, NULL);
		ticker_decimal_parse(builtin_specs[i].tick_size, &tick, NULL);
		spec = ticker_future_spec_new(builtin_specs[i].root, builtin_specs[i].name, builtin_specs[i].exchange,
			"USD", &multiplier, &tick, builtin_specs[i].expiry);
		g_hash_table_insert(catalog, spec->root, spec);
	}
	return catalog;
}

/**
 * ticker_future_spec_lookup:
 * @root: a root symbol ("ES"; case does not matter)
 *
 * Returns: (transfer none) (nullable): its specification, or %NULL when
 *   the catalog has none
 */
const TickerFutureSpec *
ticker_future_spec_lookup(
	const gchar *root
){
	g_autofree gchar *normal = ticker_symbol_normalize(root);
	const TickerFutureSpec *spec;

	if (normal == NULL)
		return NULL;
	g_mutex_lock(&catalog_lock);
	spec = g_hash_table_lookup(catalog_get(), normal);
	g_mutex_unlock(&catalog_lock);
	return spec;
}

/* a root: 1-3 upper-case letters or digits, at least one letter */
static gboolean
root_is_valid(
	const gchar *root
){
	gboolean letter = FALSE;
	const gchar *p;

	if (root == NULL || *root == '\0' || strlen(root) > 3)
		return FALSE;
	for (p = root; *p != '\0'; p++) {
		if (!g_ascii_isupper(*p) && !g_ascii_isdigit(*p))
			return FALSE;
		letter |= g_ascii_isupper(*p);
	}
	return letter;
}

/**
 * ticker_future_spec_register:
 * @spec: a specification; copied
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT or
 *   %TICKER_ERROR_CONFLICT error
 *
 * Adds a contract to the catalog, for every future made afterwards. A root
 * already in it is refused: built-in contracts cannot be redefined.
 *
 * Returns: whether it was added
 */
gboolean
ticker_future_spec_register(
	const TickerFutureSpec  *spec,
	GError                 **error
){
	gboolean added = FALSE;

	g_return_val_if_fail(spec != NULL, FALSE);

	if (!root_is_valid(spec->root) || ticker_decimal_sign(&spec->multiplier) <= 0 ||
	    ticker_decimal_sign(&spec->tick_size) <= 0 || !ticker_currency_is_valid(spec->currency)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"a futures contract needs a root of 1-3 upper-case letters or digits, a currency, and a "
			"multiplier and tick size above 0");
		return FALSE;
	}
	g_mutex_lock(&catalog_lock);
	if (!g_hash_table_contains(catalog_get(), spec->root)) {
		TickerFutureSpec *copy = ticker_future_spec_copy(spec);

		g_hash_table_insert(catalog, copy->root, copy);
		added = TRUE;
	}
	g_mutex_unlock(&catalog_lock);
	if (!added)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "the catalog already has a contract %s",
			spec->root);
	return added;
}

static gint
compare_specs(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0((*(TickerFutureSpec * const *)a)->root, (*(TickerFutureSpec * const *)b)->root);
}

/**
 * ticker_future_spec_list:
 *
 * Returns: (transfer full) (element-type TickerFutureSpec): a copy of every
 *   contract in the catalog, by root
 */
GPtrArray *
ticker_future_spec_list(
	void
){
	GPtrArray *specs = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_future_spec_free);
	GHashTableIter iter;
	gpointer spec;

	g_mutex_lock(&catalog_lock);
	g_hash_table_iter_init(&iter, catalog_get());
	while (g_hash_table_iter_next(&iter, NULL, &spec))
		g_ptr_array_add(specs, ticker_future_spec_copy(spec));
	g_mutex_unlock(&catalog_lock);
	g_ptr_array_sort(specs, compare_specs);
	return specs;
}

/* ===========================================================================
 * Futures symbols and TickerFuture
 * ========================================================================= */

static const gchar month_codes[] = "FGHJKMNQUVXZ";

typedef struct
{
	gchar *root;
	gint   year;
	gint   month;
} FutureParts;

/* "/ESZ26", "/ESZ2026": a catalog root, a month code, a 2- or 4-digit year */
static gboolean
parse_future(
	const gchar  *symbol,
	FutureParts  *parts,
	GError      **error
){
	static GRegex *pattern = NULL;
	g_autoptr(GMatchInfo) match = NULL;
	g_autofree gchar *normal = ticker_symbol_normalize(symbol);
	g_autofree gchar *root = NULL;
	g_autofree gchar *month = NULL;
	g_autofree gchar *year = NULL;

	if (g_once_init_enter_pointer(&pattern))
		g_once_init_leave_pointer(&pattern, g_regex_new("^/([A-Z0-9]{1,3}?)([FGHJKMNQUVXZ])([0-9]{2}|[0-9]{4})$",
			G_REGEX_OPTIMIZE, 0, NULL));
	if (normal == NULL || !g_regex_match(pattern, normal, 0, &match)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a futures symbol ('/', the root, a month code F-Z, the year: /ESZ26)",
			symbol != NULL ? symbol : "");
		return FALSE;
	}
	root = g_match_info_fetch(match, 1);
	month = g_match_info_fetch(match, 2);
	year = g_match_info_fetch(match, 3);
	if (ticker_future_spec_lookup(root) == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
			"'%s': no futures contract %s in the catalog (see future specs)", symbol, root);
		return FALSE;
	}
	parts->root = g_steal_pointer(&root);
	parts->month = (gint)(strchr(month_codes, month[0]) - month_codes) + 1;
	parts->year = (gint)g_ascii_strtoll(year, NULL, 10);
	if (parts->year < 100)
		parts->year += 2000;
	return TRUE;
}

struct _TickerFuture
{
	TickerInstrument parent_instance;

	TickerFutureSpec *spec;
	gint              year;
	gint              month;
};

G_DEFINE_FINAL_TYPE(TickerFuture, ticker_future, TICKER_TYPE_INSTRUMENT)

static void
ticker_future_constructed(
	GObject *object
){
	TickerFuture *self = TICKER_FUTURE(object);
	FutureParts parts = { NULL, 0, 0 };

	G_OBJECT_CLASS(ticker_future_parent_class)->constructed(object);
	if (parse_future(ticker_instrument_get_symbol(TICKER_INSTRUMENT(self)), &parts, NULL)) {
		self->spec = ticker_future_spec_copy(ticker_future_spec_lookup(parts.root));
		self->year = parts.year;
		self->month = parts.month;
		if (ticker_instrument_get_name(TICKER_INSTRUMENT(self)) == NULL)
			ticker_instrument_set_name(TICKER_INSTRUMENT(self), self->spec->name);
		if (ticker_instrument_get_exchange(TICKER_INSTRUMENT(self)) == NULL)
			ticker_instrument_set_exchange(TICKER_INSTRUMENT(self), self->spec->exchange);
		ticker_instrument_set_currency(TICKER_INSTRUMENT(self), self->spec->currency);
	}
	g_free(parts.root);
}

static void
ticker_future_finalize(
	GObject *object
){
	ticker_future_spec_free(TICKER_FUTURE(object)->spec);

	G_OBJECT_CLASS(ticker_future_parent_class)->finalize(object);
}

static void
future_multiplier(
	TickerInstrument *instrument,
	TickerDecimal    *multiplier
){
	TickerFuture *self = TICKER_FUTURE(instrument);

	*multiplier = self->spec != NULL ? self->spec->multiplier : ticker_decimal_from_units(TICKER_DECIMAL_SCALE);
}

/* "/ESZ26 - E-mini S&P 500, December 2026" */
static gchar *
future_display_name(
	TickerInstrument *instrument
){
	TickerFuture *self = TICKER_FUTURE(instrument);
	g_autoptr(GDateTime) month = NULL;
	g_autofree gchar *when = NULL;

	if (self->spec == NULL)
		return g_strdup(ticker_instrument_get_symbol(instrument));
	month = g_date_time_new_utc(self->year, self->month, 1, 0, 0, 0);
	when = g_date_time_format(month, "%B %Y");
	return g_strdup_printf("%s - %s, %s", ticker_instrument_get_symbol(instrument), self->spec->name, when);
}

static void
ticker_future_class_init(
	TickerFutureClass *klass
){
	TickerInstrumentClass *instrument_class = TICKER_INSTRUMENT_CLASS(klass);

	G_OBJECT_CLASS(klass)->constructed = ticker_future_constructed;
	G_OBJECT_CLASS(klass)->finalize = ticker_future_finalize;
	instrument_class->kind = TICKER_INSTRUMENT_KIND_FUTURE;
	instrument_class->get_display_name = future_display_name;
	instrument_class->get_multiplier = future_multiplier;
}

static void
ticker_future_init(
	TickerFuture *self
){
	(void)self;
}

/**
 * ticker_future_symbol_is_valid:
 * @symbol: (nullable): a symbol
 *
 * Returns: whether it is a futures symbol of a contract in the catalog
 */
gboolean
ticker_future_symbol_is_valid(
	const gchar *symbol
){
	FutureParts parts = { NULL, 0, 0 };
	gboolean valid = parse_future(symbol, &parts, NULL);

	g_free(parts.root);
	return valid;
}

/**
 * ticker_future_new:
 * @root: a root in the catalog ("ES")
 * @year: the contract year (2000-2099)
 * @month: the contract month, 1-12
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the contract, its symbol "/ESZ26"
 */
TickerFuture *
ticker_future_new(
	const gchar  *root,
	gint          year,
	gint          month,
	GError      **error
){
	g_autofree gchar *normal = ticker_symbol_normalize(root);
	g_autofree gchar *symbol = NULL;

	if (normal == NULL || ticker_future_spec_lookup(normal) == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND, "no futures contract %s in the catalog",
			root != NULL ? root : "");
		return NULL;
	}
	if (year < 2000 || year > 2099 || month < 1 || month > 12) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"a contract month is a month 1-12 of a year 2000-2099");
		return NULL;
	}
	symbol = g_strdup_printf("/%s%c%02d", normal, month_codes[month - 1], year - 2000);
	return g_object_new(TICKER_TYPE_FUTURE, "symbol", symbol, NULL);
}

/**
 * ticker_future_new_from_symbol:
 * @symbol: a futures symbol ("/ESZ26", "/esz2026")
 * @error: return location for an error
 *
 * Returns: (transfer full) (nullable): the contract, its symbol in the
 *   two-digit year form
 */
TickerFuture *
ticker_future_new_from_symbol(
	const gchar  *symbol,
	GError      **error
){
	FutureParts parts = { NULL, 0, 0 };
	TickerFuture *future;

	if (!parse_future(symbol, &parts, error))
		return NULL;
	future = ticker_future_new(parts.root, parts.year, parts.month, error);
	g_free(parts.root);
	return future;
}

/**
 * ticker_future_get_spec:
 * @self: a future
 *
 * Returns: (transfer none) (nullable): its contract specification
 */
const TickerFutureSpec *
ticker_future_get_spec(
	TickerFuture *self
){
	g_return_val_if_fail(TICKER_IS_FUTURE(self), NULL);

	return self->spec;
}

/**
 * ticker_future_get_root:
 * @self: a future
 *
 * Returns: (transfer none) (nullable): its root ("ES")
 */
const gchar *
ticker_future_get_root(
	TickerFuture *self
){
	g_return_val_if_fail(TICKER_IS_FUTURE(self), NULL);

	return self->spec != NULL ? self->spec->root : NULL;
}

/**
 * ticker_future_get_contract_month:
 * @self: a future
 * @year: (out) (optional): the contract year
 * @month: (out) (optional): the contract month, 1-12
 *
 * The month the contract is for.
 */
void
ticker_future_get_contract_month(
	TickerFuture *self,
	gint         *year,
	gint         *month
){
	g_return_if_fail(TICKER_IS_FUTURE(self));

	if (year != NULL)
		*year = self->year;
	if (month != NULL)
		*month = self->month;
}

/**
 * ticker_future_get_last_trade_day:
 * @self: a future
 *
 * Its last trading day, when the contract's rule is known (the third
 * Friday for equity index futures); exchange holidays are not taken into
 * account.
 *
 * Returns: the day, or %TICKER_DAY_NONE when no rule is known
 */
TickerDay
ticker_future_get_last_trade_day(
	TickerFuture *self
){
	TickerDay first;
	gint weekday;

	g_return_val_if_fail(TICKER_IS_FUTURE(self), TICKER_DAY_NONE);

	if (self->spec == NULL || self->spec->expiry != TICKER_FUTURE_EXPIRY_THIRD_FRIDAY)
		return TICKER_DAY_NONE;
	first = ticker_day_from_ymd(self->year, self->month, 1);
	weekday = ticker_day_get_weekday(first);
	/* Friday is 5: the first Friday, then two weeks on */
	return first + ((5 - weekday + 7) % 7) + 14;
}

/**
 * ticker_future_notional:
 * @self: a future
 * @price: a price
 * @notional: (out caller-allocates): what one contract controls at @price
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Returns: whether it could be worked out
 */
gboolean
ticker_future_notional(
	TickerFuture         *self,
	const TickerDecimal  *price,
	TickerDecimal        *notional,
	GError              **error
){
	TickerDecimal multiplier;

	g_return_val_if_fail(TICKER_IS_FUTURE(self), FALSE);
	g_return_val_if_fail(price != NULL && notional != NULL, FALSE);

	future_multiplier(TICKER_INSTRUMENT(self), &multiplier);
	return ticker_decimal_mul_round(price, &multiplier, TICKER_ROUND_HALF_EVEN, notional, error);
}

/* ===========================================================================
 * Multipliers by symbol
 * ========================================================================= */

/**
 * ticker_symbol_get_multiplier:
 * @symbol: a symbol
 * @multiplier: (out caller-allocates): what one unit of quantity is worth
 *   in units of price: 100 for an option, the contract's multiplier for a
 *   future, 1 otherwise
 *
 * The ledger and the valuations use this so an option position of 2
 * contracts at 1.25 is worth 250, not 2.50.
 *
 * Returns: whether @symbol is a derivative (a multiplier other than 1 may
 *   follow)
 */
gboolean
ticker_symbol_get_multiplier(
	const gchar   *symbol,
	TickerDecimal *multiplier
){
	FutureParts parts = { NULL, 0, 0 };

	g_return_val_if_fail(multiplier != NULL, FALSE);

	*multiplier = ticker_decimal_from_units(TICKER_DECIMAL_SCALE);
	if (symbol == NULL)
		return FALSE;
	if (symbol[0] == '/' && parse_future(symbol, &parts, NULL)) {
		*multiplier = ticker_future_spec_lookup(parts.root)->multiplier;
		g_free(parts.root);
		return TRUE;
	}
	if (ticker_option_symbol_is_valid(symbol)) {
		*multiplier = ticker_decimal_from_units(OPTION_MULTIPLIER * TICKER_DECIMAL_SCALE);
		return TRUE;
	}
	return FALSE;
}

/**
 * ticker_symbol_value:
 * @symbol: a symbol
 * @quantity: a quantity (shares, contracts)
 * @price: a price per unit of the underlying
 * @value: (out caller-allocates): @quantity x @price x the symbol's
 *   multiplier, rounded half-even
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * Returns: whether it could be worked out
 */
gboolean
ticker_symbol_value(
	const gchar          *symbol,
	const TickerDecimal  *quantity,
	const TickerDecimal  *price,
	TickerDecimal        *value,
	GError              **error
){
	TickerDecimal multiplier;
	TickerDecimal gross;

	g_return_val_if_fail(quantity != NULL && price != NULL && value != NULL, FALSE);

	if (!ticker_decimal_mul_round(quantity, price, TICKER_ROUND_HALF_EVEN, &gross, error))
		return FALSE;
	if (!ticker_symbol_get_multiplier(symbol, &multiplier)) {
		*value = gross;
		return TRUE;
	}
	return ticker_decimal_mul_round(&gross, &multiplier, TICKER_ROUND_HALF_EVEN, value, error);
}
