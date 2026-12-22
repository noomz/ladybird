/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibWebView/SessionKey.h>

namespace WebView {

// The first navigation identifies a redirect chain, even when a new view continues it with a new navigation ID.
struct WEBVIEW_API ContainerNavigation {
    Utf16String chain_id;
    Vector<ContainerId> reopened_in {};
    bool explicit_session { false };

    Optional<ContainerId> target_for(SessionKey const&, URL::URL const&, StringView method, bool has_body) const;
};

}
