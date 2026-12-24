/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SiteAssignment.h>

namespace WebView {

// What extensions know of the assignments of a host, which leaves out those with a path, a port or an IPv6 address, and
// wildcards of a public suffix (SPEC V35). An assignment of the exact host and one of its wildcard that lead to the same
// container are one association.
struct WEBVIEW_API SiteAssociation {
    bool operator==(SiteAssociation const&) const = default;

    String host;
    ContainerId container;
    bool includes_subdomains { false };
};

// The host that an extension names as a site, in the form that host keys have, or none if it is anything but a host.
WEBVIEW_API Optional<String> parse_site(StringView);

// Whether the host can have a wildcard, which an IP address and a public suffix cannot.
WEBVIEW_API bool site_can_include_subdomains(StringView host);

// The associations of each host are next to each other, that of the exact host first.
WEBVIEW_API Vector<SiteAssociation> site_associations_of(ReadonlySpan<SiteAssignment>);

// The association that a load of the host follows, which may be that of a parent domain.
WEBVIEW_API Optional<SiteAssociation> site_association_for_host(ReadonlySpan<SiteAssignment>, StringView host);

// Makes the assignments of the host say what the association says. Without a value for the subdomains, an association
// that is there keeps its own, and where the exact host and its wildcard lead to different containers, only the exact
// host changes. An assignment that is new or moves never asks, as an extension is promised that the site opens there.
WEBVIEW_API void apply_site_association(Vector<SiteAssignment>&, String const& host, ContainerId const&, Optional<bool> includes_subdomains);

// Whether the assignment is one that an association of the host stands for.
WEBVIEW_API bool is_assignment_of_site(SiteAssignment const&, StringView host);

}
