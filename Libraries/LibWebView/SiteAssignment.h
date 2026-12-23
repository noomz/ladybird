/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <LibURL/Forward.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>

namespace WebView {

// The key a site is assigned by: the lowercase ASCII host of an http or https URL (IPv6 in brackets), followed by
// ":port" if the URL has a port that is not the default port of its scheme. A host with a "*" has no key, as that key
// would be a wildcard.
WEBVIEW_API Optional<String> host_key_for_url(URL::URL const&);

// Checks a host key that was stored or typed. "*." in front of a domain makes it a wildcard, which stands for that domain
// and all of its subdomains. NB: Without a scheme it cannot be known whether a port is the default port, so a port is
// kept as written.
WEBVIEW_API Optional<String> parse_host_key(StringView);

WEBVIEW_API bool is_wildcard_host_key(StringView host_key);

// Whether a host key is a wildcard for a public suffix, such as "*.co.uk", whose subdomains belong to different sites. It
// cannot be assigned, and one that was stored before its domain became a public suffix matches nothing.
WEBVIEW_API bool is_wildcard_of_public_suffix(StringView host_key);

// Checks a path that was stored or typed, and returns it as URLs spell it, without slashes at its end. The path "/" covers
// the whole host, which is the same as no path.
WEBVIEW_API ErrorOr<Optional<String>> parse_assignment_path(StringView);

// A site whose top-level pages open in a container. When never_ask is false, the user is asked first. A path limits it to
// that path and those below it, so a host may have several assignments, each with its own path.
struct WEBVIEW_API SiteAssignment {
    // NB: A member that is missing or of the wrong type, or a host key or path that is not in its canonical form, is an
    //     error. Only the path may be missing.
    static ErrorOr<SiteAssignment> from_json(JsonObject const&);
    JsonObject to_json() const;

    // What the assignment covers, such as "*.example.com/path". No two assignments have the same.
    String site() const;

    bool operator==(SiteAssignment const&) const = default;

    String host_key;
    ContainerId container;
    bool never_ask { false };
    Optional<String> path {};
};

// The assignment that applies to a URL: that of its exact host, or else of the longest wildcard that covers the host.
// Among those of the same host, the longest path that covers the URL wins.
WEBVIEW_API Optional<SiteAssignment> assignment_for_url(ReadonlySpan<SiteAssignment>, URL::URL const&);

// Whether a container that has a path of a host also keeps this URL of that host, as no assigned path covers it. Pages
// that a site needs, such as the one to sign in, are often outside the path.
WEBVIEW_API bool path_assignment_keeps_url(ReadonlySpan<SiteAssignment>, ContainerId const&, URL::URL const&);

}
