/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-dbus.c - the command system over D-Bus (see ticker-dbus.h).
 *
 * Run parses its words with the same parser as the CLI and the TUI's ':'
 * line (ticker_command_line_parse()), invokes the command through the
 * context, and answers with the formatted result: a D-Bus client sees
 * exactly what "libreticker --format F WORDS..." would print. Method calls
 * are answered asynchronously, so a slow command never blocks others.
 */

#include <string.h>

#include "ticker.h"
#include "../config/ticker-yaml-private.h"

/* how long a client waits for one command: long enough for a backtest */
#define RUN_TIMEOUT_MSEC (10 * 60 * 1000)

static const gchar introspection_xml[] =
	"<node>"
	"  <interface name='" TICKER_DBUS_INTERFACE "'>"
	"    <method name='Run'>"
	"      <arg name='words' type='as' direction='in'/>"
	"      <arg name='confirmed' type='b' direction='in'/>"
	"      <arg name='format' type='s' direction='in'/>"
	"      <arg name='output' type='s' direction='out'/>"
	"      <arg name='warnings' type='as' direction='out'/>"
	"    </method>"
	"    <method name='ListCommands'>"
	"      <arg name='names' type='as' direction='out'/>"
	"    </method>"
	"    <signal name='Event'>"
	"      <arg name='kind' type='s'/>"
	"      <arg name='symbol' type='s'/>"
	"      <arg name='detail' type='s'/>"
	"    </signal>"
	"    <property name='Version' type='s' access='read'/>"
	"  </interface>"
	"</node>";

struct _TickerDBusService
{
	GObject parent_instance;

	TickerContext   *context;
	GDBusConnection *connection;
	guint            registration;
	gulong           event_handler;
};

G_DEFINE_FINAL_TYPE(TickerDBusService, ticker_dbus_service, G_TYPE_OBJECT)

/* ---------------------------------------------------------------------------
 * Errors
 * ------------------------------------------------------------------------- */

/* "invalid-argument" -> "InvalidArgument", the D-Bus convention for error names */
static gchar *
error_name(
	const gchar *nick
){
	GString *name = g_string_new(TICKER_DBUS_INTERFACE ".Error.");
	gboolean upper = TRUE;

	for (; *nick != '\0'; nick++) {
		if (*nick == '-' || *nick == '_') {
			upper = TRUE;
			continue;
		}
		g_string_append_c(name, upper ? g_ascii_toupper(*nick) : *nick);
		upper = FALSE;
	}
	return g_string_free(name, FALSE);
}

/**
 * ticker_dbus_error_ensure:
 *
 * Registers a D-Bus error name for every %TICKER_ERROR code, so an error a
 * service returns arrives in the TICKER_ERROR domain with its code. Both
 * the service and ticker_dbus_run_sync() call it; calling it again does
 * nothing.
 */
void
ticker_dbus_error_ensure(
	void
){
	static gsize registered = 0;

	if (g_once_init_enter(&registered)) {
		GEnumClass *codes = g_type_class_ref(TICKER_TYPE_ERROR);
		guint i;

		for (i = 0; i < codes->n_values; i++) {
			g_autofree gchar *name = error_name(codes->values[i].value_nick);

			g_dbus_error_register_error(TICKER_ERROR, codes->values[i].value, name);
		}
		g_type_class_unref(codes);
		g_once_init_leave(&registered, 1);
	}
}

/**
 * ticker_dbus_introspection_xml:
 *
 * Returns: the D-Bus introspection XML of the interface
 */
const gchar *
ticker_dbus_introspection_xml(
	void
){
	return introspection_xml;
}

static GDBusInterfaceInfo *
interface_info(
	void
){
	static GDBusNodeInfo *node = NULL;

	if (g_once_init_enter_pointer(&node)) {
		GDBusNodeInfo *parsed = g_dbus_node_info_new_for_xml(introspection_xml, NULL);

		g_assert(parsed != NULL);
		g_once_init_leave_pointer(&node, parsed);
	}
	return node->interfaces[0];
}

/* ---------------------------------------------------------------------------
 * GObject
 * ------------------------------------------------------------------------- */

static void
ticker_dbus_service_dispose(
	GObject *object
){
	TickerDBusService *self = TICKER_DBUS_SERVICE(object);

	ticker_dbus_service_unexport(self);
	g_clear_object(&self->context);

	G_OBJECT_CLASS(ticker_dbus_service_parent_class)->dispose(object);
}

static void
ticker_dbus_service_class_init(
	TickerDBusServiceClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = ticker_dbus_service_dispose;
}

static void
ticker_dbus_service_init(
	TickerDBusService *self
){
	(void)self;
}

/**
 * ticker_dbus_service_new:
 * @context: the context whose commands are offered
 *
 * Returns: (transfer full): a service, not exported yet
 */
TickerDBusService *
ticker_dbus_service_new(
	TickerContext *context
){
	TickerDBusService *self;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	self = g_object_new(TICKER_TYPE_DBUS_SERVICE, NULL);
	self->context = g_object_ref(context);
	ticker_dbus_error_ensure();
	return self;
}

/* ---------------------------------------------------------------------------
 * Run
 * ------------------------------------------------------------------------- */

typedef struct
{
	GDBusMethodInvocation *invocation;
	TickerOutputFormat     format;
	guint                  width;     /* text: the terminal's columns, 0 for no limit */
} RunCall;

static void
run_call_free(
	RunCall *call
){
	g_object_unref(call->invocation);
	g_free(call);
}

static void
answer(
	GDBusMethodInvocation *invocation,
	const gchar           *output,
	const gchar * const   *warnings
){
	static const gchar * const none[] = { NULL };

	g_dbus_method_invocation_return_value(invocation, g_variant_new("(s^as)", output != NULL ? output : "",
		warnings != NULL ? warnings : none));
}

static void
run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	RunCall *call = user_data;
	g_autoptr(TickerCommandResult) outcome = NULL;
	g_autofree gchar *output = NULL;
	GError *error = NULL;

	outcome = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	/* returning takes the handler's reference; run_call_free() drops ours */
	if (outcome == NULL) {
		g_dbus_method_invocation_take_error(call->invocation, error);
		run_call_free(call);
		return;
	}
	output = ticker_command_result_format_width(outcome, call->format, call->width);
	answer(call->invocation, output, ticker_command_result_get_warnings(outcome));
	run_call_free(call);
}

static void
handle_run(
	TickerDBusService     *self,
	GVariant              *parameters,
	GDBusMethodInvocation *invocation
){
	g_autofree const gchar **words = NULL;
	const gchar *format_name = NULL;
	gboolean confirmed = FALSE;
	TickerCommandLine parse = { NULL, NULL, NULL };
	GError *error = NULL;
	RunCall *call;
	gint format = TICKER_OUTPUT_FORMAT_TEXT;
	g_autofree gchar *nick = NULL;
	guint64 width = 0;
	gchar *colon;

	g_variant_get(parameters, "(^a&sb&s)", &words, &confirmed, &format_name);

	/* the format, text by default; "text:WIDTH" fits tables to a terminal */
	nick = g_strdup(format_name != NULL ? format_name : "");
	colon = strchr(nick, ':');
	if (colon != NULL) {
		*colon = '\0';
		if (strcmp(nick, "text") != 0 || !g_ascii_string_to_unsigned(colon + 1, 10, 1, 100000, &width, NULL)) {
			g_dbus_method_invocation_return_error(invocation, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
				"unknown format '%s' (text, text:WIDTH, yaml, json or csv)", format_name);
			return;
		}
	}
	if (*nick != '\0' && !ticker_enum_from_nick(TICKER_TYPE_OUTPUT_FORMAT, nick, &format)) {
		g_dbus_method_invocation_return_error(invocation, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"unknown format '%s' (text, text:WIDTH, yaml, json or csv)", format_name);
		return;
	}

	/* the words, as the CLI reads them; help answers at once */
	if (!ticker_command_line_parse(ticker_context_get_commands(self->context), words, "dbus", &parse, &error)) {
		g_dbus_method_invocation_take_error(invocation, error);
		return;
	}
	if (parse.request == NULL) {
		g_autofree gchar *help = parse.help_command != NULL ? ticker_command_line_help(parse.help_command) :
			parse.help_group != NULL ?
			ticker_command_line_group_help(ticker_context_get_commands(self->context), parse.help_group) :
			ticker_command_line_overview(ticker_context_get_commands(self->context));

		answer(invocation, help, NULL);
		ticker_command_line_clear(&parse);
		return;
	}

	ticker_command_request_set_confirmed(parse.request, confirmed);
	call = g_new0(RunCall, 1);
	call->invocation = g_object_ref(invocation);
	call->format = (TickerOutputFormat)format;
	call->width = (guint)width;
	ticker_context_invoke_async(self->context, parse.request, NULL, run_done, call);
	ticker_command_line_clear(&parse);
}

static void
handle_list_commands(
	TickerDBusService     *self,
	GDBusMethodInvocation *invocation
){
	g_autoptr(GPtrArray) commands = ticker_command_registry_list(ticker_context_get_commands(self->context));
	g_autoptr(GStrvBuilder) names = g_strv_builder_new();
	g_auto(GStrv) list = NULL;
	guint i;

	for (i = 0; i < commands->len; i++)
		g_strv_builder_add(names, ticker_command_get_name(g_ptr_array_index(commands, i)));
	list = g_strv_builder_end(names);
	g_dbus_method_invocation_return_value(invocation, g_variant_new("(^as)", list));
}

static void
method_call(
	GDBusConnection       *connection,
	const gchar           *sender,
	const gchar           *object_path,
	const gchar           *interface_name,
	const gchar           *method_name,
	GVariant              *parameters,
	GDBusMethodInvocation *invocation,
	gpointer               user_data
){
	(void)connection;
	(void)sender;
	(void)object_path;
	(void)interface_name;
	if (g_strcmp0(method_name, "Run") == 0)
		handle_run(user_data, parameters, invocation);
	else if (g_strcmp0(method_name, "ListCommands") == 0)
		handle_list_commands(user_data, invocation);
	else
		g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
			"no method %s", method_name);
}

static GVariant *
get_property(
	GDBusConnection  *connection,
	const gchar      *sender,
	const gchar      *object_path,
	const gchar      *interface_name,
	const gchar      *property_name,
	GError          **error,
	gpointer          user_data
){
	(void)connection;
	(void)sender;
	(void)object_path;
	(void)interface_name;
	(void)user_data;
	if (g_strcmp0(property_name, "Version") == 0)
		return g_variant_new_string(TICKER_VERSION_STRING);
	g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "no property %s", property_name);
	return NULL;
}

static const GDBusInterfaceVTable vtable = { method_call, get_property, NULL, { NULL } };

/* every context event as an Event signal */
static void
on_event(
	TickerContext *context,
	TickerEvent   *event,
	gpointer       user_data
){
	TickerDBusService *self = user_data;

	(void)context;
	if (self->connection == NULL)
		return;
	g_dbus_connection_emit_signal(self->connection, NULL, TICKER_DBUS_PATH, TICKER_DBUS_INTERFACE, "Event",
		g_variant_new("(sss)", ticker_enum_to_nick(TICKER_TYPE_EVENT_KIND, event->kind),
			event->symbol != NULL ? event->symbol : "", event->detail != NULL ? event->detail : ""), NULL);
}

/**
 * ticker_dbus_service_export:
 * @self: a service
 * @connection: the connection
 * @error: return location for an error
 *
 * Exports the interface at %TICKER_DBUS_PATH on @connection and starts
 * forwarding events. Owning %TICKER_DBUS_NAME is the caller's part.
 *
 * Returns: whether it was exported
 */
gboolean
ticker_dbus_service_export(
	TickerDBusService  *self,
	GDBusConnection    *connection,
	GError            **error
){
	g_return_val_if_fail(TICKER_IS_DBUS_SERVICE(self), FALSE);
	g_return_val_if_fail(G_IS_DBUS_CONNECTION(connection), FALSE);

	if (self->registration != 0) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_CONFLICT, "the service is already exported");
		return FALSE;
	}
	self->registration = g_dbus_connection_register_object(connection, TICKER_DBUS_PATH, interface_info(), &vtable,
		self, NULL, error);
	if (self->registration == 0)
		return FALSE;
	self->connection = g_object_ref(connection);
	self->event_handler = g_signal_connect(self->context, "event", G_CALLBACK(on_event), self);
	return TRUE;
}

/**
 * ticker_dbus_service_unexport:
 * @self: a service
 *
 * Takes the interface off its connection; calls in flight are still
 * answered.
 */
void
ticker_dbus_service_unexport(
	TickerDBusService *self
){
	g_return_if_fail(TICKER_IS_DBUS_SERVICE(self));

	if (self->event_handler != 0)
		g_signal_handler_disconnect(self->context, self->event_handler);
	self->event_handler = 0;
	if (self->registration != 0)
		g_dbus_connection_unregister_object(self->connection, self->registration);
	self->registration = 0;
	g_clear_object(&self->connection);
}

/* ---------------------------------------------------------------------------
 * The client side
 * ------------------------------------------------------------------------- */

/**
 * ticker_dbus_run_sync:
 * @connection: a connection to the bus libretickerd is on
 * @words: (array zero-terminated=1): the command, as typed after "libreticker"
 * @confirmed: whether a destructive command may proceed
 * @format: (nullable): text, yaml, json or csv; %NULL for text
 * @warnings: (out) (optional) (transfer full): the warnings it noted
 * @cancellable: (nullable): a cancellable
 * @error: return location for an error, in the %TICKER_ERROR domain when
 *   the command failed
 *
 * Runs a command in the daemon and waits for its output.
 *
 * Returns: (transfer full) (nullable): the formatted result
 */
gchar *
ticker_dbus_run_sync(
	GDBusConnection      *connection,
	const gchar * const  *words,
	gboolean              confirmed,
	const gchar          *format,
	GStrv                *warnings,
	GCancellable         *cancellable,
	GError              **error
){
	static const gchar * const none[] = { NULL };
	g_autoptr(GVariant) reply = NULL;
	gchar *output = NULL;
	GError *failed = NULL;

	g_return_val_if_fail(G_IS_DBUS_CONNECTION(connection), NULL);

	ticker_dbus_error_ensure();
	reply = g_dbus_connection_call_sync(connection, TICKER_DBUS_NAME, TICKER_DBUS_PATH, TICKER_DBUS_INTERFACE, "Run",
		g_variant_new("(^asbs)", words != NULL ? words : none, confirmed, format != NULL ? format : ""),
		G_VARIANT_TYPE("(sas)"), G_DBUS_CALL_FLAGS_NONE, RUN_TIMEOUT_MSEC, cancellable, &failed);
	if (reply == NULL) {
		g_dbus_error_strip_remote_error(failed);
		g_propagate_error(error, failed);
		return NULL;
	}
	if (warnings != NULL)
		g_variant_get(reply, "(s^as)", &output, warnings);
	else
		g_variant_get(reply, "(s@as)", &output, NULL);
	return output;
}
