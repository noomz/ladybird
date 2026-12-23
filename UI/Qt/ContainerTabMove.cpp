/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/Tab.h>

namespace Ladybird {

Optional<int> BrowserWindow::nearest_tab_outside_of(WebView::SessionKey const& session_key, int index)
{
    auto is_outside = [&](int i) { return i >= 0 && i < tab_count() && tab_at(i)->session_key() != session_key; };
    for (int distance = 1; distance < tab_count(); ++distance) {
        if (is_outside(index + distance))
            return index + distance;
        if (is_outside(index - distance))
            return index - distance;
    }
    return {};
}

void BrowserWindow::move_container_tabs_to_new_window(Tab& menu_tab)
{
    auto const session_key = menu_tab.session_key();
    if (m_is_private == WebView::IsPrivate::Yes || !session_key.has<WebView::ContainerId>())
        return;
    auto menu_tab_index = tab_index(&menu_tab);
    if (menu_tab_index < 0 || !nearest_tab_outside_of(session_key, menu_tab_index).has_value())
        return;

    Vector<Tab*> tabs;
    for (int i = 0; i < tab_count(); ++i) {
        if (auto* tab = tab_at(i); tab->session_key() == session_key)
            tabs.append(tab);
    }
    auto moves_current_tab = m_current_tab->session_key() == session_key;
    auto* selected_tab = moves_current_tab ? m_current_tab : &menu_tab;

    // NB: The window opens where one for a single tab does, but it shows only once it has all of its tabs.
    auto position = mapToGlobal(QPoint(width() / 4, height() / 4));
    WindowConfiguration configuration {
        .x = Web::DevicePixels { position.x() - 160 },
        .y = Web::DevicePixels { position.y() - 18 },
        .width = Web::DevicePixels { width() },
        .height = Web::DevicePixels { height() },
        .maximized = isMaximized(),
    };
    auto& window = Application::the().new_window({}, configuration, IsPopupWindow::No, m_is_private, {}, ShowWindow::No);
    {
        auto batch = batch_reports_to_hub();
        // NB: Selecting a tab loads it. So, a tab that stays is selected here before the current one leaves, and the tab
        //     to select in the new window goes there first, as a window selects the first tab that it gets.
        if (moves_current_tab)
            activate_tab(*nearest_tab_outside_of(session_key, tab_index(m_current_tab)));
        move_tab_to_window(tab_index(selected_tab), window, 0);
        for (size_t i = 0; i < tabs.size(); ++i) {
            if (tabs[i] != selected_tab)
                move_tab_to_window(tab_index(tabs[i]), window, static_cast<int>(i), Web::HTML::ActivateTab::No);
        }
    }

    // NB: The session store hears of the selection in the new window while it still has the tab in this one, and it then
    //     forgets the selection of both as the tab moves.
    for (auto* tab : { m_current_tab, window.current_tab() }) {
        if (auto session_tab_id = tab->session_tab_id(); session_tab_id.has_value())
            session().active_tab_changed(*session_tab_id);
    }

    if (configuration.maximized == true)
        window.showMaximized();
    else
        window.show();
    window.activateWindow();
    window.raise();
}

}
