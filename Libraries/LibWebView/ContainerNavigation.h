/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibWebView/SiteAssignment.h>
#include <LibWebView/SessionKey.h>

namespace WebView {

// The first navigation identifies a redirect chain, even when a new view continues it with a new navigation ID.
struct WEBVIEW_API ContainerNavigation {
    Utf16String chain_id;
    Vector<ContainerId> reopened_in {};
    bool explicit_session { false };
    // The assignment the user chose not to follow on the confirm page. The view that loads the URL remembers it.
    Optional<SiteAssignment> declined_assignment {};

    // The assignment that has the navigation leave the current session, directly or once the user confirms it.
    Optional<SiteAssignment> assignment_to_follow(SessionKey const&, URL::URL const&, StringView method, bool has_body) const;
};

}
