/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-instrument.c - the abstract base of every tradable instrument.
 */

#include <string.h>

#include "ticker.h"

G_DEFINE_ENUM_TYPE(TickerInstrumentKind, ticker_instrument_kind,
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_UNKNOWN, "unknown"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_EQUITY, "equity"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_FUND, "fund"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT, "cash-equivalent"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_OPTION, "option"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_FUTURE, "future"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_BOND, "bond"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_CRYPTO, "crypto"),
	G_DEFINE_ENUM_VALUE(TICKER_INSTRUMENT_KIND_INDEX, "index"))

/* the longest symbol we accept: OCC option symbols are 21 characters */
#define TICKER_SYMBOL_MAX (24)

typedef struct
{
	gchar *symbol;
	gchar *name;
	gchar *exchange;
	gchar *currency;
	gchar *cusip;
	gchar *isin;
	gchar *cik;
} TickerInstrumentPrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE(TickerInstrument, ticker_instrument, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_SYMBOL,
	PROP_NAME,
	PROP_EXCHANGE,
	PROP_CURRENCY,
	PROP_CUSIP,
	PROP_ISIN,
	PROP_CIK,
	PROP_KIND,
	N_PROPS
};

static GParamSpec *properties[N_PROPS];

/* kind -> GType, filled by the built-in kinds and by extensions */
static GMutex registry_lock;
static GHashTable *registry;

static void
ticker_instrument_finalize(
	GObject *object
){
	TickerInstrumentPrivate *priv;

	priv = ticker_instrument_get_instance_private(TICKER_INSTRUMENT(object));
	g_free(priv->symbol);
	g_free(priv->name);
	g_free(priv->exchange);
	g_free(priv->currency);
	g_free(priv->cusip);
	g_free(priv->isin);
	g_free(priv->cik);

	G_OBJECT_CLASS(ticker_instrument_parent_class)->finalize(object);
}

/*
 * replace_string:
 * Sets *@slot to a copy of @value and notifies @pspec when it changed.
 */
static void
replace_string(
	TickerInstrument  *self,
	gchar            **slot,
	const gchar       *value,
	GParamSpec        *pspec
){
	if (g_strcmp0(*slot, value) == 0)
		return;
	g_free(*slot);
	*slot = g_strdup(value);
	g_object_notify_by_pspec(G_OBJECT(self), pspec);
}

static void
ticker_instrument_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	TickerInstrument *self;
	TickerInstrumentPrivate *priv;

	self = TICKER_INSTRUMENT(object);
	priv = ticker_instrument_get_instance_private(self);

	switch (prop_id) {
	case PROP_SYMBOL:
		g_value_set_string(value, priv->symbol);
		break;
	case PROP_NAME:
		g_value_set_string(value, priv->name);
		break;
	case PROP_EXCHANGE:
		g_value_set_string(value, priv->exchange);
		break;
	case PROP_CURRENCY:
		g_value_set_string(value, priv->currency);
		break;
	case PROP_CUSIP:
		g_value_set_string(value, priv->cusip);
		break;
	case PROP_ISIN:
		g_value_set_string(value, priv->isin);
		break;
	case PROP_CIK:
		g_value_set_string(value, priv->cik);
		break;
	case PROP_KIND:
		g_value_set_enum(value, ticker_instrument_get_kind(self));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
ticker_instrument_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	TickerInstrument *self;
	TickerInstrumentPrivate *priv;

	self = TICKER_INSTRUMENT(object);
	priv = ticker_instrument_get_instance_private(self);

	switch (prop_id) {
	case PROP_SYMBOL:
		/* construct-only: normalised once, never notified */
		g_free(priv->symbol);
		priv->symbol = ticker_symbol_normalize(g_value_get_string(value));
		break;
	case PROP_NAME:
		replace_string(self, &priv->name, g_value_get_string(value), pspec);
		break;
	case PROP_EXCHANGE:
		replace_string(self, &priv->exchange, g_value_get_string(value), pspec);
		break;
	case PROP_CURRENCY:
		ticker_instrument_set_currency(self, g_value_get_string(value));
		break;
	case PROP_CUSIP:
		replace_string(self, &priv->cusip, g_value_get_string(value), pspec);
		break;
	case PROP_ISIN:
		replace_string(self, &priv->isin, g_value_get_string(value), pspec);
		break;
	case PROP_CIK:
		replace_string(self, &priv->cik, g_value_get_string(value), pspec);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

/* default: "SYMBOL - Name", or the symbol when there is no name */
static gchar *
ticker_instrument_real_get_display_name(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	priv = ticker_instrument_get_instance_private(self);
	if (priv->name == NULL || *priv->name == '\0')
		return g_strdup(priv->symbol);
	return g_strdup_printf("%s - %s", priv->symbol, priv->name);
}

/* default: one unit of quantity is one unit of the instrument */
static void
ticker_instrument_real_get_multiplier(
	TickerInstrument *self,
	TickerDecimal    *multiplier
){
	(void)self;
	multiplier->units = TICKER_DECIMAL_SCALE;
}

/* default: not a derivative */
static gchar *
ticker_instrument_real_dup_underlying_symbol(
	TickerInstrument *self
){
	(void)self;
	return NULL;
}

static void
ticker_instrument_class_init(
	TickerInstrumentClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = ticker_instrument_finalize;
	object_class->get_property = ticker_instrument_get_property;
	object_class->set_property = ticker_instrument_set_property;

	klass->kind = TICKER_INSTRUMENT_KIND_UNKNOWN;
	klass->get_display_name = ticker_instrument_real_get_display_name;
	klass->get_multiplier = ticker_instrument_real_get_multiplier;
	klass->dup_underlying_symbol = ticker_instrument_real_dup_underlying_symbol;

	/**
	 * TickerInstrument:symbol:
	 *
	 * The trading symbol, normalised to upper case ("SCHD", "BRK.B").
	 */
	properties[PROP_SYMBOL] = g_param_spec_string("symbol", "Symbol",
		"The trading symbol", NULL,
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:name:
	 *
	 * The issuer's or fund's name.
	 */
	properties[PROP_NAME] = g_param_spec_string("name", "Name",
		"The issuer's or fund's name", NULL,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:exchange:
	 *
	 * The listing exchange ("NYSE", "NASDAQ"), when known.
	 */
	properties[PROP_EXCHANGE] = g_param_spec_string("exchange", "Exchange",
		"The listing exchange", NULL,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:currency:
	 *
	 * The ISO 4217 currency it is quoted in; "USD" by default. A malformed
	 * code is refused with a warning.
	 */
	properties[PROP_CURRENCY] = g_param_spec_string("currency", "Currency",
		"The quote currency", "USD",
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:cusip:
	 *
	 * The CUSIP, when known (US brokerage exports carry it).
	 */
	properties[PROP_CUSIP] = g_param_spec_string("cusip", "CUSIP",
		"The CUSIP identifier", NULL,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:isin:
	 *
	 * The ISIN, when known.
	 */
	properties[PROP_ISIN] = g_param_spec_string("isin", "ISIN",
		"The ISIN identifier", NULL,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:cik:
	 *
	 * The SEC Central Index Key of the issuer, which SEC EDGAR needs.
	 */
	properties[PROP_CIK] = g_param_spec_string("cik", "CIK",
		"The SEC Central Index Key", NULL,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);

	/**
	 * TickerInstrument:kind:
	 *
	 * What the instrument is; fixed by its class.
	 */
	properties[PROP_KIND] = g_param_spec_enum("kind", "Kind",
		"What the instrument is", TICKER_TYPE_INSTRUMENT_KIND,
		TICKER_INSTRUMENT_KIND_UNKNOWN, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

	g_object_class_install_properties(object_class, N_PROPS, properties);
}

static void
ticker_instrument_init(
	TickerInstrument *self
){
	(void)self;
}

/**
 * ticker_instrument_get_kind:
 * @self: an instrument
 *
 * Returns: what the instrument is
 */
TickerInstrumentKind
ticker_instrument_get_kind(
	TickerInstrument *self
){
	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), TICKER_INSTRUMENT_KIND_UNKNOWN);

	return TICKER_INSTRUMENT_GET_CLASS(self)->kind;
}

/**
 * ticker_instrument_get_symbol:
 * @self: an instrument
 *
 * Returns: (transfer none): the normalised trading symbol
 */
const gchar *
ticker_instrument_get_symbol(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->symbol;
}

/**
 * ticker_instrument_get_name:
 * @self: an instrument
 *
 * Returns: (transfer none) (nullable): the name
 */
const gchar *
ticker_instrument_get_name(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->name;
}

/**
 * ticker_instrument_set_name:
 * @self: an instrument
 * @name: (nullable): the name
 *
 * Sets #TickerInstrument:name.
 */
void
ticker_instrument_set_name(
	TickerInstrument *self,
	const gchar      *name
){
	TickerInstrumentPrivate *priv;

	g_return_if_fail(TICKER_IS_INSTRUMENT(self));

	priv = ticker_instrument_get_instance_private(self);
	replace_string(self, &priv->name, name, properties[PROP_NAME]);
}

/**
 * ticker_instrument_get_exchange:
 * @self: an instrument
 *
 * Returns: (transfer none) (nullable): the listing exchange
 */
const gchar *
ticker_instrument_get_exchange(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->exchange;
}

/**
 * ticker_instrument_set_exchange:
 * @self: an instrument
 * @exchange: (nullable): the listing exchange
 *
 * Sets #TickerInstrument:exchange.
 */
void
ticker_instrument_set_exchange(
	TickerInstrument *self,
	const gchar      *exchange
){
	TickerInstrumentPrivate *priv;

	g_return_if_fail(TICKER_IS_INSTRUMENT(self));

	priv = ticker_instrument_get_instance_private(self);
	replace_string(self, &priv->exchange, exchange, properties[PROP_EXCHANGE]);
}

/**
 * ticker_instrument_get_currency:
 * @self: an instrument
 *
 * Returns: (transfer none): the quote currency
 */
const gchar *
ticker_instrument_get_currency(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->currency;
}

/**
 * ticker_instrument_set_currency:
 * @self: an instrument
 * @currency: an ISO 4217 code
 *
 * Sets #TickerInstrument:currency. %NULL restores "USD"; a malformed code
 * is a programming error and is ignored with a warning.
 */
void
ticker_instrument_set_currency(
	TickerInstrument *self,
	const gchar      *currency
){
	TickerInstrumentPrivate *priv;

	g_return_if_fail(TICKER_IS_INSTRUMENT(self));

	if (currency == NULL)
		currency = "USD";
	g_return_if_fail(ticker_currency_is_valid(currency));

	priv = ticker_instrument_get_instance_private(self);
	replace_string(self, &priv->currency, currency, properties[PROP_CURRENCY]);
}

/**
 * ticker_instrument_get_cusip:
 * @self: an instrument
 *
 * Returns: (transfer none) (nullable): the CUSIP
 */
const gchar *
ticker_instrument_get_cusip(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->cusip;
}

/**
 * ticker_instrument_get_isin:
 * @self: an instrument
 *
 * Returns: (transfer none) (nullable): the ISIN
 */
const gchar *
ticker_instrument_get_isin(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->isin;
}

/**
 * ticker_instrument_get_cik:
 * @self: an instrument
 *
 * Returns: (transfer none) (nullable): the SEC Central Index Key
 */
const gchar *
ticker_instrument_get_cik(
	TickerInstrument *self
){
	TickerInstrumentPrivate *priv;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	priv = ticker_instrument_get_instance_private(self);
	return priv->cik;
}

/**
 * ticker_instrument_get_display_name:
 * @self: an instrument
 *
 * A one-line name for lists, from #TickerInstrumentClass.get_display_name.
 *
 * Returns: (transfer full): the name
 */
gchar *
ticker_instrument_get_display_name(
	TickerInstrument *self
){
	TickerInstrumentClass *klass;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	klass = TICKER_INSTRUMENT_GET_CLASS(self);
	if (klass->get_display_name == NULL)
		return ticker_instrument_real_get_display_name(self);
	return klass->get_display_name(self);
}

/**
 * ticker_instrument_get_multiplier:
 * @self: an instrument
 * @multiplier: (out caller-allocates): units of the underlying per unit held
 *
 * The contract multiplier: 1 for shares and funds; a subclass for a
 * derivative overrides it.
 */
void
ticker_instrument_get_multiplier(
	TickerInstrument *self,
	TickerDecimal    *multiplier
){
	TickerInstrumentClass *klass;

	g_return_if_fail(TICKER_IS_INSTRUMENT(self));
	g_return_if_fail(multiplier != NULL);

	klass = TICKER_INSTRUMENT_GET_CLASS(self);
	if (klass->get_multiplier == NULL)
		ticker_instrument_real_get_multiplier(self, multiplier);
	else
		klass->get_multiplier(self, multiplier);
}

/**
 * ticker_instrument_dup_underlying_symbol:
 * @self: an instrument
 *
 * Returns: (transfer full) (nullable): the symbol a derivative is written
 *   on, or %NULL for anything else
 */
gchar *
ticker_instrument_dup_underlying_symbol(
	TickerInstrument *self
){
	TickerInstrumentClass *klass;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), NULL);

	klass = TICKER_INSTRUMENT_GET_CLASS(self);
	if (klass->dup_underlying_symbol == NULL)
		return NULL;
	return klass->dup_underlying_symbol(self);
}

/**
 * ticker_instrument_value_position:
 * @self: an instrument
 * @quantity: the quantity held (negative for a short position)
 * @price: the price of one unit
 * @value: (out caller-allocates): quantity x price x multiplier
 * @error: return location for a %TICKER_ERROR_OVERFLOW error
 *
 * The market value of a position in @self.
 *
 * Returns: %FALSE on overflow
 */
gboolean
ticker_instrument_value_position(
	TickerInstrument     *self,
	const TickerDecimal  *quantity,
	const TickerDecimal  *price,
	TickerDecimal        *value,
	GError              **error
){
	TickerDecimal multiplier;
	TickerDecimal gross;
	TickerDecimal result;

	g_return_val_if_fail(TICKER_IS_INSTRUMENT(self), FALSE);
	g_return_val_if_fail(quantity != NULL && price != NULL && value != NULL, FALSE);

	ticker_instrument_get_multiplier(self, &multiplier);
	if (!ticker_decimal_mul(quantity, price, &gross, error))
		return FALSE;
	if (!ticker_decimal_mul(&gross, &multiplier, &result, error))
		return FALSE;
	*value = result;
	return TRUE;
}

/**
 * ticker_symbol_is_valid:
 * @symbol: (nullable): a symbol
 *
 * Whether @symbol is a plausible trading symbol: 1 to 24 characters of
 * upper-case letters, digits and the punctuation providers use in symbols
 * ('.', '-', '^' for indices, '=' for futures and currencies, '/' and
 * ' ' for some options). Run ticker_symbol_normalize() first on user input.
 *
 * Returns: %TRUE for a plausible symbol
 */
gboolean
ticker_symbol_is_valid(
	const gchar *symbol
){
	gsize length;
	gsize i;

	if (symbol == NULL)
		return FALSE;
	length = strlen(symbol);
	if (length == 0 || length > TICKER_SYMBOL_MAX)
		return FALSE;
	if (symbol[0] == ' ' || symbol[length - 1] == ' ')
		return FALSE;
	for (i = 0; i < length; i++) {
		gchar c;

		c = symbol[i];
		if (!g_ascii_isupper(c) && !g_ascii_isdigit(c) && strchr(".-^=/ ", c) == NULL)
			return FALSE;
	}
	return TRUE;
}

/**
 * ticker_symbol_normalize:
 * @symbol: (nullable): a symbol as a person typed it
 *
 * Trims blanks and upper-cases ASCII letters: " schd " becomes "SCHD".
 *
 * Returns: (transfer full) (nullable): the normalised symbol, or %NULL for
 *   %NULL
 */
gchar *
ticker_symbol_normalize(
	const gchar *symbol
){
	gchar *copy;

	if (symbol == NULL)
		return NULL;
	copy = g_strstrip(g_ascii_strup(symbol, -1));
	return copy;
}

/*
 * ensure_builtin_kinds:
 * Registers the kinds libticker implements, once.
 */
static void
ensure_builtin_kinds(
	void
){
	static gsize done = 0;

	if (g_once_init_enter(&done)) {
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_EQUITY, TICKER_TYPE_EQUITY, NULL);
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_FUND, TICKER_TYPE_FUND, NULL);
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_CASH_EQUIVALENT,
			TICKER_TYPE_CASH_EQUIVALENT, NULL);
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_INDEX, TICKER_TYPE_INDEX, NULL);
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_OPTION, TICKER_TYPE_OPTION, NULL);
		ticker_instrument_kind_register(TICKER_INSTRUMENT_KIND_FUTURE, TICKER_TYPE_FUTURE, NULL);
		g_once_init_leave(&done, 1);
	}
}

/**
 * ticker_instrument_kind_register:
 * @kind: a kind
 * @type: a concrete #TickerInstrument subtype whose class has @kind
 * @error: return location for a %TICKER_ERROR error
 *
 * Makes @type the implementation of @kind, so ticker_instrument_new()
 * creates it. This is how an extension adds options or futures. A kind
 * is registered once; registering it again is a %TICKER_ERROR_CONFLICT.
 *
 * Returns: %TRUE when @type is now the implementation of @kind
 */
gboolean
ticker_instrument_kind_register(
	TickerInstrumentKind   kind,
	GType                  type,
	GError               **error
){
	TickerInstrumentClass *klass;
	gboolean registered;

	g_return_val_if_fail(g_type_is_a(type, TICKER_TYPE_INSTRUMENT), FALSE);
	g_return_val_if_fail(!G_TYPE_IS_ABSTRACT(type), FALSE);

	klass = g_type_class_ref(type);
	if (klass->kind != kind) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"%s does not implement the instrument kind it is registered for",
			g_type_name(type));
		g_type_class_unref(klass);
		return FALSE;
	}
	g_type_class_unref(klass);

	g_mutex_lock(&registry_lock);
	if (registry == NULL)
		registry = g_hash_table_new(g_direct_hash, g_direct_equal);
	registered = !g_hash_table_contains(registry, GINT_TO_POINTER(kind));
	if (registered)
		g_hash_table_insert(registry, GINT_TO_POINTER(kind), GSIZE_TO_POINTER(type));
	g_mutex_unlock(&registry_lock);

	if (!registered)
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_CONFLICT,
			"the instrument kind is already implemented");
	return registered;
}

/**
 * ticker_instrument_kind_lookup:
 * @kind: a kind
 *
 * The type implementing @kind.
 *
 * Returns: the type, or %G_TYPE_INVALID when nothing implements @kind
 */
GType
ticker_instrument_kind_lookup(
	TickerInstrumentKind kind
){
	GType type;

	ensure_builtin_kinds();

	g_mutex_lock(&registry_lock);
	type = registry != NULL ?
		(GType)GPOINTER_TO_SIZE(g_hash_table_lookup(registry, GINT_TO_POINTER(kind))) :
		G_TYPE_INVALID;
	g_mutex_unlock(&registry_lock);
	return type;
}

/**
 * ticker_instrument_new:
 * @kind: the kind of instrument
 * @symbol: its trading symbol; normalised
 * @error: return location for a %TICKER_ERROR error
 *
 * Creates an instrument of whatever type implements @kind.
 *
 * Returns: (transfer full) (nullable): the instrument, or %NULL with
 *   %TICKER_ERROR_INVALID_ARGUMENT for a bad symbol or
 *   %TICKER_ERROR_UNSUPPORTED for a kind nothing implements
 */
TickerInstrument *
ticker_instrument_new(
	TickerInstrumentKind   kind,
	const gchar           *symbol,
	GError               **error
){
	g_autofree gchar *normal = NULL;
	GType type;

	normal = ticker_symbol_normalize(symbol);
	if (!ticker_symbol_is_valid(normal)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a valid symbol", symbol != NULL ? symbol : "(null)");
		return NULL;
	}
	type = ticker_instrument_kind_lookup(kind);
	if (type == G_TYPE_INVALID) {
		GEnumClass *klass;
		GEnumValue *value;

		klass = g_type_class_ref(TICKER_TYPE_INSTRUMENT_KIND);
		value = g_enum_get_value(klass, kind);
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_UNSUPPORTED,
			"instruments of kind '%s' are not supported yet",
			value != NULL ? value->value_nick : "?");
		g_type_class_unref(klass);
		return NULL;
	}
	return g_object_new(type, "symbol", normal, NULL);
}
