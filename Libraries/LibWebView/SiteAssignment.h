/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/Forward.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>

namespace WebView {

// The key a site is assigned by: the lowercase ASCII host of an http or https URL (IPv6 in brackets), followed by
// ":port" if the URL has a port that is not the default port of its scheme.
WEBVIEW_API Optional<String> host_key_for_url(URL::URL const&);

// Checks a host key that was stored or typed. NB: Without a scheme it cannot be known whether a port is the default
// port, so a port is kept as written.
WEBVIEW_API Optional<String> parse_host_key(StringView);

// A site whose top-level pages open in a container. When never_ask is false, the user is asked first.
struct WEBVIEW_API SiteAssignment {
    // NB: A member that is missing or of the wrong type, or a host key that is not in its canonical form, is an error.
    static ErrorOr<SiteAssignment> from_json(JsonObject const&);
    JsonObject to_json() const;

    bool operator==(SiteAssignment const&) const = default;

    String host_key;
    ContainerId container;
    bool never_ask { false };
};

}
