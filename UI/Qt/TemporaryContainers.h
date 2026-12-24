/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/Noncopyable.h>
#include <LibWebView/Container.h>
#include <LibWebView/SessionKey.h>
#include <UI/Qt/RemoteDownloads.h>

namespace Ladybird {

class SessionStore;

// Asks the Hub to remove each temporary container, with its data, once nothing uses it (SPEC V34). Only a container that
// lost a tab in this run is looked at, so that one that was just created stays until its first tab is there.
class TemporaryContainers final : private RemoteDownloadsObserver {
    AK_MAKE_NONCOPYABLE(TemporaryContainers);
    AK_MAKE_NONMOVABLE(TemporaryContainers);

public:
    static TemporaryContainers& the();

    // A tab may never have had a view, and a view, such as that of a picture-in-picture window, may outlive its tab.
    void tab_or_view_destroyed(WebView::SessionKey const&);
    void window_opened();
    // The Hub refuses to remove a container for a download that the UI does not know of yet.
    void pending_download_ended();
    // Looks at every temporary container, once the windows and tabs of the last run are restored.
    void remove_unused_after_start(SessionStore const&);

    // Returns whether the Hub was asked from here to remove the container.
    bool did_answer_removal(WebView::ContainerId const&, bool is_removed);

private:
    TemporaryContainers() = default;

    virtual void download_updated(RemoteDownloads::Download const&) override;
    virtual void download_removed(u64, WebView::IsPrivate) override;

    void queue_check();
    void check();

    HashTable<WebView::ContainerId> m_containers_to_check;
    // The containers that the Hub has yet to answer for, and whether to check again if it refuses.
    HashMap<WebView::ContainerId, bool> m_removals;
    bool m_check_is_queued { false };
};

}
