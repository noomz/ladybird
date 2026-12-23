/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibHTTP/Proxy.h>
#include <LibWebView/Forward.h>

namespace WebView {

// The proxy of a container, written as <scheme>://<host>:<port>.
// NB: A user name and password are refused, as Containers.json would keep them in plain text.
WEBVIEW_API ErrorOr<HTTP::Proxy> parse_container_proxy(StringView);
WEBVIEW_API String serialize_container_proxy(HTTP::Proxy const&);

// What the RequestServers of the session connect through: the proxy of its container for everything, or else what the
// browser as a whole is configured with.
WEBVIEW_API HTTP::ProxyConfiguration proxy_configuration_for(BrowsingSession const&);

// None of WebRTC's traffic could go through a proxy, so a session that uses one gets no network access for it.
WEBVIEW_API bool webrtc_may_use_network(BrowsingSession const&);

// Tells the running helpers of the session that its proxy changed.
void apply_changed_proxy(BrowsingSession&);

}
