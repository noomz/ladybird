/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/Container.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/WebUI.h>

namespace WebView {

class ContainersUI final
    : public WebUI
    , public PermissionManagerObserver {
    WEB_UI(ContainersUI);

public:
    virtual ~ContainersUI() override;

    static void containers_changed();

private:
    virtual void register_interfaces() override;
    virtual void permissions_changed(PermissionManager const&) override;

    void load_containers();
    void stop_observing_permissions();
    void load_permissions(JsonValue const&);
    bool revoke_permission(JsonValue const&);

    Optional<ContainerId> m_selected_container;
    WeakPtr<PermissionManager> m_permission_manager;
};

}
