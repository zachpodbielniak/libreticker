/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-version.c - run-time version information.
 */

#include "ticker.h"

#ifndef TICKER_GIT_SHA
#define TICKER_GIT_SHA "unknown"
#endif

/**
 * ticker_version_string:
 *
 * The version of the library that is running, which may differ from
 * %TICKER_VERSION_STRING when a program links a newer shared library.
 *
 * Returns: (transfer none): the version, e.g. "0.1.0"
 */
const gchar *
ticker_version_string(
	void
){
	return TICKER_VERSION_STRING;
}

/**
 * ticker_version_git_sha:
 *
 * The short git commit the library was built from.
 *
 * Returns: (transfer none): the commit hash, or "unknown" outside git
 */
const gchar *
ticker_version_git_sha(
	void
){
	return TICKER_GIT_SHA;
}
