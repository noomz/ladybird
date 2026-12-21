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
    static RemoteContainers& the();

    void set_state(Vector<WebView::Container>, Vector<WebView::SiteAssignment>, bool is_read_only);

    Vector<WebView::Container> const& containers() const { return m_containers; }
    Vector<WebView::SiteAssignment> const& site_assignments() const { return m_site_assignments; }
    // Whether the Hub refuses changes until the containers file is fixed.
    bool is_read_only() const { return m_is_read_only; }

private:
    Vector<WebView::Container> m_containers;
    Vector<WebView::SiteAssignment> m_site_assignments;
    bool m_is_read_only { false };
};

}
