/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContainerConfirmation.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/ContainerConfirmUI.h>

namespace WebView {

void ContainerConfirmUI::register_interfaces()
{
    register_interface("loadContainerConfirmation"sv, [this](auto const&) {
        load_confirmation();
    });
    register_interface("answerContainerConfirmation"sv, [this](auto const& data) {
        answer(data);
    });
}

ViewImplementation* ContainerConfirmUI::view() const
{
    if (!has_client())
        return nullptr;

    auto* page = client().page(page_id());
    if (!page || !page->displays_tab())
        return nullptr;
    return &page->view();
}

static JsonValue container_to_show(ContainerId const& id)
{
    for (auto const& container : Application::containers()) {
        if (container.id != id)
            continue;
        JsonObject object;
        object.set("name"sv, container.name);
        object.set("color"sv, container_color_to_string(container.color));
        object.set("iconPath"sv, container_icon_path(container.icon));
        return object;
    }
    return {};
}

void ContainerConfirmUI::load_confirmation()
{
    auto* view = this->view();
    auto const* confirmation = view ? view->container_confirmation() : nullptr;
    if (!confirmation) {
        async_send_message("loadContainerConfirmation"sv, JsonValue {});
        return;
    }

    JsonObject object;
    object.set("token"sv, *ContainerConfirmations::token_in(view->url()));
    // Show the site as the user assigned it, to omit the credentials, path and query of the URL.
    object.set("host"sv, confirmation->assignment.site());
    object.set("assigned"sv, container_to_show(confirmation->assignment.container));
    if (auto const* current = confirmation->session_key.get_pointer<ContainerId>())
        object.set("current"sv, container_to_show(*current));
    async_send_message("loadContainerConfirmation"sv, move(object));
}

void ContainerConfirmUI::answer(JsonValue const& data)
{
    if (!data.is_object())
        return;

    auto token = data.as_object().get_string("token"sv);
    auto choice = data.as_object().get_string("choice"sv);
    if (!token.has_value() || !choice.has_value())
        return;

    Optional<ContainerConfirmationAnswer> answer;
    if (*choice == "assigned"sv)
        answer = ContainerConfirmationAnswer::OpenInAssignedContainer;
    else if (*choice == "stay"sv)
        answer = ContainerConfirmationAnswer::StayInCurrentSession;
    else if (*choice == "none"sv)
        answer = ContainerConfirmationAnswer::OpenWithoutContainer;
    if (!answer.has_value())
        return;

    if (auto* view = this->view())
        view->answer_container_confirmation({}, *token, *answer, data.as_object().get_bool("remember"sv).value_or(false));
}

}
