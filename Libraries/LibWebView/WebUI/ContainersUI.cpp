/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NeverDestroyed.h>
#include <LibWebView/Application.h>
#include <LibWebView/Container.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebUI/ContainersUI.h>

namespace WebView {

static NeverDestroyed<HashTable<ContainersUI*>> s_open_pages;

ContainersUI::~ContainersUI()
{
    s_open_pages->remove(this);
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

    TRY(Application::create_container(*name, *color, *icon, *is_isolated));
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
    register_interface("saveContainer"sv, [this](auto const& data) {
        async_send_message("containerSaved"sv, !save_container(data).is_error());
    });
    register_interface("moveContainer"sv, [this](auto const& data) {
        async_send_message("containerMoved"sv, !move_container(data).is_error());
    });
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
    for (auto const& container : Application::containers())
        containers.must_append(container.to_json());

    JsonObject data;
    data.set("containers"sv, move(containers));
    data.set("readOnly"sv, Application::containers_are_read_only());
    async_send_message("loadContainers"sv, move(data));
}

}
