/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/BrowsingSession.h>
#include <UI/Qt/RemoteContainers.h>

namespace Ladybird {

RemoteContainers& RemoteContainers::the()
{
    static RemoteContainers s_the;
    return s_the;
}

void RemoteContainers::set_state(Vector<WebView::Container> containers, Vector<WebView::SiteAssignment> site_assignments, bool is_read_only)
{
    m_state = { move(containers), move(site_assignments), is_read_only };
}

RemoteContainers::State const& RemoteContainers::state_for(WebView::IsPrivate is_private) const
{
    // NB: Private windows have neither container menu choices nor site assignments, even after a Hub update.
    static State const private_state;
    if (is_private == WebView::IsPrivate::Yes)
        return private_state;
    return m_state;
}

}
