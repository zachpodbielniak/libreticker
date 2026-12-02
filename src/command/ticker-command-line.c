/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-line.c - commands as words: a command line generated from
 * the command registry, shared by every client that takes typed commands
 * (the CLI's arguments, the TUI's ':' line, later cmacs).
 *
 * The words name a command ("quote get", or "quote.get"), then its
 * arguments:
 *
 *   --name VALUE, --name=VALUE    any parameter; '-' and '_' are the same
 *   --switch, --no-switch         booleans
 *   --name A --name B, --name A,B lists (repeat, or separate with commas)
 *   VALUE ...                     positional parameters, in declared order;
 *                                 a positional list takes the rest
 *   --                            everything after is positional
 *   -h, --help                    this command's help
 *
 * Values are passed through as text; the registry converts and checks
 * them, so the CLI and every other client accept exactly the same input.
 */

#include <string.h>

#include "ticker.h"

/* the placeholder shown for a parameter's value in help */
static const gchar *
value_placeholder(
	GParamSpec *pspec
){
	GType type;

	type = G_PARAM_SPEC_VALUE_TYPE(pspec);
	switch (ticker_param_get_kind(pspec)) {
	case TICKER_PARAM_KIND_SYMBOL:
		return "SYMBOL";
	case TICKER_PARAM_KIND_SYMBOLS:
		return "SYMBOLS";
	case TICKER_PARAM_KIND_DAY:
		return "DATE";
	case TICKER_PARAM_KIND_DECIMAL:
		return "AMOUNT";
	case TICKER_PARAM_KIND_QUERY:
		return "LQL";
	case TICKER_PARAM_KIND_PATH:
		return "FILE";
	case TICKER_PARAM_KIND_PLAIN:
		break;
	}
	if (type == G_TYPE_INT || type == G_TYPE_INT64)
		return "N";
	if (type == G_TYPE_DOUBLE)
		return "NUMBER";
	if (G_TYPE_IS_ENUM(type))
		return "CHOICE";
	if (type == G_TYPE_STRV)
		return "VALUES";
	return "TEXT";
}

/* the parameter as an option name: underscores become dashes */
static gchar *
option_name(
	GParamSpec *pspec
){
	return g_strdelimit(g_strdup(g_param_spec_get_name(pspec)), "_", '-');
}

/* the next positional parameter at or after *@index */
static GParamSpec *
next_positional(
	TickerCommand *command,
	guint         *index
){
	GPtrArray *params;

	params = ticker_command_get_params(command);
	while (*index < params->len) {
		GParamSpec *pspec;

		pspec = g_ptr_array_index(params, *index);
		if ((ticker_param_get_flags(pspec) & TICKER_PARAM_FLAG_POSITIONAL) != 0)
			return pspec;
		(*index)++;
	}
	return NULL;
}

/* gives @value to the positional parameters, in order */
static gboolean
add_positional(
	TickerCommand         *command,
	TickerCommandRequest  *request,
	guint                 *index,
	const gchar           *value,
	GError               **error
){
	GParamSpec *pspec;

	pspec = next_positional(command, index);
	if (pspec == NULL) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"unexpected argument '%s' (see 'libreticker %s --help')", value,
			ticker_command_get_name(command));
		return FALSE;
	}
	if (G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_STRV) {
		/* a list takes this and every later positional value */
		ticker_command_request_append_text(request, g_param_spec_get_name(pspec), value);
		return TRUE;
	}
	ticker_command_request_set_text(request, g_param_spec_get_name(pspec), value);
	(*index)++;
	return TRUE;
}

/* the option names of @command, for an "unknown option" message */
static gchar *
option_names(
	TickerCommand *command
){
	GPtrArray *params;
	GString *out;
	guint i;

	params = ticker_command_get_params(command);
	out = g_string_new(NULL);
	for (i = 0; i < params->len; i++) {
		g_autofree gchar *name = option_name(g_ptr_array_index(params, i));

		g_string_append_printf(out, "%s--%s", i > 0 ? ", " : "", name);
	}
	if (params->len == 0)
		g_string_append(out, "none");
	return g_string_free(out, FALSE);
}

/* ---------------------------------------------------------------------------
 * Groups: the first word of the commands ("dividends" of dividends.list)
 * ------------------------------------------------------------------------- */

/* what each group is for, shown above its commands */
static const struct
{
	const gchar *group;
	const gchar *about;
} group_about[] = {
	{ "account", "Brokerage accounts: add, change, list and close them. Their transactions come from 'import' and 'transaction'." },
	{ "alert", "Alerts on prices, moves, yields, ex-dividend days and portfolio drift; 'alert check' runs them (libretickerd does it on a schedule)." },
	{ "chat", "Chat with a CLI agent (Claude Code, Codex, OpenCode, ...) that can look things up and act in libreticker through its MCP server, within the session's permission." },
	{ "command", "The command system itself: every command, its parameters and their JSON schema, as clients and agents see them." },
	{ "config", "The configuration in effect (config.yaml), with its defaults." },
	{ "dashboard", "Dashboards: widgets laid out on a grid, shown in the GTK and TUI clients or rendered here as text." },
	{ "dividends", "Dividends: a symbol's payment history, what it says (growth, streaks, yield, payout ratio), the payments to expect, and for REITs the payout over FFO and AFFO instead of EPS." },
	{ "docs", "Reference documentation generated from the commands." },
	{ "forecast", "Forecasts of a metric (price, dividend, EPS, ...) from its history." },
	{ "fundamentals", "Fundamental metrics of a symbol: P/E, EPS, yield, payout ratio, market cap, ..." },
	{ "future", "Futures: the contract catalog and a contract's quote, multiplier and expiry." },
	{ "gains", "Realized gains from the accounts' sales." },
	{ "history", "Daily price history." },
	{ "holdings", "What the accounts hold now, valued." },
	{ "import", "Import broker exports (Fidelity CSV, ...) into accounts." },
	{ "income", "Dividend and interest income received, by period." },
	{ "lots", "Tax lots of the accounts' holdings." },
	{ "metric", "A reported metric's history (SEC filings: EPS, revenue, net income, ...)." },
	{ "option", "Options: chains, quotes, pricing (Black-Scholes-Merton, binomial) and implied volatility." },
	{ "plugin", "Provider plugins: which are loaded and where they are looked for." },
	{ "portfolio", "Portfolios: target allocations over accounts, their drift and the trades that rebalance them." },
	{ "profile", "A symbol's profile: name, kind, exchange, sector, industry." },
	{ "provider", "Market data providers and what each can supply." },
	{ "query", "LQL queries over libreticker's data." },
	{ "quote", "Latest quotes." },
	{ "screen", "Screens: saved LQL queries that pick symbols." },
	{ "search", "Find symbols by name or ticker." },
	{ "splits", "Stock splits of a symbol." },
	{ "strategy", "Investment strategies: allocations to compare, backtest and project (Monte Carlo)." },
	{ "tag", "Tags on symbols, for selecting them in queries and screens (tag: \"reit\")." },
	{ "theme", "Colour themes of the GTK and TUI clients." },
	{ "transaction", "The transactions of an account: add, change and list them." },
	{ "version", "libreticker's version." },
	{ "watchlist", "Watchlists: named lists of symbols." },
	{ "widget", "Widgets: an LQL query and how to show its result, the pieces of dashboards." },
};

/* the commands of @group, sorted by name; empty when it has none */
static GPtrArray *
group_commands(
	TickerCommandRegistry *registry,
	const gchar           *group
){
	g_autoptr(GPtrArray) all = NULL;
	g_autofree gchar *prefix = NULL;
	GPtrArray *found;
	guint i;

	prefix = g_strdelimit(g_strdup_printf("%s.", group), "-", '_');
	all = ticker_command_registry_list(registry);
	found = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < all->len; i++)
		if (g_str_has_prefix(ticker_command_get_name(g_ptr_array_index(all, i)), prefix))
			g_ptr_array_add(found, g_object_ref(g_ptr_array_index(all, i)));
	return found;
}

/* @word as a group name if commands start with it, else NULL */
static gchar *
find_group(
	TickerCommandRegistry *registry,
	const gchar           *word
){
	g_autoptr(GPtrArray) commands = NULL;
	g_autofree gchar *lower = NULL;

	if (word == NULL || *word == '\0' || *word == '-' || strchr(word, '.') != NULL)
		return NULL;
	lower = g_strdelimit(g_ascii_strdown(word, -1), "-", '_');
	commands = group_commands(registry, lower);
	return commands->len > 0 ? g_steal_pointer(&lower) : NULL;
}

/* the words after a group's name: "verb verb ..." for an error */
static gchar *
group_verbs(
	TickerCommandRegistry *registry,
	const gchar           *group
){
	g_autoptr(GPtrArray) commands = NULL;
	GString *out;
	guint i;

	commands = group_commands(registry, group);
	out = g_string_new(NULL);
	for (i = 0; i < commands->len; i++) {
		const gchar *name = ticker_command_get_name(g_ptr_array_index(commands, i));

		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", name + strlen(group) + 1);
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_command_line_parse:
 * @registry: the commands
 * @words: (array zero-terminated=1): the words after the global options
 * @origin: (nullable): the client the request comes from ("cli", "tui");
 *   %NULL for "cli"
 * @parse: (out caller-allocates): what they ask for
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Returns: %FALSE on an unknown command, option or extra argument
 */
gboolean
ticker_command_line_parse(
	TickerCommandRegistry  *registry,
	const gchar * const    *words,
	const gchar            *origin,
	TickerCommandLine      *parse,
	GError                **error
){
	g_autoptr(TickerCommandRequest) request = NULL;
	TickerCommand *command;
	gboolean options_done;
	guint consumed;
	guint positional;
	guint i;

	parse->request = NULL;
	parse->help_command = NULL;
	parse->help_group = NULL;
	if (words == NULL || words[0] == NULL)
		return TRUE;

	/* "help [COMMAND WORDS]", "help GROUP" */
	if (strcmp(words[0], "help") == 0) {
		g_autofree gchar *group = NULL;

		if (words[1] == NULL)
			return TRUE;
		command = ticker_command_registry_resolve_words(registry, words + 1, &consumed);
		if (command != NULL) {
			parse->help_command = g_object_ref(command);
			return TRUE;
		}
		group = find_group(registry, words[1]);
		if (group != NULL && words[2] == NULL) {
			parse->help_group = g_steal_pointer(&group);
			return TRUE;
		}
		if (group != NULL) {
			g_autofree gchar *verbs = group_verbs(registry, group);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s %s' is not a command: '%s' has %s (see 'libreticker %s --help')",
				words[1], words[2], words[1], verbs, words[1]);
			return FALSE;
		}
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"there is no command '%s' (see 'libreticker --help')", words[1]);
		return FALSE;
	}

	command = ticker_command_registry_resolve_words(registry, words, &consumed);
	if (command == NULL) {
		g_autofree gchar *typed = g_strjoinv(" ", (gchar **)words);
		g_autofree gchar *group = find_group(registry, words[0]);

		/* a group alone, or asking for its help: what it has */
		if (group != NULL && (words[1] == NULL || strcmp(words[1], "--help") == 0 ||
		    strcmp(words[1], "-h") == 0)) {
			parse->help_group = g_steal_pointer(&group);
			return TRUE;
		}
		/* a group with a verb it does not have */
		if (group != NULL) {
			g_autofree gchar *verbs = group_verbs(registry, group);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' is not a command: '%s' has %s (see 'libreticker %s --help')",
				typed, words[0], verbs, words[0]);
			return FALSE;
		}
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a command (see 'libreticker --help' or 'libreticker command list')",
			typed);
		return FALSE;
	}

	request = ticker_command_request_new(ticker_command_get_name(command));
	ticker_command_request_set_origin(request, origin != NULL ? origin : "cli");
	options_done = FALSE;
	positional = 0;
	for (i = consumed; words[i] != NULL; i++) {
		const gchar *word;
		g_autofree gchar *name = NULL;
		const gchar *value;
		GParamSpec *pspec;
		gchar *equals;

		word = words[i];
		if (options_done || word[0] != '-' || strcmp(word, "-") == 0 ||
		    (word[1] != '-' && strcmp(word, "-h") != 0)) {
			/* a value: "-6m" or "-1.5" are values, not options */
			if (!add_positional(command, request, &positional, word, error))
				return FALSE;
			continue;
		}
		if (strcmp(word, "--") == 0) {
			options_done = TRUE;
			continue;
		}
		if (strcmp(word, "-h") == 0 || strcmp(word, "--help") == 0) {
			parse->help_command = g_object_ref(command);
			return TRUE;
		}

		name = g_strdup(word + 2);
		value = NULL;
		equals = strchr(name, '=');
		if (equals != NULL) {
			*equals = '\0';
			value = equals + 1;
		}
		pspec = ticker_command_find_param(command, name);

		/* --no-switch */
		if (pspec == NULL && g_str_has_prefix(name, "no-") && value == NULL) {
			GParamSpec *negated = ticker_command_find_param(command, name + 3);

			if (negated != NULL && G_PARAM_SPEC_VALUE_TYPE(negated) == G_TYPE_BOOLEAN) {
				ticker_command_request_set_text(request, g_param_spec_get_name(negated), "false");
				continue;
			}
		}
		if (pspec == NULL) {
			g_autofree gchar *known = option_names(command);

			g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' has no option --%s (it takes: %s)", ticker_command_get_name(command),
				name, known);
			return FALSE;
		}
		if (G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_BOOLEAN) {
			ticker_command_request_set_text(request, g_param_spec_get_name(pspec),
				value != NULL ? value : "true");
			continue;
		}
		if (value == NULL) {
			if (words[i + 1] == NULL) {
				g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
					"--%s needs a value", name);
				return FALSE;
			}
			value = words[++i];
		}
		if (G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_STRV)
			ticker_command_request_append_text(request, g_param_spec_get_name(pspec), value);
		else
			ticker_command_request_set_text(request, g_param_spec_get_name(pspec), value);
	}
	parse->request = g_steal_pointer(&request);
	return TRUE;
}

/**
 * ticker_command_line_clear:
 * @parse: a parse
 *
 * Frees what ticker_command_line_parse() filled in.
 */
void
ticker_command_line_clear(
	TickerCommandLine *parse
){
	g_clear_pointer(&parse->request, ticker_command_request_unref);
	g_clear_object(&parse->help_command);
	g_clear_pointer(&parse->help_group, g_free);
}

/* a default value as help shows it, or NULL */
static gchar *
default_text(
	GParamSpec *pspec
){
	const GValue *def;
	GType type;

	type = G_PARAM_SPEC_VALUE_TYPE(pspec);
	def = g_param_spec_get_default_value(pspec);
	if (type == G_TYPE_STRV || type == G_TYPE_BOOLEAN)
		return NULL;
	if (type == G_TYPE_STRING)
		return g_value_get_string(def) != NULL ? g_strdup(g_value_get_string(def)) : NULL;
	if (G_TYPE_IS_ENUM(type)) {
		GEnumClass *klass = g_type_class_ref(type);
		GEnumValue *value = g_enum_get_value(klass, g_value_get_enum(def));
		gchar *text = value != NULL ? g_strdup(value->value_nick) : NULL;

		g_type_class_unref(klass);
		return text;
	}
	if (type == G_TYPE_INT64)
		return g_strdup_printf("%" G_GINT64_FORMAT, g_value_get_int64(def));
	if (type == G_TYPE_INT)
		return g_strdup_printf("%d", g_value_get_int(def));
	if (type == G_TYPE_DOUBLE)
		return g_strdup_printf("%g", g_value_get_double(def));
	return NULL;
}

/* appends one help line: the left column padded to 28 cells */
static void
append_help_line(
	GString     *out,
	const gchar *left,
	const gchar *right
){
	glong width;

	width = g_utf8_strlen(left, -1);
	g_string_append_printf(out, "  %s", left);
	if (width >= 26)
		g_string_append_printf(out, "\n  %26s", "");
	else
		g_string_append_printf(out, "%*s", (gint)(26 - width), "");
	g_string_append_printf(out, "  %s\n", right);
}

/* "libreticker WORDS [OPTIONS] POSITIONAL..." for @command: options first,
 * then the positional parameters, optional ones in brackets */
static gchar *
command_usage(
	TickerCommand *command
){
	g_autofree gchar *words = NULL;
	GPtrArray *params;
	GString *usage;
	gboolean any_option;
	guint i;

	words = g_strdelimit(g_strdup(ticker_command_get_name(command)), ".", ' ');
	params = ticker_command_get_params(command);
	usage = g_string_new(NULL);
	g_string_append_printf(usage, "libreticker %s", words);
	any_option = FALSE;
	for (i = 0; i < params->len; i++)
		if ((ticker_param_get_flags(g_ptr_array_index(params, i)) & TICKER_PARAM_FLAG_POSITIONAL) == 0)
			any_option = TRUE;
	if (any_option)
		g_string_append(usage, " [OPTIONS]");
	for (i = 0; i < params->len; i++) {
		GParamSpec *pspec = g_ptr_array_index(params, i);
		TickerParamFlags flags = ticker_param_get_flags(pspec);
		g_autofree gchar *upper = NULL;

		if ((flags & TICKER_PARAM_FLAG_POSITIONAL) == 0)
			continue;
		upper = g_ascii_strup(g_param_spec_get_name(pspec), -1);
		g_string_append_printf(usage, (flags & TICKER_PARAM_FLAG_REQUIRED) ? " %s%s" : " [%s%s]",
			upper, G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_STRV ? "..." : "");
	}
	return g_string_free(usage, FALSE);
}

#define GLOBAL_OPTIONS_HELP \
	"\nGlobal options (before the command): --format text|yaml|json|csv, --database FILE,\n" \
	"--config FILE, --demo, --no-demo, --yes, --quiet. See 'libreticker --help'.\n"

/**
 * ticker_command_line_group_help:
 * @registry: the commands
 * @group: a group: the first word of its commands ("dividends")
 *
 * The help of `libreticker GROUP` (or `GROUP --help`, `help GROUP`): what
 * the group is for, each of its commands with its summary and usage, an
 * example of each, and where to look next.
 *
 * Returns: (transfer full) (nullable): the help, or %NULL when no command
 *   is in @group
 */
gchar *
ticker_command_line_group_help(
	TickerCommandRegistry *registry,
	const gchar           *group
){
	g_autoptr(GPtrArray) commands = NULL;
	g_autofree gchar *words = NULL;
	GString *out;
	guint i;

	g_return_val_if_fail(TICKER_IS_COMMAND_REGISTRY(registry), NULL);
	g_return_val_if_fail(group != NULL, NULL);

	commands = group_commands(registry, group);
	if (commands->len == 0)
		return NULL;
	words = g_strdelimit(g_strdup(group), "_", '-');

	/* what it is for */
	out = g_string_new(NULL);
	g_string_append_printf(out, "Usage: libreticker %s COMMAND [OPTIONS] [ARGUMENTS]\n", words);
	for (i = 0; i < G_N_ELEMENTS(group_about); i++)
		if (strcmp(group_about[i].group, group) == 0)
			g_string_append_printf(out, "\n%s\n", group_about[i].about);

	/* each command: its summary, then how it is typed */
	g_string_append(out, "\nCommands:\n");
	for (i = 0; i < commands->len; i++) {
		TickerCommand *command = g_ptr_array_index(commands, i);

		append_help_line(out, ticker_command_get_name(command) + strlen(group) + 1,
			ticker_command_get_summary(command));
	}
	g_string_append(out, "\nUsage of each:\n");
	for (i = 0; i < commands->len; i++) {
		g_autofree gchar *usage = command_usage(g_ptr_array_index(commands, i));

		g_string_append_printf(out, "  %s\n", usage);
	}

	/* the first example of each */
	g_string_append(out, "\nExamples:\n");
	for (i = 0; i < commands->len; i++) {
		const gchar * const *examples = ticker_command_get_examples(g_ptr_array_index(commands, i));

		if (examples[0] != NULL)
			g_string_append_printf(out, "  %s\n", examples[0]);
	}
	g_string_append_printf(out,
		"\nRun 'libreticker %s COMMAND --help' for a command's arguments, defaults and more examples.\n", words);
	g_string_append(out, GLOBAL_OPTIONS_HELP);
	return g_string_free(out, FALSE);
}

/**
 * ticker_command_line_help:
 * @command: a command
 *
 * Returns: (transfer full): the help of `libreticker <command> --help`
 */
gchar *
ticker_command_line_help(
	TickerCommand *command
){
	g_autofree gchar *usage = NULL;
	GPtrArray *params;
	GString *out;
	const gchar * const *examples;
	guint i;

	params = ticker_command_get_params(command);
	usage = command_usage(command);

	out = g_string_new(NULL);
	g_string_append_printf(out, "Usage: %s\n\n%s\n", usage, ticker_command_get_summary(command));
	if (ticker_command_get_description(command) != NULL)
		g_string_append_printf(out, "\n%s\n", ticker_command_get_description(command));

	if (params->len > 0) {
		g_string_append(out, "\nArguments:\n");
		for (i = 0; i < params->len; i++) {
			GParamSpec *pspec = g_ptr_array_index(params, i);
			TickerParamFlags flags = ticker_param_get_flags(pspec);
			g_autofree gchar *name = option_name(pspec);
			g_autofree gchar *left = NULL;
			g_autofree gchar *def = default_text(pspec);
			g_autoptr(GString) right = g_string_new(g_param_spec_get_blurb(pspec));

			if (G_PARAM_SPEC_VALUE_TYPE(pspec) == G_TYPE_BOOLEAN)
				left = g_strdup_printf("--%s", name);
			else if ((flags & TICKER_PARAM_FLAG_POSITIONAL) != 0)
				left = g_strdup_printf("[--%s] %s", name, value_placeholder(pspec));
			else
				left = g_strdup_printf("--%s %s", name, value_placeholder(pspec));
			if (flags & TICKER_PARAM_FLAG_REQUIRED)
				g_string_append(right, " (required)");
			if (G_TYPE_IS_ENUM(G_PARAM_SPEC_VALUE_TYPE(pspec))) {
				GEnumClass *klass = g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(pspec));
				guint j;

				g_string_append(right, "; one of:");
				for (j = 0; j < klass->n_values; j++)
					g_string_append_printf(right, " %s", klass->values[j].value_nick);
				g_type_class_unref(klass);
			}
			if (def != NULL)
				g_string_append_printf(right, " [default: %s]", def);
			append_help_line(out, left, right->str);
		}
	}

	examples = ticker_command_get_examples(command);
	if (examples[0] != NULL) {
		g_string_append(out, "\nExamples:\n");
		for (i = 0; examples[i] != NULL; i++)
			g_string_append_printf(out, "  %s\n", examples[i]);
	}
	g_string_append(out, GLOBAL_OPTIONS_HELP);
	return g_string_free(out, FALSE);
}

/**
 * ticker_command_line_overview:
 * @registry: the commands
 *
 * Returns: (transfer full): every command by category, for --help
 */
gchar *
ticker_command_line_overview(
	TickerCommandRegistry *registry
){
	g_autoptr(GPtrArray) commands = NULL;
	GString *out;
	guint i;

	commands = ticker_command_registry_list(registry);
	out = g_string_new("Commands:\n");
	for (i = 0; i < commands->len; i++) {
		TickerCommand *command = g_ptr_array_index(commands, i);
		g_autofree gchar *words = g_strdelimit(g_strdup(ticker_command_get_name(command)), ".", ' ');

		append_help_line(out, words, ticker_command_get_summary(command));
	}
	g_string_append(out,
		"\nRun 'libreticker GROUP' (e.g. 'libreticker dividends') for what a group of commands does,\n"
		"and 'libreticker COMMAND --help' for a command's arguments and examples.\n"
		"\nExamples:\n"
		"  libreticker quote get SCHD O KO\n"
		"  libreticker dividends list O --from -2y\n"
		"  libreticker history get VOO --from -5y --format csv > voo.csv\n"
		"  libreticker --format json fundamentals get JNJ\n"
		"  libreticker command describe quote.get --schema\n");
	return g_string_free(out, FALSE);
}


/**
 * ticker_command_line_split:
 * @text: a typed command, quoted as a shell would ("quote get KO",
 *   "query run 'quotes \"O\"'")
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * Splits a line into the words ticker_command_line_parse() takes. Blank
 * text is no words.
 *
 * Returns: (transfer full) (nullable): the words
 */
GStrv
ticker_command_line_split(
	const gchar  *text,
	GError      **error
){
	g_autoptr(GError) cause = NULL;
	gchar **words = NULL;
	const gchar *p;

	g_return_val_if_fail(text != NULL, NULL);

	for (p = text; *p != '\0' && g_ascii_isspace(*p); p++)
		;
	if (*p == '\0')
		return g_new0(gchar *, 1);
	if (!g_shell_parse_argv(text, NULL, &words, &cause)) {
		g_set_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT, "cannot read the command: %s",
			cause->message);
		return NULL;
	}
	return words;
}
