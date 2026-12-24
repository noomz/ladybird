/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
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

Optional<WebView::Container> ConnectionFromUI::create_temporary_container()
{
    auto container = Application::create_temporary_container();
    if (container.is_error()) {
        warnln("Unable to create temporary container: {}", container.error());
        return {};
    }
    return container.release_value();
}

void ConnectionFromUI::update_container(WebView::Container container)
{
    if (auto result = Application::update_container(container); result.is_error())
        warnln("Unable to update container {}: {}", container.id, result.error());
}

void ConnectionFromUI::set_site_assignment(String host_key, Optional<String> path, WebView::ContainerId container_id, bool never_ask)
{
    if (auto result = Application::set_assignment(host_key, container_id, never_ask, path); result.is_error())
        warnln("Unable to assign {}{} to container {}: {}", host_key, path.value_or({}), container_id, result.error());
}

void ConnectionFromUI::remove_site_assignment(String host_key, Optional<String> path)
{
    if (auto result = Application::remove_assignment(host_key, path); result.is_error())
        warnln("Unable to remove the container assignment of {}{}: {}", host_key, path.value_or({}), result.error());
}

static String describe(Error const& error)
{
    return MUST(String::formatted("{}", error));
}

void ConnectionFromUI::remove_container(WebView::ContainerId container_id)
{
    // NB: A tab of a container that is gone could not load again, so the UI does not keep it for reopening.
    auto& app = Application::the();
    app.remove_container(container_id, app.close_tabs_in_ui(false))
        ->when_resolved([container_id](WebView::RemoveContainerResult result) {
            if (auto* ui = ConnectionFromUI::the())
                ui->send<Messages::HubClient::ContainerRemoved>(container_id, Optional<String> {}, result == WebView::RemoveContainerResult::Deferred);
        })
        .when_rejected([container_id](Error& error) {
            warnln("Unable to remove container {}: {}", container_id, error);
            if (auto* ui = ConnectionFromUI::the())
                ui->send<Messages::HubClient::ContainerRemoved>(container_id, describe(error), false);
        });
}

void ConnectionFromUI::remove_temporary_container(WebView::ContainerId container_id)
{
    auto is_listed = [container_id] {
        return any_of(Application::containers(), [&](auto const& container) { return container.id == container_id; });
    };
    // NB: The container is no longer listed once its removal has begun.
    auto const was_listed = is_listed();
    Application::the().remove_temporary_container(container_id)->when_resolved([container_id](WebView::RemoveContainerResult result) {
                                                                   if (auto* ui = ConnectionFromUI::the())
                                                                       ui->send<Messages::HubClient::ContainerRemoved>(container_id, Optional<String> {}, result == WebView::RemoveContainerResult::Deferred);
                                                               })
        .when_rejected([container_id, is_listed, was_listed](Error& error) {
            // NB: The UI does not know all that uses the container, so a refusal, which leaves it listed, is no failure.
            if (was_listed && !is_listed())
                warnln("Unable to remove temporary container {}: {}", container_id, error);
            if (auto* ui = ConnectionFromUI::the())
                ui->send<Messages::HubClient::ContainerRemoved>(container_id, describe(error), false);
        });
}

void ConnectionFromUI::clear_container_data(WebView::ContainerId container_id)
{
    auto& app = Application::the();
    app.clear_container_data(container_id, app.close_tabs_in_ui(true))
        ->when_resolved([container_id](WebView::ClearContainerDataResult result) {
            // NB: The UI has heard of a clear that is done, see Application::did_clear_container_data().
            if (auto* ui = ConnectionFromUI::the(); ui && result == WebView::ClearContainerDataResult::Deferred)
                ui->send<Messages::HubClient::ContainerDataCleared>(container_id, Optional<String> {}, true);
        })
        .when_rejected([container_id](Error& error) {
            warnln("Unable to clear the data of container {}: {}", container_id, error);
            if (auto* ui = ConnectionFromUI::the())
                ui->send<Messages::HubClient::ContainerDataCleared>(container_id, describe(error), false);
        });
}

void ConnectionFromUI::container_tabs_kept_open(u64 request_id)
{
    Application::the().stop_waiting_for_tabs_to_close(request_id);
}

void ConnectionFromUI::did_drop_pending_page_state(WebView::ContainerId container_id)
{
    // NB: A container that still waits is one whose page state the next start drops.
    if (auto result = Application::did_drop_pending_page_state(container_id); result.is_error())
        warnln("Unable to record that the page state of container {} was dropped: {}", container_id, result.error());
}

void ConnectionFromUI::did_drop_container_page_state(u64 request_id, bool dropped)
{
    Application::the().did_drop_page_state_in_ui(request_id, dropped);
}

void ConnectionFromUI::open_context_menu_link_in_container(u64 view_id, u64 context_menu_id, WebView::ContainerId container_id)
{
    auto* ui = ConnectionFromUI::the();
    auto view = WebView::ViewImplementation::find_view_by_id(view_id);
    if (!ui || !view.has_value() || view->is_private() == WebView::IsPrivate::Yes)
        return;
    auto navigation = view->take_context_menu_link(context_menu_id);
    if (!navigation.has_value())
        return;
    ui->send<Messages::HubClient::AppOpenNavigationInNewTab>(navigation->descriptor, Web::HTML::ActivateTab::No, view_id, WebView::SessionKey { move(container_id) }, true);
    WebView::WebContentPage::hold_navigation(navigation.release_value());
}

}
