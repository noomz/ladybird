/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/TypeCasts.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/HiddenContainerTabs.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/RemoteContainers.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TemporaryContainers.h>

#include <QApplication>
#include <QTimer>

namespace Ladybird {

TemporaryContainers& TemporaryContainers::the()
{
    static TemporaryContainers s_the;
    return s_the;
}

void TemporaryContainers::tab_or_view_destroyed(WebView::SessionKey const& session_key)
{
    auto const* id = session_key.get_pointer<WebView::ContainerId>();
    if (!id)
        return;
    m_containers_to_check.set(*id);
    queue_check();
}

void TemporaryContainers::window_opened()
{
    queue_check();
}

void TemporaryContainers::pending_download_ended()
{
    queue_check();
}

void TemporaryContainers::download_updated(RemoteDownloads::Download const& download)
{
    // NB: The Hub does not tell which container a download is in, so the end of any download may free one.
    if (!WebView::FileDownloader::status_is_active(download.status))
        queue_check();
}

void TemporaryContainers::download_removed(u64, WebView::IsPrivate)
{
    queue_check();
}

void TemporaryContainers::remove_unused_after_start(SessionStore const& session_store)
{
    // NB: After a crash the user may still restore the tabs, and without the stores of the last run, nothing here knows
    //     which containers its tabs are in.
    if (!session_store.is_persistent() || session_store.consecutive_unclean_exits() > 0 || !Application::hidden_container_tabs().is_persistent())
        return;

    for (auto const& container : RemoteContainers::the().state_for(WebView::IsPrivate::No).containers) {
        if (container.is_temporary)
            m_containers_to_check.set(container.id);
    }
    queue_check();
}

bool TemporaryContainers::did_answer_removal(WebView::ContainerId const& id, bool is_removed)
{
    auto should_check_again = m_removals.take(id);
    if (!should_check_again.has_value())
        return false;
    if (is_removed)
        m_containers_to_check.remove(id);
    else if (*should_check_again)
        queue_check();
    return true;
}

// NB: What triggers a check may be in the middle of closing or opening tabs, so the check waits until that is done.
void TemporaryContainers::queue_check()
{
    if (m_containers_to_check.is_empty() || m_check_is_queued)
        return;
    m_check_is_queued = true;
    QTimer::singleShot(0, qApp, [this] {
        m_check_is_queued = false;
        check();
    });
}

// NB: The session store counts the last window as left open until another one opens. A window whose last tab closed is
//     about to close itself.
static bool has_ordinary_window()
{
    return any_of(QApplication::topLevelWidgets(), [](auto* widget) {
        auto* window = as_if<BrowserWindow>(widget);
        return window && window->is_private() == WebView::IsPrivate::No && window->tab_count() > 0;
    });
}

static bool is_in_use(WebView::ContainerId const& id)
{
    // NB: This also finds a tab that has not loaded, and one that is closed but not deleted yet.
    WebView::SessionKey const session_key { id };
    auto has_tab = any_of(QApplication::allWidgets(), [&](auto* widget) {
        auto const* tab = as_if<Tab>(widget);
        return tab && tab->session_key() == session_key;
    });
    if (has_tab)
        return true;

    // NB: After a crash, the user is offered to restore the tabs that did not come back by themselves.
    if (Application::session_store(WebView::IsPrivate::No).has_unrestored_tab_in(id))
        return true;

    auto hidden_tabs = Application::hidden_container_tabs().tabs_of(id);
    return hidden_tabs.is_error() || !hidden_tabs.value().is_empty();
}

void TemporaryContainers::check()
{
    auto* hub = HubConnection::the_if_connected();
    if (!hub || Application::the().is_finishing_quit() || !has_ordinary_window())
        return;

    m_containers_to_check.remove_all_matching([](auto const& id) {
        auto container = RemoteContainers::the().container_for(id);
        return !container.has_value() || !container->is_temporary || is_in_use(id);
    });
    for (auto const& id : m_containers_to_check) {
        if (auto removal = m_removals.find(id); removal != m_removals.end()) {
            removal->value = true;
            continue;
        }
        m_removals.set(id, false);
        hub->async_remove_temporary_container(id);
    }
}

}
