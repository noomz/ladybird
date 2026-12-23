/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/RemoteContainers.h>
#include <UI/Qt/Tab.h>

#include <QAction>
#include <QMenu>

namespace Ladybird {

// The tabs without a container come first, then those of each container in the order that the menus list them.
Vector<Tab*> BrowserWindow::tabs_in_container_order()
{
    auto const& containers = container_state().containers;
    auto rank_of = [&](Tab const& tab) -> size_t {
        auto const* id = tab.session_key().get_pointer<WebView::ContainerId>();
        if (!id)
            return 0;
        // NB: A container that is being removed is not listed anymore, so its tabs go last.
        auto index = containers.find_first_index_if([&](auto const& container) { return container.id == *id; });
        return index.value_or(containers.size()) + 1;
    };

    Vector<Tab*> tabs;
    tabs.ensure_capacity(tab_count());
    for (auto pinned : { true, false }) {
        for (size_t rank = 0; rank <= containers.size() + 1; ++rank) {
            for (int i = 0; i < tab_count(); ++i) {
                if (auto* tab = tab_at(i); tab->is_pinned() == pinned && rank_of(*tab) == rank)
                    tabs.unchecked_append(tab);
            }
        }
    }
    return tabs;
}

void BrowserWindow::sort_tabs_by_container()
{
    if (m_is_private == WebView::IsPrivate::Yes)
        return;

    auto batch = batch_reports_to_hub();
    auto tabs = tabs_in_container_order();
    for (size_t i = 0; i < tabs.size(); ++i)
        move_tab(tab_index(tabs[i]), static_cast<int>(i));
    // NB: A report names one moved tab at most. Without a name, the Hub finds every tab that moved.
    m_held_back_moved_view_id = {};
}

void BrowserWindow::add_sort_tabs_by_container_action(QMenu& menu)
{
    auto tabs = tabs_in_container_order();
    bool is_sorted = true;
    for (size_t i = 0; i < tabs.size(); ++i)
        is_sorted &= tabs[i] == tab_at(static_cast<int>(i));
    if (is_sorted)
        return;

    menu.addSeparator();
    auto* action = menu.addAction("Sort Tabs by Container");
    connect(action, &QAction::triggered, this, &BrowserWindow::sort_tabs_by_container);
}

}
