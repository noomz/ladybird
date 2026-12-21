/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Hub/Application.h>
#include <Hub/ConnectionFromUI.h>

namespace Hub {

void ConnectionFromUI::observe_containers()
{
    // NB: The registry calls this while it holds the lock of the containers file, so it only tells the UI.
    Application::the().on_containers_changed = [this] {
        send<Messages::HubClient::ContainersChanged>(Application::containers(), Application::site_assignments(), Application::containers_are_read_only());
    };
}

void ConnectionFromUI::stop_observing_containers()
{
    Application::the().on_containers_changed = nullptr;
}

void ConnectionFromUI::create_container(String name, WebView::ContainerColor color, WebView::ContainerIcon icon, bool is_isolated)
{
    if (auto result = Application::create_container(move(name), color, icon, is_isolated); result.is_error())
        warnln("Unable to create container: {}", result.error());
}

void ConnectionFromUI::update_container(WebView::Container container)
{
    if (auto result = Application::update_container(container); result.is_error())
        warnln("Unable to update container {}: {}", container.id, result.error());
}

void ConnectionFromUI::set_site_assignment(String host_key, WebView::ContainerId container_id, bool never_ask)
{
    if (auto result = Application::set_assignment(host_key, container_id, never_ask); result.is_error())
        warnln("Unable to assign {} to container {}: {}", host_key, container_id, result.error());
}

void ConnectionFromUI::remove_site_assignment(String host_key)
{
    if (auto result = Application::remove_assignment(host_key); result.is_error())
        warnln("Unable to remove the container assignment of {}: {}", host_key, result.error());
}

}
