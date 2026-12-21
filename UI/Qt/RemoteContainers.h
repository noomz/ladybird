/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/SiteAssignment.h>

#include <QObject>

namespace Ladybird {

// The Hub's containers and their sites, as the UI shows them.
class RemoteContainers final : public QObject {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    struct State {
        Vector<WebView::Container> containers;
        Vector<WebView::SiteAssignment> site_assignments;
        bool is_read_only { true };
    };

    static RemoteContainers& the();

    void set_state(Vector<WebView::Container>, Vector<WebView::SiteAssignment>, bool is_read_only);
    State const& state_for(WebView::IsPrivate) const;
    Optional<WebView::Container const&> container_for(WebView::SessionKey const&) const;

signals:
    void containers_changed();

private:
    State m_state;
};

}
