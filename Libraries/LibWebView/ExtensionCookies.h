/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SessionKey.h>

// The Hub's side of the cookies API of extensions, on the cookie jars of the sessions, each a store that a call names by
// its ID, see ExtensionCookieStores.h. An extension uses the private one only if it runs in private windows. Which
// cookies an extension sees is decided in LibWebView/Rust/src/web_extensions/cookies.rs.
// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/cookies
namespace WebView::ExtensionCookies {

void handle_request(WebContentPage&, Extension const&, ExtensionAPIReply reply, StringView function_name, StringView arguments_json);

// A cookie of the jar of the session with the key changed, which fires cookies.onChanged in the pages of each extension
// that sees the cookie.
void cookie_did_change(SessionKey const&, HTTP::Cookie::Cookie const&, CookieChange);

}
