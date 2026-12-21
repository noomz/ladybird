/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/RemoteContainers.h>

namespace Ladybird {

RemoteContainers& RemoteContainers::the()
{
    static RemoteContainers s_the;
    return s_the;
}

void RemoteContainers::set_state(Vector<WebView::Container> containers, Vector<WebView::SiteAssignment> site_assignments, bool is_read_only)
{
    m_containers = move(containers);
    m_site_assignments = move(site_assignments);
    m_is_read_only = is_read_only;
}

}
