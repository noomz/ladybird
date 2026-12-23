/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SessionKey.h>

// The IDs that extensions know browsing sessions by, as cookieStoreId and storeId: "firefox-default", "firefox-private",
// or "firefox-container-<n>", in the form that other browsers give them.
// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/cookies/CookieStore
namespace WebView::ExtensionCookieStores {

// NB: Extensions keep the ID of a container across restarts, so it follows from the ID of the container alone.
WEBVIEW_API String id_of(SessionKey const&);

// The session with the ID, or none if there is no such container.
WEBVIEW_API Optional<SessionKey> key_of(StringView store_id);

// The session that a page of the extension names by the ID, given the session of that page, or why it may not name it.
// Only an extension that runs in private windows may name the private session. A private window has no containers
// (SPEC V10), so a page in one names none, and a page in a container does not name the private session.
WEBVIEW_API ErrorOr<SessionKey, String> key_named_by(Extension const&, SessionKey const& caller, StringView store_id);

// Whether a page of the extension in the session of the caller may name each store that the cookieStoreId of the first of
// the arguments, a JSON array, names, as contentScripts.register() takes one ID or a list of them.
bool names_known_stores_only(Extension const&, SessionKey const& caller, StringView arguments_json);

}
