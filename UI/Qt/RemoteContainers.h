/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <LibWebView/Container.h>
#include <LibWebView/SiteAssignment.h>

namespace Ladybird {

// The Hub's containers and their sites, as the UI shows them.
class RemoteContainers {
public:
    struct State {
        Vector<WebView::Container> containers;
        Vector<WebView::SiteAssignment> site_assignments;
        bool is_read_only { true };
    };

    static RemoteContainers& the();

    void set_state(Vector<WebView::Container>, Vector<WebView::SiteAssignment>, bool is_read_only);
    State const& state_for(WebView::IsPrivate) const;

private:
    State m_state;
};

}
