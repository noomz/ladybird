/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/SiteAssignment.h>

#include <QObject>

namespace Ladybird {

inline constexpr Array<Qt::Key, 10> CONTAINER_SHORTCUT_KEYS {
    Qt::Key_1,
    Qt::Key_2,
    Qt::Key_3,
    Qt::Key_4,
    Qt::Key_5,
    Qt::Key_6,
    Qt::Key_7,
    Qt::Key_8,
    Qt::Key_9,
    Qt::Key_0,
};

constexpr Optional<size_t> container_shortcut_index(Qt::Key key)
{
    if (key >= Qt::Key_1 && key <= Qt::Key_9)
        return static_cast<size_t>(key - Qt::Key_1);
    if (key == Qt::Key_0)
        return 9;
    return {};
}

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
    // Shows a container that the Hub has just created, for which the list that holds it is still on its way.
    void add_container(WebView::Container);
    State const& state_for(WebView::IsPrivate) const;
    Optional<WebView::Container const&> container_for(WebView::SessionKey const&) const;

signals:
    void containers_changed();

private:
    State m_state;
};

}
