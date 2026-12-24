/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NeverDestroyed.h>
#include <AK/QuickSort.h>
#include <LibCore/Promise.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerProxy.h>
#include <LibWebView/Settings.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebUI/ContainersUI.h>

namespace WebView {

static NeverDestroyed<HashTable<ContainersUI*>> s_open_pages;

ContainersUI::~ContainersUI()
{
    stop_observing_permissions();
    s_open_pages->remove(this);
}

static StringView permission_decision_to_string(PermissionDecision decision)
{
    switch (decision) {
    case PermissionDecision::Allow:
        return "allow"sv;
    case PermissionDecision::AllowOnce:
        return "allow-once"sv;
    case PermissionDecision::Block:
        return "block"sv;
    }
    VERIFY_NOT_REACHED();
}

static ErrorOr<void> save_container(JsonValue const& data)
{
    if (!data.is_object())
        return Error::from_string_literal("Expected a container");
    auto const& object = data.as_object();
    auto name = object.get_string("name"sv);
    if (!name.has_value() || name->bytes_as_string_view().trim_whitespace().is_empty())
        return Error::from_string_literal("Container has no name");

    if (object.has("id"sv))
        return Application::update_container(TRY(Container::from_json(object)));

    auto color = container_color_from_string(object.get_string("color"sv).value_or({}));
    auto icon = container_icon_from_string(object.get_string("icon"sv).value_or({}));
    auto is_isolated = object.get_bool("is_isolated"sv);
    if (!color.has_value() || !icon.has_value() || !is_isolated.has_value())
        return Error::from_string_literal("Invalid container options");

    Optional<HTTP::Proxy> proxy;
    if (object.has("proxy"sv))
        proxy = TRY(parse_container_proxy(object.get_string("proxy"sv).value_or({})));

    TRY(Application::create_container(*name, *color, *icon, *is_isolated, move(proxy)));
    return {};
}

static ErrorOr<void> move_container(JsonValue const& data)
{
    if (!data.is_object())
        return Error::from_string_literal("Expected a container move");
    auto const& object = data.as_object();
    auto id = ContainerId::from_string(object.get_string("id"sv).value_or({}));
    auto index = object.get_integer<size_t>("index"sv);
    if (!id.has_value() || !index.has_value())
        return Error::from_string_literal("Invalid container move");
    return Application::move_container(*id, *index);
}

static Optional<ContainerId> container_id(JsonValue const& data)
{
    if (!data.is_object())
        return {};
    return ContainerId::from_string(data.as_object().get_string("id"sv).value_or({}));
}

static bool add_site(JsonValue const& data)
{
    auto id = container_id(data);
    if (!id.has_value())
        return false;
    auto host = parse_host_key(data.as_object().get_string("host_key"sv).value_or({}));
    auto never_ask = data.as_object().get_bool("never_ask"sv);
    if (!host.has_value() || !never_ask.has_value())
        return false;
    return !Application::set_assignment(*host, *id, *never_ask, data.as_object().get_string("path"sv).copy()).is_error();
}

static bool remove_site(JsonValue const& data)
{
    auto id = container_id(data);
    if (!id.has_value())
        return false;
    auto host = data.as_object().get_string("host_key"sv);
    return host.has_value() && !Application::remove_assignment(*host, data.as_object().get_string("path"sv).copy(), *id).is_error();
}

void ContainersUI::register_interfaces()
{
    // NB: A private page receives neither the list nor the interfaces that can change it.
    if (client().is_private() == IsPrivate::Yes) {
        register_interface("loadContainers"sv, [this](auto const&) {
            async_send_message("containersUnavailable"sv, JsonObject {});
        });
        return;
    }

    register_interface("loadContainers"sv, [this](auto const&) {
        // Send the icon paths before subscribing the page to registry changes.
        JsonObject icons;
#define ADD_ICON(name, key) icons.set(key##sv, container_icon_path(ContainerIcon::name));
        ENUMERATE_CONTAINER_ICONS(ADD_ICON)
#undef ADD_ICON
        async_send_message("containerIcons"sv, move(icons));
        s_open_pages->set(this);
        load_containers();
    });
    register_interface("setChooseContainerForNewTab"sv, [](auto const& data) {
        if (!data.is_bool())
            return;
        Application::settings().set_choose_container_for_new_tab(data.as_bool());
        containers_changed();
    });
    register_interface("saveContainer"sv, [this](auto const& data) {
        async_send_message("containerSaved"sv, !save_container(data).is_error());
    });
    register_interface("moveContainer"sv, [this](auto const& data) {
        async_send_message("containerMoved"sv, !move_container(data).is_error());
    });
    register_interface("addContainerSite"sv, [this](auto const& data) {
        async_send_message("containerSiteAdded"sv, add_site(data));
    });
    register_interface("removeContainerSite"sv, [this](auto const& data) {
        async_send_message("containerSiteRemoved"sv, remove_site(data));
    });
    register_interface("loadContainerPermissions"sv, [this](auto const& data) {
        load_permissions(data);
    });
    register_interface("closeContainerPermissions"sv, [this](auto const&) {
        stop_observing_permissions();
    });
    register_interface("revokeContainerPermission"sv, [this](auto const& data) {
        async_send_message("containerPermissionRevoked"sv, revoke_permission(data));
    });
    register_interface("prepareContainerAction"sv, [this](auto const& data) {
        m_pending_action = container_action(data);
        JsonObject reply;
        if (m_pending_action.has_value()) {
            reply.set("id"sv, m_pending_action->id.to_string());
            reply.set("remove"sv, m_pending_action->remove);
            reply.set("tabCount"sv, m_pending_action->tabs.size());
        }
        async_send_message("containerActionPrepared"sv, move(reply));
    });
    register_interface("cancelContainerAction"sv, [this](auto const&) {
        m_pending_action.clear();
    });
    register_interface("confirmContainerAction"sv, [this](auto const& data) {
        confirm_action(data);
    });
}

Optional<ContainersUI::ContainerAction> ContainersUI::container_action(JsonValue const& data)
{
    auto id = container_id(data);
    if (!id.has_value() || Application::containers_are_read_only())
        return {};
    auto remove = data.as_object().get_bool("remove"sv);
    if (!remove.has_value() || !Application::containers().first_matching([&](auto const& container) { return container.id == *id; }).has_value())
        return {};

    auto tabs = Application::the().container_tabs(*id);
    quick_sort(tabs.view_ids);
    quick_sort(tabs.unloaded_tab_ids);
    return ContainerAction { *id, *remove, move(tabs) };
}

void ContainersUI::confirm_action(JsonValue const& data)
{
    // NB: Even with the same count, a different set of tabs may now be open in another window.
    auto action = exchange(m_pending_action, {});
    if (!action.has_value() || action != container_action(data)) {
        async_send_message("containerActionFinished"sv, "changed"_string);
        return;
    }

    // Closing the tabs can close this page, too.
    auto finish = [weak_this = make_weak_ptr<ContainersUI>()](String status) {
        if (auto self = weak_this.strong_ref(); self && self->has_client())
            self->async_send_message("containerActionFinished"sv, move(status));
    };
    auto failed = [finish](Error&) { finish("failed"_string); };
    auto& app = Application::the();
    if (action->remove) {
        app.remove_container(action->id, app.close_tabs_in_ui(false))
            ->when_resolved([finish](RemoveContainerResult result) {
                finish(result == RemoveContainerResult::Deferred ? "deferred"_string : "removed"_string);
            })
            .when_rejected(move(failed));
    } else {
        app.clear_container_data(action->id, app.close_tabs_in_ui(true))
            ->when_resolved([finish](ClearContainerDataResult result) {
                finish(result == ClearContainerDataResult::Deferred ? "deferred"_string : "cleared"_string);
            })
            .when_rejected(move(failed));
    }
}

void ContainersUI::containers_changed()
{
    for (auto* page : *s_open_pages) {
        if (page->has_client())
            page->load_containers();
    }
}

void ContainersUI::load_containers()
{
    JsonArray containers;
    auto visible = Application::containers();
    if (m_selected_container.has_value() && !visible.first_matching([&](auto const& container) { return container.id == *m_selected_container; }).has_value())
        stop_observing_permissions();
    for (auto const& container : visible)
        containers.must_append(container.to_json());

    JsonArray assignments;
    for (auto const& assignment : Application::site_assignments())
        assignments.must_append(assignment.to_json());

    JsonObject data;
    data.set("containers"sv, move(containers));
    data.set("assignments"sv, move(assignments));
    data.set("readOnly"sv, Application::containers_are_read_only());
    data.set("chooseContainerForNewTab"sv, Application::settings().choose_container_for_new_tab());
    async_send_message("loadContainers"sv, move(data));
}

void ContainersUI::stop_observing_permissions()
{
    if (auto* manager = m_permission_manager.ptr())
        manager->unregister_observer(*this);
    m_permission_manager = nullptr;
    m_selected_container.clear();
}

void ContainersUI::load_permissions(JsonValue const& data)
{
    stop_observing_permissions();
    auto id = container_id(data);
    if (!id.has_value()) {
        async_send_message("containerPermissions"sv, JsonObject {});
        return;
    }

    auto session = Application::container_session_with_data(*id);
    if (!session.is_error() && session.value()) {
        // NB: The dialog must not keep a removed container's session alive.
        m_selected_container = *id;
        m_permission_manager = *session.value()->permission_manager;
        m_permission_manager->register_observer(*this);
        permissions_changed(*m_permission_manager);
        return;
    }

    JsonObject reply;
    reply.set("id"sv, id->to_string());
    if (!session.is_error())
        reply.set("permissions"sv, JsonArray {});
    async_send_message("containerPermissions"sv, move(reply));
}

void ContainersUI::permissions_changed(PermissionManager const& manager)
{
    if (!has_client())
        return;
    JsonArray permissions;
    for (auto name : Web::Permissions::PERMISSION_NAMES) {
        for (auto const& site : manager.site_decisions(name)) {
            JsonObject entry;
            entry.set("origin"sv, site.origin.serialize());
            entry.set("name"sv, Web::Permissions::to_string(name));
            entry.set("decision"sv, permission_decision_to_string(site.decision));
            permissions.must_append(move(entry));
        }
    }
    JsonObject reply;
    reply.set("id"sv, m_selected_container->to_string());
    reply.set("permissions"sv, move(permissions));
    async_send_message("containerPermissions"sv, move(reply));
}

bool ContainersUI::revoke_permission(JsonValue const& data)
{
    auto id = container_id(data);
    if (!id.has_value() || id != m_selected_container || !m_permission_manager || Application::containers_are_read_only())
        return false;
    auto name = Web::Permissions::permission_name_from_string(data.as_object().get_string("name"sv).value_or({}));
    auto origin = data.as_object().get_string("origin"sv);
    if (!name.has_value() || !origin.has_value())
        return false;

    for (auto const& site : m_permission_manager->site_decisions(*name)) {
        if (site.origin.serialize() == *origin) {
            m_permission_manager->set_decision(*name, site.origin, {});
            return true;
        }
    }
    return false;
}

}
