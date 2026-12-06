/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-dashboard.c - widgets, dashboards and themes.
 *
 * Every built-in widget is a readable LQL query: widget.show prints it,
 * widget.copy makes the person's own editable copy, widget.run runs it
 * (with a dashboard's parameters when asked), dashboard.run runs a whole
 * dashboard as text.
 */

#include <errno.h>
#include <string.h>

#include <glib/gstdio.h>

#include "ticker-commands-private.h"

/* the record of NAME=VALUE --param arguments, or NULL after an error */
static LqlRecord *
params_from_invocation(
	TickerCommandInvocation *invocation
){
	g_autoptr(LqlRecord) params = lql_record_new();
	const gchar * const *given;
	guint i;

	given = ticker_command_invocation_get_strv(invocation, "param");
	for (i = 0; given[i] != NULL; i++) {
		const gchar *equals = strchr(given[i], '=');
		g_autofree gchar *name = NULL;

		if (equals == NULL || equals == given[i]) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--param takes NAME=VALUE, not '%s'", given[i]);
			return NULL;
		}
		name = g_strndup(given[i], (gsize)(equals - given[i]));
		lql_record_take(params, name, ticker_lql_value_from_text(equals + 1));
	}
	return g_steal_pointer(&params);
}

/* the --param list every run command takes */
static void
add_param_list(
	TickerCommand *command
){
	ticker_command_add_param(command,
		g_param_spec_boxed("param", NULL, "A parameter, NAME=VALUE (repeatable; lists comma-separated)",
			G_TYPE_STRV, G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
}

/* a record's fields as "name=value, ..." */
static gchar *
describe_params(
	LqlRecord *params
){
	GString *out;
	guint i;

	out = g_string_new(NULL);
	for (i = 0; params != NULL && i < lql_record_get_n_fields(params); i++) {
		g_autofree gchar *value = ticker_format_value(lql_record_get_field_value(params, i));

		g_string_append_printf(out, "%s%s=%s", i > 0 ? ", " : "", lql_record_get_field_name(params, i),
			value);
	}
	return g_string_free(out, FALSE);
}

/* ---------------------------------------------------------------------------
 * widget.list / widget.show
 * ------------------------------------------------------------------------- */

/* every catalogue file that failed to load (a theme, widget or dashboard
 * of the user's), as warnings: a broken file is never dropped silently */
static void
add_catalog_warnings(
	TickerCommandResult *result,
	TickerContext       *context
){
	g_autoptr(GPtrArray) themes = NULL;
	g_autoptr(GPtrArray) widgets = NULL;
	g_autoptr(GPtrArray) dashboards = NULL;
	GPtrArray *problems;
	guint i;

	/* the catalogues load on first use: load all three, so every
	 * problem is known whichever list is asked for */
	themes = ticker_context_list_themes(context);
	widgets = ticker_context_list_widgets(context);
	dashboards = ticker_context_list_dashboards(context);
	problems = ticker_context_get_catalog_problems(context);
	for (i = 0; i < problems->len; i++)
		ticker_command_result_add_warning(result, g_ptr_array_index(problems, i));
}

static void
widget_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) widgets = NULL;
	g_autoptr(LqlTable) table = NULL;
	TickerCommandResult *result;
	TickerContext *context;
	guint i;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	widgets = ticker_context_list_widgets(context);
	table = lql_table_new();
	lql_table_add_column(table, "widget", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "size", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "params", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "source", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < widgets->len; i++) {
		TickerWidget *widget = g_ptr_array_index(widgets, i);
		g_autoptr(LqlRecord) row = lql_record_new();

		lql_record_take(row, "widget", lql_value_new_string(widget->id));
		lql_record_take(row, "title", lql_value_new_string(widget->title));
		lql_record_take(row, "kind", lql_value_new_string(
			ticker_enum_to_nick(TICKER_TYPE_WIDGET_KIND, widget->kind)));
		lql_record_take(row, "size", lql_value_new_string_take(g_strdup_printf("%ux%u",
			widget->width, widget->height)));
		lql_record_take(row, "params", lql_value_new_string_take(describe_params(widget->params)));
		lql_record_take(row, "source", lql_value_new_string(widget->builtin ? "built-in" : widget->origin));
		lql_table_add_row(table, row);
	}
	result = ticker_command_result_new_table(table);
	add_catalog_warnings(result, context);
	ticker_command_invocation_return_result(invocation, result);
}

static TickerWidget *
find_widget(
	TickerCommandInvocation *invocation,
	const gchar             *id
){
	TickerWidget *widget;

	widget = ticker_context_lookup_widget(ticker_command_invocation_get_context(invocation), id);
	if (widget == NULL)
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
			"there is no widget '%s' (see 'libreticker widget list')", id);
	return widget;
}

static void
widget_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(LqlRecord) record = NULL;

	(void)user_data;
	widget = find_widget(invocation, ticker_command_invocation_get_string(invocation, "widget"));
	if (widget == NULL)
		return;
	/* --query: the query alone, ready to paste */
	if (ticker_command_invocation_get_boolean(invocation, "query")) {
		ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(widget->query));
		return;
	}
	if (ticker_command_invocation_get_boolean(invocation, "yaml")) {
		g_autofree gchar *yaml = ticker_widget_to_yaml(widget);

		ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(yaml));
		return;
	}
	record = lql_record_new();
	lql_record_take(record, "widget", lql_value_new_string(widget->id));
	lql_record_take(record, "title", lql_value_new_string(widget->title));
	lql_record_take(record, "description", ticker_commands_string_value(widget->description));
	lql_record_take(record, "kind", lql_value_new_string(
		ticker_enum_to_nick(TICKER_TYPE_WIDGET_KIND, widget->kind)));
	lql_record_take(record, "size", lql_value_new_string_take(g_strdup_printf("%ux%u",
		widget->width, widget->height)));
	lql_record_take(record, "params", lql_value_new_record(widget->params));
	lql_record_take(record, "source", lql_value_new_string(widget->origin));
	lql_record_take(record, "query", lql_value_new_string(widget->query));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

/* ---------------------------------------------------------------------------
 * widget.run
 * ------------------------------------------------------------------------- */

typedef struct
{
	TickerCommandInvocation *invocation;
	TickerWidget            *widget;
} WidgetRun;

static void
widget_run_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	WidgetRun *run = user_data;
	g_autoptr(LqlTable) table = NULL;
	TickerCommandResult *answer;
	GError *error = NULL;

	table = ticker_widget_run_finish(TICKER_CONTEXT(source), result, &error);
	if (table == NULL) {
		g_prefix_error(&error, "widget %s: ", run->widget->id);
		ticker_command_invocation_return_error(run->invocation, error);
	} else {
		answer = ticker_command_result_new_table(table);
		ticker_command_result_set_title(answer, run->widget->title);
		ticker_command_invocation_return_result(run->invocation, answer);
	}
	g_object_unref(run->invocation);
	ticker_widget_unref(run->widget);
	g_free(run);
}

static void
widget_run_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autoptr(LqlRecord) overrides = NULL;
	g_autoptr(LqlRecord) bound = NULL;
	TickerContext *context;
	TickerDashboardItem *item;
	const gchar *dashboard_id;
	WidgetRun *run;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	widget = find_widget(invocation, ticker_command_invocation_get_string(invocation, "widget"));
	if (widget == NULL)
		return;
	overrides = params_from_invocation(invocation);
	if (overrides == NULL)
		return;

	/* with --dashboard, its parameters (and the item's) apply */
	item = NULL;
	dashboard_id = ticker_command_invocation_get_string(invocation, "dashboard");
	if (dashboard_id != NULL && *dashboard_id != '\0') {
		gint64 index = ticker_command_invocation_get_int(invocation, "item");

		dashboard = ticker_context_lookup_dashboard(context, dashboard_id);
		if (dashboard == NULL) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
				"there is no dashboard '%s'", dashboard_id);
			return;
		}
		if (index >= 0) {
			if ((guint64)index >= ticker_dashboard_get_n_items(dashboard)) {
				ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
					"dashboard %s has %u items", dashboard_id, ticker_dashboard_get_n_items(dashboard));
				return;
			}
			item = ticker_dashboard_get_item(dashboard, (guint)index);
		}
	}
	bound = ticker_widget_bind_params(widget, dashboard, item, overrides);

	run = g_new0(WidgetRun, 1);
	run->invocation = g_object_ref(invocation);
	run->widget = ticker_widget_ref(widget);
	ticker_widget_run_async(context, widget, bound, ticker_command_invocation_get_cancellable(invocation),
		widget_run_done, run);
}

/* ---------------------------------------------------------------------------
 * widget.copy
 * ------------------------------------------------------------------------- */

static void
widget_copy_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(TickerWidget) existing = NULL;
	g_autofree gchar *config_dir = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *old_id_line = NULL;
	g_autofree gchar *new_id_line = NULL;
	g_autoptr(GString) text = NULL;
	g_autoptr(GError) error = NULL;
	TickerContext *context;
	const gchar *new_id;
	gchar *found;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	widget = find_widget(invocation, ticker_command_invocation_get_string(invocation, "widget"));
	if (widget == NULL)
		return;
	new_id = ticker_command_invocation_get_string(invocation, "as");
	if (!ticker_command_name_is_valid(new_id)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a widget id: use dotted lower-case words, e.g. my.income", new_id);
		return;
	}
	existing = ticker_context_lookup_widget(context, new_id);
	if (existing != NULL && !ticker_command_invocation_get_boolean(invocation, "replace")) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_CONFLICT,
			"a widget '%s' exists already (--replace to overwrite it)", new_id);
		return;
	}

	/* the YAML of the original under its new id */
	yaml = ticker_widget_to_yaml(widget);
	text = g_string_new(yaml);
	old_id_line = g_strdup_printf("id: %s\n", widget->id);
	new_id_line = g_strdup_printf("id: %s\n", new_id);
	found = strstr(text->str, old_id_line);
	if (found != NULL) {
		gssize at = found - text->str;

		g_string_erase(text, at, (gssize)strlen(old_id_line));
		g_string_insert(text, at, new_id_line);
	}

	config_dir = g_path_get_dirname(ticker_config_get_path(ticker_context_get_config(context)));
	dir = g_build_filename(config_dir, "widgets", NULL);
	if (g_mkdir_with_parents(dir, 0700) != 0) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_IO, "cannot create %s: %s",
			dir, g_strerror(errno));
		return;
	}
	file = g_strdup_printf("%s.yaml", new_id);
	path = g_build_filename(dir, file, NULL);
	if (!g_file_set_contents(path, text->str, -1, &error)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_IO, "%s", error->message);
		return;
	}
	ticker_context_reload_catalogs(context);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(path));
}

/* ---------------------------------------------------------------------------
 * widget.save / widget.delete / dashboard.save / dashboard.delete
 * ------------------------------------------------------------------------- */

/* NAME=VALUE pairs into @record (values typed as the lql program types
 * them); FALSE with the invocation answered on a malformed pair */
static gboolean
take_pairs(
	TickerCommandInvocation *invocation,
	const gchar             *param,
	LqlRecord               *record,
	gboolean                 as_text
){
	const gchar * const *pairs = ticker_command_invocation_get_strv(invocation, param);
	guint i;

	for (i = 0; pairs[i] != NULL; i++) {
		const gchar *equals = strchr(pairs[i], '=');
		g_autofree gchar *name = NULL;

		if (equals == NULL || equals == pairs[i]) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--%s takes NAME=VALUE, not '%s'", param, pairs[i]);
			return FALSE;
		}
		name = g_strndup(pairs[i], (gsize)(equals - pairs[i]));
		lql_record_take(record, name, as_text ? lql_value_new_string(equals + 1) :
			ticker_lql_value_from_text(equals + 1));
	}
	return TRUE;
}

/* a --size WxH; FALSE with the invocation answered when malformed */
static gboolean
size_arg(
	TickerCommandInvocation *invocation,
	guint                   *width,
	guint                   *height
){
	const gchar *text = ticker_command_invocation_get_string(invocation, "size");
	guint w;
	guint h;
	gchar extra;

	if (text == NULL)
		return TRUE;
	if (sscanf(text, "%ux%u%c", &w, &h, &extra) != 2 || w < 1 || w > 4 || h < 1 || h > 4) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"--size takes COLUMNSxROWS, each 1 to 4, e.g. 2x2, not '%s'", text);
		return FALSE;
	}
	*width = w;
	*height = h;
	return TRUE;
}

/* answers with the file written, or the error */
static void
answer_saved(
	TickerCommandInvocation *invocation,
	gchar                   *path,
	GError                  *error
){
	if (path == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(path));
	g_free(path);
}

static void
widget_save_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	const gchar *id = ticker_command_invocation_get_string(invocation, "widget");
	const gchar *from = ticker_command_invocation_get_string(invocation, "from");
	const gchar *text;
	g_autoptr(TickerWidget) base = NULL;
	g_autoptr(TickerWidget) widget = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *seed = NULL;
	gchar *path;
	gboolean replace;
	gboolean fresh;
	GError *error = NULL;
	gint kind;
	guint i;

	(void)user_data;
	if (!ticker_command_name_is_valid(id)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a widget id: use dotted lower-case words, e.g. my.income", id);
		return;
	}
	/* the starting point: --from, else the widget being edited, else nothing;
	 * --fresh starts from nothing, keeping only the parameters' descriptions */
	replace = ticker_command_invocation_get_boolean(invocation, "replace");
	fresh = ticker_command_invocation_get_boolean(invocation, "fresh");
	{
		g_autoptr(TickerWidget) same = ticker_context_lookup_widget(context, id);

		/* editing one of the person's widgets replaces it; a built-in only when asked */
		if (same != NULL && !same->builtin)
			replace = TRUE;
		if (from == NULL)
			base = g_steal_pointer(&same);
	}
	if (from != NULL) {
		base = find_widget(invocation, from);
		if (base == NULL)
			return;
	}
	if (base != NULL && !fresh) {
		g_autofree gchar *old = ticker_widget_to_yaml(base);

		widget = ticker_widget_new_from_yaml(old, "the widget", &error);
	} else {
		text = ticker_command_invocation_get_string(invocation, "query");
		if (text == NULL) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"a new widget needs --query (or --from WIDGET to start from one)");
			return;
		}
		seed = g_strdup_printf("id: %s\nquery: x\n", id);
		widget = ticker_widget_new_from_yaml(seed, "the widget", &error);
	}
	if (widget == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}

	/* what the arguments change */
	g_free(widget->id);
	widget->id = g_strdup(id);
	if ((text = ticker_command_invocation_get_string(invocation, "title")) != NULL) {
		g_free(widget->title);
		widget->title = g_strdup(text);
	} else if (base == NULL || fresh) {
		g_free(widget->title);
		widget->title = g_strdup(id);
	}
	if ((text = ticker_command_invocation_get_string(invocation, "description")) != NULL) {
		g_free(widget->description);
		widget->description = *text != '\0' ? g_strdup(text) : NULL;
	}
	if ((text = ticker_command_invocation_get_string(invocation, "kind")) != NULL) {
		if (!ticker_enum_from_nick(TICKER_TYPE_WIDGET_KIND, text, &kind)) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--kind is chart, table, stat or text, not '%s'", text);
			return;
		}
		widget->kind = kind;
	}
	if (!size_arg(invocation, &widget->width, &widget->height))
		return;
	if ((text = ticker_command_invocation_get_string(invocation, "query")) != NULL) {
		g_free(widget->query);
		widget->query = g_strdup(text);
	}
	if (!take_pairs(invocation, "param", widget->params, FALSE))
		return;
	/* a fresh widget keeps the descriptions of parameters it shares with its base */
	if (fresh && base != NULL)
		for (i = 0; i < lql_record_get_n_fields(widget->params); i++) {
			const gchar *name = lql_record_get_field_name(widget->params, i);
			LqlValue *doc = lql_record_get(base->param_docs, name);
			LqlValue *choices = base->param_choices != NULL ? lql_record_get(base->param_choices, name) : NULL;

			if (doc != NULL)
				lql_record_set(widget->param_docs, name, doc);
			if (choices != NULL && widget->param_choices != NULL)
				lql_record_set(widget->param_choices, name, choices);
		}
	if (widget->formats == NULL)
		widget->formats = lql_record_new();
	if (!take_pairs(invocation, "format", widget->formats, TRUE))
		return;
	for (i = 0; i < lql_record_get_n_fields(widget->formats); i++) {
		const gchar *format = lql_value_get_string(lql_record_get_field_value(widget->formats, i));

		if (!ticker_enum_from_nick(TICKER_TYPE_VALUE_FORMAT, format, &kind)) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"'%s' is not a format: auto, money, percent, ratio, number, compact or date", format);
			return;
		}
	}

	yaml = ticker_widget_to_yaml(widget);
	path = ticker_context_save_widget(context, yaml, replace, &error);
	answer_saved(invocation, path, error);
}

static void
widget_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *id = ticker_command_invocation_get_string(invocation, "widget");
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!ticker_context_delete_widget(ticker_command_invocation_get_context(invocation), id, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("set the widget '%s' aside (its file now ends in .deleted)", id);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

static void
dashboard_save_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	const gchar *id = ticker_command_invocation_get_string(invocation, "dashboard");
	const gchar *from = ticker_command_invocation_get_string(invocation, "from");
	const gchar * const *widgets = ticker_command_invocation_get_strv(invocation, "widget");
	const gchar *text;
	g_autoptr(TickerDashboard) base = NULL;
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autoptr(GString) yaml = NULL;
	g_autofree gchar *out = NULL;
	gchar *path;
	gboolean replace;
	gboolean fresh;
	GError *error = NULL;
	guint i;

	(void)user_data;
	if (*id == '\0' || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-.") != strlen(id)) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"'%s' is not a dashboard id: use lower-case letters, digits, '-', '_' and '.'", id);
		return;
	}
	replace = ticker_command_invocation_get_boolean(invocation, "replace");
	base = ticker_context_lookup_dashboard(context, from != NULL ? from : id);
	if (from != NULL && base == NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND, "there is no dashboard '%s'",
			from);
		return;
	}
	if (from == NULL && base != NULL && !base->builtin)
		replace = TRUE;
	fresh = ticker_command_invocation_get_boolean(invocation, "fresh");
	if (fresh && from == NULL)
		g_clear_pointer(&base, ticker_dashboard_unref);
	if ((base == NULL || fresh) && widgets[0] == NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
			"a new dashboard needs its widgets: --widget ID (repeatable)");
		return;
	}

	/* the starting point's YAML, or a new dashboard's */
	if (base != NULL && !fresh) {
		g_autofree gchar *old = ticker_dashboard_to_yaml(base);

		dashboard = ticker_dashboard_new_from_yaml(old, "the dashboard", &error);
	} else {
		g_autofree gchar *seed = g_strdup_printf("id: %s\nitems: [%s]\n", id, widgets[0]);

		dashboard = ticker_dashboard_new_from_yaml(seed, "the dashboard", &error);
	}
	if (dashboard == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	g_free(dashboard->id);
	dashboard->id = g_strdup(id);
	if ((text = ticker_command_invocation_get_string(invocation, "title")) != NULL) {
		g_free(dashboard->title);
		dashboard->title = g_strdup(text);
	}
	if ((text = ticker_command_invocation_get_string(invocation, "description")) != NULL) {
		g_free(dashboard->description);
		dashboard->description = *text != '\0' ? g_strdup(text) : NULL;
	}
	if ((text = ticker_command_invocation_get_string(invocation, "icon")) != NULL) {
		g_free(dashboard->icon);
		dashboard->icon = *text != '\0' ? g_strdup(text) : NULL;
	}
	/* --widget replaces the items, in the order given */
	if (widgets[0] != NULL) {
		g_ptr_array_set_size(dashboard->items, 0);
		for (i = 0; widgets[i] != NULL; i++) {
			TickerDashboardItem *item = g_new0(TickerDashboardItem, 1);

			item->widget = g_strdup(widgets[i]);
			g_ptr_array_add(dashboard->items, item);
		}
	}
	if (!take_pairs(invocation, "param", dashboard->params, FALSE))
		return;

	out = ticker_dashboard_to_yaml(dashboard);
	path = ticker_context_save_dashboard(context, out, replace, &error);
	answer_saved(invocation, path, error);
}

static void
dashboard_delete_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	const gchar *id = ticker_command_invocation_get_string(invocation, "dashboard");
	g_autofree gchar *message = NULL;
	GError *error = NULL;

	(void)user_data;
	if (!ticker_context_delete_dashboard(ticker_command_invocation_get_context(invocation), id, &error)) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	message = g_strdup_printf("set the dashboard '%s' aside (its file now ends in .deleted)", id);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_empty(message));
}

/* ---------------------------------------------------------------------------
 * dashboard.list / dashboard.show / dashboard.run
 * ------------------------------------------------------------------------- */

static void
dashboard_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) dashboards = NULL;
	g_autoptr(LqlTable) table = NULL;
	TickerCommandResult *result;
	TickerContext *context;
	guint i;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	dashboards = ticker_context_list_dashboards(context);
	table = lql_table_new();
	lql_table_add_column(table, "dashboard", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "widgets", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "params", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "source", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < dashboards->len; i++) {
		TickerDashboard *dashboard = g_ptr_array_index(dashboards, i);
		g_autoptr(LqlRecord) row = lql_record_new();

		lql_record_take(row, "dashboard", lql_value_new_string(dashboard->id));
		lql_record_take(row, "title", lql_value_new_string(dashboard->title));
		lql_record_take(row, "widgets", lql_value_new_int(dashboard->items->len));
		lql_record_take(row, "params", lql_value_new_string_take(describe_params(dashboard->params)));
		lql_record_take(row, "source", lql_value_new_string(dashboard->builtin ? "built-in" :
			dashboard->origin));
		lql_table_add_row(table, row);
	}
	result = ticker_command_result_new_table(table);
	add_catalog_warnings(result, context);
	ticker_command_invocation_return_result(invocation, result);
}

static TickerDashboard *
find_dashboard(
	TickerCommandInvocation *invocation
){
	TickerDashboard *dashboard;
	const gchar *id;

	id = ticker_command_invocation_get_string(invocation, "dashboard");
	dashboard = ticker_context_lookup_dashboard(ticker_command_invocation_get_context(invocation), id);
	if (dashboard == NULL)
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
			"there is no dashboard '%s' (see 'libreticker dashboard list')", id);
	return dashboard;
}

static void
dashboard_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(TickerDashboard) dashboard = NULL;
	g_autoptr(LqlTable) table = NULL;
	TickerCommandResult *result;
	guint i;

	(void)user_data;
	dashboard = find_dashboard(invocation);
	if (dashboard == NULL)
		return;
	table = lql_table_new();
	lql_table_add_column(table, "item", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "widget", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "size", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "params", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < dashboard->items->len; i++) {
		TickerDashboardItem *item = g_ptr_array_index(dashboard->items, i);
		g_autoptr(TickerWidget) widget = ticker_context_lookup_widget(
			ticker_command_invocation_get_context(invocation), item->widget);
		g_autoptr(LqlRecord) bound = widget != NULL ?
			ticker_widget_bind_params(widget, dashboard, item, NULL) : NULL;
		g_autoptr(LqlRecord) row = lql_record_new();

		lql_record_take(row, "item", lql_value_new_int(i));
		lql_record_take(row, "widget", lql_value_new_string(item->widget));
		lql_record_take(row, "title", widget != NULL ? lql_value_new_string(widget->title) :
			lql_value_new_string("(missing widget)"));
		lql_record_take(row, "size", lql_value_new_string_take(g_strdup_printf("%ux%u",
			item->width != 0 ? item->width : (widget != NULL ? widget->width : 1),
			item->height != 0 ? item->height : (widget != NULL ? widget->height : 1))));
		lql_record_take(row, "params", lql_value_new_string_take(describe_params(bound)));
		lql_table_add_row(table, row);
	}
	result = ticker_command_result_new_table(table);
	ticker_command_result_set_title(result, dashboard->title);
	ticker_command_invocation_return_result(invocation, result);
}

/* rows of each widget dashboard.run prints */
#define DASHBOARD_TEXT_ROWS (12)

typedef struct
{
	TickerCommandInvocation *invocation;
	TickerDashboard         *dashboard;
	LqlRecord               *overrides;
	guint                    next;
	const gchar             *current;   /* the running widget's id */
	TickerWidget            *widget;    /* the running widget */
	TickerDashboardItem     *item;      /* where it sits (the dashboard's) */
	GString                 *text;
	GPtrArray               *panels;    /* TickerDashboardPanel */
} DashboardRun;

static void dashboard_run_next(DashboardRun *run);

static void
dashboard_item_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	DashboardRun *run = user_data;
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(GError) error = NULL;

	table = ticker_widget_run_finish(TICKER_CONTEXT(source), result, &error);
	/* the whole table goes with the result, for clients that draw it */
	g_ptr_array_add(run->panels, ticker_dashboard_panel_new(run->current, run->widget, run->item, table,
		error != NULL ? error->message : NULL));
	g_clear_pointer(&run->widget, ticker_widget_unref);
	if (table == NULL) {
		g_string_append_printf(run->text, "(failed: %s)\n\n", error->message);
	} else {
		g_autoptr(LqlTable) head = NULL;
		g_autoptr(TickerCommandResult) shown = NULL;
		g_autofree gchar *body = NULL;
		guint n;
		guint i;

		/* a dashboard is a summary: long tables show their first rows */
		n = lql_table_get_n_rows(table);
		head = lql_table_new();
		for (i = 0; i < lql_table_get_n_columns(table); i++)
			lql_table_add_column(head, lql_column_get_name(lql_table_get_column(table, i)),
				lql_column_get_column_type(lql_table_get_column(table, i)));
		for (i = 0; i < n && i < DASHBOARD_TEXT_ROWS; i++)
			lql_table_add_row(head, lql_table_get_row(table, i));
		shown = ticker_command_result_new_table(head);
		body = ticker_command_result_format(shown, TICKER_OUTPUT_FORMAT_TEXT);
		g_string_append(run->text, body);
		if (n > DASHBOARD_TEXT_ROWS)
			g_string_append_printf(run->text, "… %u more rows (libreticker widget run %s)\n",
				n - DASHBOARD_TEXT_ROWS, run->current);
		g_string_append_c(run->text, '\n');
	}
	dashboard_run_next(run);
}

/* runs the items one after another, collecting their text */
static void
dashboard_run_next(
	DashboardRun *run
){
	TickerContext *context;
	TickerDashboardItem *item;
	g_autoptr(TickerWidget) widget = NULL;
	g_autoptr(LqlRecord) bound = NULL;

	context = ticker_command_invocation_get_context(run->invocation);
	while (run->next < run->dashboard->items->len) {
		item = g_ptr_array_index(run->dashboard->items, run->next++);
		widget = ticker_context_lookup_widget(context, item->widget);
		if (widget == NULL) {
			g_autofree gchar *missing = g_strdup_printf("no widget '%s'", item->widget);

			g_string_append_printf(run->text, "── %s ──\n(%s)\n\n", item->widget, missing);
			g_ptr_array_add(run->panels, ticker_dashboard_panel_new(item->widget, NULL, item, NULL, missing));
			continue;
		}
		g_string_append_printf(run->text, "── %s ──\n", widget->title);
		run->current = item->widget;
		run->widget = ticker_widget_ref(widget);
		run->item = item;
		bound = ticker_widget_bind_params(widget, run->dashboard, item, run->overrides);
		ticker_widget_run_async(context, widget, bound,
			ticker_command_invocation_get_cancellable(run->invocation), dashboard_item_done, run);
		return;
	}
	{
		g_autoptr(TickerCommandResult) done = ticker_command_result_new_text(run->text->str);
		guint i;

		ticker_command_result_set_title(done, run->dashboard->title);
		for (i = 0; i < run->panels->len; i++)
			ticker_command_result_add_panel(done, g_ptr_array_index(run->panels, i));
		ticker_command_invocation_return_result(run->invocation, g_steal_pointer(&done));
	}
	g_ptr_array_unref(run->panels);
	g_object_unref(run->invocation);
	ticker_dashboard_unref(run->dashboard);
	lql_record_unref(run->overrides);
	g_string_free(run->text, TRUE);
	g_free(run);
}

static void
dashboard_run_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerDashboard *dashboard;
	LqlRecord *overrides;
	DashboardRun *run;

	(void)user_data;
	dashboard = find_dashboard(invocation);
	if (dashboard == NULL)
		return;
	overrides = params_from_invocation(invocation);
	if (overrides == NULL) {
		ticker_dashboard_unref(dashboard);
		return;
	}
	run = g_new0(DashboardRun, 1);
	run->invocation = g_object_ref(invocation);
	run->dashboard = dashboard;
	run->overrides = overrides;
	run->text = g_string_new(NULL);
	run->panels = g_ptr_array_new_with_free_func((GDestroyNotify)ticker_dashboard_panel_unref);
	g_string_append_printf(run->text, "%s\n\n", dashboard->title);
	dashboard_run_next(run);
}

/* ---------------------------------------------------------------------------
 * theme.list / theme.show
 * ------------------------------------------------------------------------- */

static void
theme_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) themes = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_autoptr(TickerTheme) current = NULL;
	TickerCommandResult *result;
	TickerContext *context;
	guint i;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	themes = ticker_context_list_themes(context);
	current = ticker_context_get_theme(context);
	table = lql_table_new();
	lql_table_add_column(table, "theme", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "dark", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "current", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "source", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < themes->len; i++) {
		TickerTheme *theme = g_ptr_array_index(themes, i);
		g_autoptr(LqlRecord) row = lql_record_new();

		lql_record_take(row, "theme", lql_value_new_string(theme->name));
		lql_record_take(row, "label", lql_value_new_string(theme->label));
		lql_record_take(row, "dark", lql_value_new_boolean(theme->dark));
		lql_record_take(row, "current", lql_value_new_boolean(current != NULL &&
			g_strcmp0(current->name, theme->name) == 0));
		lql_record_take(row, "source", lql_value_new_string(theme->builtin ? "built-in" : "user"));
		lql_table_add_row(table, row);
	}
	result = ticker_command_result_new_table(table);
	add_catalog_warnings(result, context);
	ticker_command_invocation_return_result(invocation, result);
}

static void
theme_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	static const gchar *names[] = {
		"background", "panel", "surface", "foreground", "muted", "grid", "accent", "gain", "loss",
		"warning"
	};
	g_autoptr(TickerTheme) theme = NULL;
	g_autoptr(LqlRecord) record = NULL;
	g_autoptr(GPtrArray) series = NULL;
	const gchar *name;
	guint i;

	(void)user_data;
	name = ticker_command_invocation_get_string(invocation, "theme");
	theme = name != NULL && *name != '\0' ?
		ticker_context_lookup_theme(ticker_command_invocation_get_context(invocation), name) :
		ticker_context_get_theme(ticker_command_invocation_get_context(invocation));
	if (theme == NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
			"there is no theme '%s' (see 'libreticker theme list')", name);
		return;
	}
	record = lql_record_new();
	lql_record_take(record, "theme", lql_value_new_string(theme->name));
	lql_record_take(record, "label", lql_value_new_string(theme->label));
	lql_record_take(record, "dark", lql_value_new_boolean(theme->dark));
	for (i = 0; i < G_N_ELEMENTS(names); i++) {
		guint32 color = *(guint32 *)G_STRUCT_MEMBER_P(theme, G_STRUCT_OFFSET(TickerTheme, background) +
			i * sizeof(guint32));

		lql_record_take(record, names[i], lql_value_new_string_take(ticker_theme_color_to_string(color)));
	}
	series = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	for (i = 0; i < 8; i++)
		g_ptr_array_add(series, lql_value_new_string_take(ticker_theme_color_to_string(theme->series[i])));
	lql_record_take(record, "series", lql_value_new_array(series));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

void
ticker_commands_register_dashboard(
	TickerCommandRegistry *registry
){
	TickerCommand *command;
	TickerCommandFlags reads;

	reads = TICKER_COMMAND_FLAG_READ_ONLY;

	command = ticker_command_new("widget.list", "List every widget", reads, widget_list_run, NULL, NULL);
	ticker_command_add_example(command, "libreticker widget list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("widget.show", "Show a widget and its LQL query", reads,
		widget_show_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every widget, built-in or not, is an LQL query. --query prints the query alone, ready to "
		"paste into 'libreticker query run' or a widget of your own; --yaml prints the whole widget "
		"file.");
	ticker_command_add_string(command, "widget", "The widget id, e.g. income.monthly",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_boolean(command, "query", "Print only the query", FALSE);
	ticker_command_add_boolean(command, "yaml", "Print the widget as a YAML file", FALSE);
	ticker_command_add_example(command, "libreticker widget show income.monthly");
	ticker_command_add_example(command, "libreticker -f text widget show income.monthly --query");
	ticker_commands_add(registry, command);

	command = ticker_command_new("widget.run", "Run a widget's query", reads | TICKER_COMMAND_FLAG_NETWORK,
		widget_run_run, NULL, NULL);
	ticker_command_set_description(command,
		"Runs a widget with its default parameters, a dashboard's (--dashboard, and --item for one "
		"placement on it), and any --param NAME=VALUE.");
	ticker_command_add_string(command, "widget", "The widget id",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "dashboard", "Apply this dashboard's parameters",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_int(command, "item", "The widget's place on the dashboard (from 0)",
		TICKER_PARAM_FLAG_NONE, -1, 1000, -1);
	add_param_list(command);
	ticker_command_add_example(command, "libreticker widget run instrument.dividends --param symbol=KO");
	ticker_command_add_example(command, "libreticker widget run income.monthly --param symbols=O,MAIN");
	ticker_commands_add(registry, command);

	command = ticker_command_new("widget.copy", "Copy a widget into your own, editable one",
		TICKER_COMMAND_FLAG_MUTATES, widget_copy_run, NULL, NULL);
	ticker_command_set_description(command,
		"Writes the widget as ~/.config/libreticker/widgets/<as>.yaml under a new id, ready to edit. "
		"A widget of yours with a built-in's id replaces the built-in.");
	ticker_command_add_string(command, "widget", "The widget to copy",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "as", "The new widget's id, e.g. my.income",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_boolean(command, "replace", "Overwrite a widget with that id", FALSE);
	ticker_command_add_example(command, "libreticker widget copy income.monthly my.income");
	ticker_commands_add(registry, command);

	command = ticker_command_new("widget.save", "Save a widget of your own", TICKER_COMMAND_FLAG_MUTATES,
		widget_save_run, NULL, NULL);
	ticker_command_set_description(command,
		"Saves a widget in ~/.config/libreticker/widgets: a new one (--query, --kind, ...), a copy of another "
		"(--from), or your own widget changed (what is not given stays). The query's syntax is checked; a "
		"chart's query must end in a chart stage. Saving over a built-in widget needs --replace and shows "
		"yours instead of it.");
	ticker_command_add_string(command, "widget", "Its id: dotted lower-case words, e.g. my.income",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "from", "Start from this widget", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "title", "Its heading", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "description", "What it shows", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "kind", "chart, table, stat or text", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "size", "Columns x rows on a dashboard, e.g. 2x2", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "query", "The LQL", TICKER_PARAM_KIND_QUERY, TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_strv(command, "param", "A parameter and its default, NAME=VALUE (repeatable)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_strv(command, "format", "How a field is shown, FIELD=money|percent|ratio|number|compact|date "
		"(repeatable)", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_boolean(command, "replace", "Replace a widget with that id", FALSE);
	ticker_command_add_boolean(command, "fresh",
		"Start from nothing: only what is given (an editor sending every field)", FALSE);
	ticker_command_add_example(command, "libreticker widget save my.reits --kind table "
		"--query 'dividend_stats tag: \"reit\" | sort yield DESC' --title \"My REITs\" --format yield=ratio");
	ticker_command_add_example(command, "libreticker widget save my.income --from income.monthly --size 4x2");
	ticker_commands_add(registry, command);

	command = ticker_command_new("widget.delete", "Delete a widget of your own",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, widget_delete_run, NULL, NULL);
	ticker_command_set_description(command,
		"Sets your widget's file aside (renamed to .yaml.deleted; rename it back to restore it). Built-in "
		"widgets cannot be deleted.");
	ticker_command_add_string(command, "widget", "The widget", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker --yes widget delete my.reits");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dashboard.save", "Save a dashboard of your own", TICKER_COMMAND_FLAG_MUTATES,
		dashboard_save_run, NULL, NULL);
	ticker_command_set_description(command,
		"Saves a dashboard in ~/.config/libreticker/dashboards: its widgets in order (--widget, repeatable, "
		"replaces them), title, description, icon and parameters. Start from another with --from; a dashboard "
		"of your own keeps what is not given.");
	ticker_command_add_string(command, "dashboard", "Its id: lower-case letters, digits, '-', '_' and '.'",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_string(command, "from", "Start from this dashboard", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_strv(command, "widget", "A widget on it (repeatable, in order)", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_string(command, "title", "Its name in navigation", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "description", "What it is for", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_NONE, NULL);
	ticker_command_add_string(command, "icon", "A symbolic icon name", TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_NONE,
		NULL);
	ticker_command_add_strv(command, "param", "A parameter and its default, NAME=VALUE (repeatable)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_boolean(command, "replace", "Replace a dashboard with that id", FALSE);
	ticker_command_add_boolean(command, "fresh",
		"Start from nothing: only what is given (an editor sending every field)", FALSE);
	ticker_command_add_example(command, "libreticker dashboard save mine --title \"My income\" "
		"--widget income.summary --widget portfolio.drift --widget my.reits");
	ticker_command_add_example(command, "libreticker dashboard save my-income --from income --param symbols=O,MAIN");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dashboard.delete", "Delete a dashboard of your own",
		TICKER_COMMAND_FLAG_MUTATES | TICKER_COMMAND_FLAG_DESTRUCTIVE, dashboard_delete_run, NULL, NULL);
	ticker_command_set_description(command,
		"Sets your dashboard's file aside (renamed to .yaml.deleted). Built-in dashboards cannot be deleted.");
	ticker_command_add_string(command, "dashboard", "The dashboard", TICKER_PARAM_KIND_PLAIN,
		TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker --yes dashboard delete mine");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dashboard.list", "List every dashboard", reads, dashboard_list_run,
		NULL, NULL);
	ticker_command_add_example(command, "libreticker dashboard list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dashboard.show", "Show a dashboard's widgets and parameters", reads,
		dashboard_show_run, NULL, NULL);
	ticker_command_add_string(command, "dashboard", "The dashboard id",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker dashboard show income");
	ticker_commands_add(registry, command);

	command = ticker_command_new("dashboard.run", "Run every widget of a dashboard, as text (or, in the CLI, an image)",
		reads | TICKER_COMMAND_FLAG_NETWORK | TICKER_COMMAND_FLAG_LONG_RUNNING, dashboard_run_run, NULL, NULL);
	ticker_command_add_string(command, "dashboard", "The dashboard id",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_set_description(command,
		"Runs the widgets one after another and prints each as text (long tables show their first 12 rows). "
		"The result also carries every widget's full rows, so the CLI's --format svg or png draws the "
		"dashboard as one image, its widgets as cards on a four-column grid, as the GTK client shows it.");
	add_param_list(command);
	ticker_command_add_example(command, "libreticker dashboard run income");
	ticker_command_add_example(command, "libreticker dashboard run instrument --param symbol=VICI");
	ticker_command_add_example(command, "libreticker -f png -o income.png dashboard run income");
	ticker_commands_add(registry, command);

	command = ticker_command_new("theme.list", "List the colour themes", reads, theme_list_run, NULL, NULL);
	ticker_command_add_example(command, "libreticker theme list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("theme.show", "Show a theme's colours", reads, theme_show_run, NULL, NULL);
	ticker_command_add_string(command, "theme", "The theme (default: the configured one)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker theme show nord");
	ticker_commands_add(registry, command);
}
