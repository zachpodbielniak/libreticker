/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-yaml-private.h - typed reads from yaml-glib documents.
 *
 * Every YAML file libticker reads (configuration, fixtures, widgets,
 * dashboards, themes, strategies) goes through these helpers, so a value
 * of the wrong shape is reported the same way everywhere: as a
 * %TICKER_ERROR_PARSE naming the file and the key path. Not installed and
 * not part of the GIR API.
 */

#ifndef TICKER_YAML_PRIVATE_H
#define TICKER_YAML_PRIVATE_H

#include <yaml-glib.h>

#include "ticker.h"

G_BEGIN_DECLS

YamlNode *
ticker_yaml_load_file(
	const gchar  *path,
	GError      **error
);

YamlNode *
ticker_yaml_load_data(
	const gchar  *data,
	gssize        length,
	const gchar  *origin,
	GError      **error
);

YamlNode *
ticker_yaml_load_resource(
	const gchar  *resource_path,
	GError      **error
);

YamlMapping *
ticker_yaml_as_mapping(
	YamlNode     *node,
	const gchar  *origin,
	const gchar  *what,
	GError      **error
);

YamlNode *
ticker_yaml_member(
	YamlMapping *mapping,
	const gchar *key
);

const gchar *
ticker_yaml_string(
	YamlMapping *mapping,
	const gchar *key
);

YamlMapping *
ticker_yaml_mapping(
	YamlMapping *mapping,
	const gchar *key
);

YamlSequence *
ticker_yaml_sequence(
	YamlMapping *mapping,
	const gchar *key
);

gboolean
ticker_yaml_decimal(
	YamlMapping    *mapping,
	const gchar    *key,
	TickerDecimal  *out,
	const gchar    *origin,
	GError        **error
);

gboolean
ticker_yaml_day(
	YamlMapping  *mapping,
	const gchar  *key,
	TickerDay    *out,
	const gchar  *origin,
	GError      **error
);

gboolean
ticker_yaml_double(
	YamlMapping  *mapping,
	const gchar  *key,
	gdouble      *out,
	const gchar  *origin,
	GError      **error
);

gboolean
ticker_yaml_int(
	YamlMapping  *mapping,
	const gchar  *key,
	gint64       *out,
	const gchar  *origin,
	GError      **error
);

gboolean
ticker_yaml_boolean(
	YamlMapping  *mapping,
	const gchar  *key,
	gboolean     *out,
	const gchar  *origin,
	GError      **error
);

gboolean
ticker_yaml_enum(
	YamlMapping  *mapping,
	const gchar  *key,
	GType         enum_type,
	gint         *out,
	const gchar  *origin,
	GError      **error
);

GStrv
ticker_yaml_strv(
	YamlMapping *mapping,
	const gchar *key
);

gboolean
ticker_enum_from_nick(
	GType        enum_type,
	const gchar *nick,
	gint        *out
);

const gchar *
ticker_enum_to_nick(
	GType enum_type,
	gint  value
);

G_END_DECLS

#endif /* TICKER_YAML_PRIVATE_H */
