/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Base64.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/RefCounted.h>
#include <LibCore/Promise.h>
#include <LibWebView/Application.h>
#include <LibWebView/Container.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionContainers.h>
#include <LibWebView/ExtensionCookieStores.h>
#include <LibWebView/ExtensionRegistry.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace WebView::ExtensionContainers {

// NB: These are the colors that ContainerAppearance.cpp gives tabs in a light theme.
static StringView color_code(ContainerColor color)
{
    switch (color) {
    case ContainerColor::Blue:
        return "#0866c6"sv;
    case ContainerColor::Turquoise:
        return "#007974"sv;
    case ContainerColor::Green:
        return "#287a29"sv;
    case ContainerColor::Yellow:
        return "#987400"sv;
    case ContainerColor::Orange:
        return "#bc5400"sv;
    case ContainerColor::Red:
        return "#c12d31"sv;
    case ContainerColor::Pink:
        return "#b9297b"sv;
    case ContainerColor::Purple:
        return "#783bc2"sv;
    // NB: The browser draws this one in the color of the icons of its toolbar, which depends on the theme.
    case ContainerColor::Toolbar:
        return "#7c7c7d"sv;
    }
    VERIFY_NOT_REACHED();
}

// NB: The browser draws the icons from paths and has no files of them, so the URL holds the image itself, in the color.
static String icon_url(ContainerIcon icon, ContainerColor color)
{
    auto svg = ByteString::formatted(R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16"><path fill="none" stroke="{}" stroke-linecap="round" stroke-linejoin="round" d="{}"/></svg>)", color_code(color), container_icon_path(icon));
    return MUST(String::formatted("data:image/svg+xml;base64,{}", MUST(encode_base64(svg.bytes()))));
}

// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities/ContextualIdentity
static JsonObject identity_json(Container const& container)
{
    JsonObject object;
    object.set("name"sv, container.name);
    object.set("icon"sv, container_icon_to_string(container.icon));
    object.set("iconUrl"sv, icon_url(container.icon, container.color));
    object.set("color"sv, container_color_to_string(container.color));
    object.set("colorCode"sv, color_code(container.color));
    object.set("cookieStoreId"sv, ExtensionCookieStores::id_of(container.id));
    return object;
}

static ErrorOr<Container, String> container_with_store_id(JsonValue const& store_id)
{
    if (!store_id.is_string())
        return "The cookie store ID is not a string"_string;
    if (auto key = ExtensionCookieStores::key_of(store_id.as_string()); key.has_value()) {
        if (auto const* id = key->get_pointer<ContainerId>()) {
            for (auto const& container : Application::containers()) {
                if (container.id == *id)
                    return container;
            }
        }
    }
    return MUST(String::formatted("Invalid contextual identity: {}", store_id.as_string()));
}

// What create() and update() are told of a container, of which update() takes any part.
struct Details {
    Optional<String> name;
    Optional<ContainerColor> color;
    Optional<ContainerIcon> icon;
};

static ErrorOr<Details, String> read_details(JsonValue const& value)
{
    if (!value.is_object())
        return "The details are not an object"_string;
    Details details;
    Optional<String> error;
    value.as_object().for_each_member([&](String const& key, JsonValue const& member) {
        if (error.has_value() || member.is_null())
            return;
        if (!key.is_one_of("name"sv, "color"sv, "icon"sv)) {
            error = MUST(String::formatted("Unexpected property \"{}\"", key));
            return;
        }
        if (!member.is_string()) {
            error = MUST(String::formatted("{} is not a string", key));
            return;
        }
        auto const& string = member.as_string();
        if (key == "name"sv) {
            details.name = string;
        } else if (key == "color"sv) {
            details.color = container_color_from_string(string);
            if (!details.color.has_value())
                error = MUST(String::formatted("Invalid color name {} for container", string));
        } else {
            details.icon = container_icon_from_string(string);
            if (!details.icon.has_value())
                error = MUST(String::formatted("Invalid icon {} for container", string));
        }
    });
    if (error.has_value())
        return error.release_value();
    return details;
}

static String message_of(Error const& error)
{
    return MUST(String::formatted("{}", error));
}

static ErrorOr<JsonValue, String> create(JsonValue const& argument)
{
    auto details = TRY(read_details(argument));
    if (!details.name.has_value() || !details.color.has_value() || !details.icon.has_value())
        return "A container needs a name, a color and an icon"_string;
    auto container = Application::create_container(details.name.release_value(), *details.color, *details.icon, false);
    if (container.is_error())
        return message_of(container.error());
    return JsonValue { identity_json(container.value()) };
}

static ErrorOr<JsonValue, String> update(JsonValue const& store_id, JsonValue const& argument)
{
    auto container = TRY(container_with_store_id(store_id));
    auto details = TRY(read_details(argument));
    container.name = details.name.value_or(container.name);
    container.color = details.color.value_or(container.color);
    container.icon = details.icon.value_or(container.icon);
    if (auto result = Application::update_container(container); result.is_error())
        return message_of(result.error());
    return JsonValue { identity_json(container) };
}

static ErrorOr<JsonValue, String> query(JsonValue const& details)
{
    if (!details.is_object())
        return "The details are not an object"_string;
    auto name = details.as_object().get("name"sv);
    if (name.has_value() && !name->is_null() && !name->is_string())
        return "name is not a string"_string;
    JsonArray identities;
    for (auto const& container : Application::containers()) {
        if (!name.has_value() || name->is_null() || name->as_string() == container.name)
            identities.must_append(identity_json(container));
    }
    return JsonValue { move(identities) };
}

// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities/move
static ErrorOr<JsonValue, String> move_to(JsonValue const& store_ids, JsonValue const& position_value)
{
    Vector<ContainerId> moved;
    auto append = [&](JsonValue const& store_id) -> ErrorOr<void, String> {
        auto container = TRY(container_with_store_id(store_id));
        if (moved.contains_slow(container.id))
            return MUST(String::formatted("Duplicate contextual identity: {}", store_id.as_string()));
        moved.append(container.id);
        return {};
    };
    if (store_ids.is_array()) {
        for (auto const& store_id : store_ids.as_array().values())
            TRY(append(store_id));
    } else {
        TRY(append(store_ids));
    }
    auto position = position_value.get_integer<i64>();
    if (!position.has_value())
        return "The position is not an integer"_string;
    if (moved.is_empty())
        return JsonValue {};

    Vector<ContainerId> order;
    for (auto const& container : Application::containers()) {
        if (!moved.contains_slow(container.id))
            order.append(container.id);
    }
    if (*position < -1 || *position > static_cast<i64>(order.size()))
        return MUST(String::formatted("Moving to invalid position {}", *position));
    auto index = *position == -1 ? order.size() : static_cast<size_t>(*position);
    for (auto const& id : moved)
        order.insert(index++, id);

    // NB: Each container goes to its place in turn, after which the places before it do not change any more.
    for (size_t place = 0; place < order.size(); ++place) {
        auto containers = Application::containers();
        if (place < containers.size() && containers[place].id == order[place])
            continue;
        if (auto result = Application::move_container(order[place], place); result.is_error())
            return message_of(result.error());
    }
    return JsonValue {};
}

// What the site association functions are told, each of which takes some of these.
struct SiteDetails {
    Optional<String> site;
    // The site in its canonical form, or none if it is not valid.
    Optional<String> host;
    Optional<JsonValue> store_id;
    Optional<bool> includes_subdomains;
};

static ErrorOr<SiteDetails, String> read_site_details(JsonValue const& value, ReadonlySpan<StringView> known_properties)
{
    if (!value.is_object())
        return "The details are not an object"_string;
    SiteDetails details;
    Optional<String> error;
    value.as_object().for_each_member([&](String const& key, JsonValue const& member) {
        if (error.has_value() || member.is_null())
            return;
        if (!known_properties.contains_slow(key.bytes_as_string_view())) {
            error = MUST(String::formatted("Unexpected property \"{}\"", key));
        } else if (key == "includeSubdomains"sv) {
            if (member.is_bool())
                details.includes_subdomains = member.as_bool();
            else
                error = MUST(String::formatted("{} is not a boolean", key));
        } else if (!member.is_string()) {
            error = MUST(String::formatted("{} is not a string", key));
        } else if (key == "site"sv) {
            details.site = member.as_string();
            details.host = parse_site(*details.site);
        } else {
            details.store_id = member;
        }
    });
    if (error.has_value())
        return error.release_value();
    return details;
}

static ErrorOr<void, String> check_site(SiteDetails const& details)
{
    if (!details.site.has_value())
        return "The details have no site"_string;
    if (!details.host.has_value())
        return MUST(String::formatted("Invalid site: {}", *details.site));
    return {};
}

static JsonObject association_json(SiteAssociation const& association)
{
    JsonObject object;
    object.set("site"sv, association.host);
    object.set("cookieStoreId"sv, ExtensionCookieStores::id_of(association.container));
    object.set("includeSubdomains"sv, association.includes_subdomains);
    return object;
}

static ErrorOr<JsonValue, String> set_site_association(JsonValue const& argument)
{
    auto details = TRY(read_site_details(argument, Array { "site"sv, "cookieStoreId"sv, "includeSubdomains"sv }));
    if (!details.store_id.has_value())
        return "The details have no cookieStoreId"_string;
    auto container = TRY(container_with_store_id(*details.store_id));
    TRY(check_site(details));
    if (details.includes_subdomains == true && !site_can_include_subdomains(*details.host))
        return MUST(String::formatted("Site cannot include subdomains: {}", *details.site));
    if (auto result = Application::set_site_association(*details.host, container.id, details.includes_subdomains); result.is_error())
        return message_of(result.error());
    return JsonValue {};
}

static ErrorOr<JsonValue, String> remove_site_association(JsonValue const& argument)
{
    auto details = TRY(read_site_details(argument, Array { "site"sv }));
    TRY(check_site(details));
    if (auto result = Application::remove_site_association(*details.host); result.is_error())
        return message_of(result.error());
    return JsonValue {};
}

static ErrorOr<JsonValue, String> get_site_association(JsonValue const& argument)
{
    auto details = TRY(read_site_details(argument, Array { "site"sv }));
    TRY(check_site(details));
    auto association = site_association_for_host(Application::site_assignments(), *details.host);
    if (!association.has_value())
        return JsonValue {};
    return JsonValue { association_json(*association) };
}

static ErrorOr<JsonValue, String> query_site_associations(JsonValue const& argument)
{
    auto details = TRY(read_site_details(argument, Array { "site"sv, "cookieStoreId"sv }));
    Optional<ContainerId> container;
    if (details.store_id.has_value())
        container = TRY(container_with_store_id(*details.store_id)).id;
    if (details.site.has_value())
        TRY(check_site(details));

    JsonArray associations;
    for (auto const& association : site_associations_of(Application::site_assignments())) {
        if ((!container.has_value() || *container == association.container) && (!details.host.has_value() || *details.host == association.host))
            associations.must_append(association_json(association));
    }
    return JsonValue { move(associations) };
}

static JsonValue supported_colors()
{
    JsonArray colors;
#define __ENUMERATE_CONTAINER_VALUE(name, string)                    \
    {                                                                \
        JsonObject object;                                           \
        object.set("color"sv, string##sv);                           \
        object.set("colorCode"sv, color_code(ContainerColor::name)); \
        colors.must_append(move(object));                            \
    }
    ENUMERATE_CONTAINER_COLORS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    return colors;
}

static JsonValue supported_icons()
{
    JsonArray icons;
#define __ENUMERATE_CONTAINER_VALUE(name, string)                                        \
    {                                                                                    \
        JsonObject object;                                                               \
        object.set("icon"sv, string##sv);                                                \
        object.set("iconUrl"sv, icon_url(ContainerIcon::name, ContainerColor::Toolbar)); \
        icons.must_append(move(object));                                                 \
    }
    ENUMERATE_CONTAINER_ICONS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    return icons;
}

static ErrorOr<JsonValue, String> run(StringView function_name, JsonArray const& arguments)
{
    if (function_name == "getSupportedColors"sv && arguments.is_empty())
        return supported_colors();
    if (function_name == "getSupportedIcons"sv && arguments.is_empty())
        return supported_icons();
    if (function_name == "get"sv && arguments.size() == 1)
        return JsonValue { identity_json(TRY(container_with_store_id(arguments.at(0)))) };
    if (function_name == "query"sv && arguments.size() == 1)
        return query(arguments.at(0));
    if (function_name == "create"sv && arguments.size() == 1)
        return create(arguments.at(0));
    if (function_name == "update"sv && arguments.size() == 2)
        return update(arguments.at(0), arguments.at(1));
    if (function_name == "move"sv && arguments.size() == 2)
        return move_to(arguments.at(0), arguments.at(1));
    if (function_name == "setSiteAssociation"sv && arguments.size() == 1)
        return set_site_association(arguments.at(0));
    if (function_name == "removeSiteAssociation"sv && arguments.size() == 1)
        return remove_site_association(arguments.at(0));
    if (function_name == "getSiteAssociation"sv && arguments.size() == 1)
        return get_site_association(arguments.at(0));
    if (function_name == "querySiteAssociations"sv && arguments.size() == 1)
        return query_site_associations(arguments.at(0));
    return "Wrong number of arguments"_string;
}

// NB: Removing a container answers from one of two callbacks, which share the reply.
struct Answer : RefCounted<Answer> {
    explicit Answer(ExtensionAPIReply reply)
        : reply(move(reply))
    {
    }
    ExtensionAPIReply reply;
};

void handle_request(Extension const& extension, ExtensionAPIReply reply, StringView function_name, StringView arguments_json)
{
    auto respond = [answer = adopt_ref(*new Answer(move(reply)))](ErrorOr<JsonValue, String> result) {
        if (result.is_error())
            answer->reply(result.release_error(), {});
        else
            answer->reply({}, result.value().serialized());
    };
    if (!extension.has_api_permission("contextualIdentities"sv)) {
        respond("The extension does not have the contextualIdentities permission"_string);
        return;
    }
    auto arguments = JsonValue::from_string(arguments_json);
    if (arguments.is_error() || !arguments.value().is_array()) {
        respond("The arguments are not a list"_string);
        return;
    }

    // https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities/remove
    // NB: The tabs of the container close first, as when the user removes it, which the call waits for.
    if (function_name == "remove"sv && arguments.value().as_array().size() == 1) {
        auto container = container_with_store_id(arguments.value().as_array().at(0));
        if (container.is_error()) {
            respond(container.release_error());
            return;
        }
        // NB: A containers file that cannot be changed would let the container stay, so its tabs stay open too.
        if (Application::containers_are_read_only()) {
            respond("Containers are read-only until the containers file is fixed"_string);
            return;
        }
        auto& application = Application::the();
        application.remove_container(container.value().id, application.close_views_in_ui(false))
            ->when_resolved([respond, identity = identity_json(container.value())](RemoveContainerResult) { respond(JsonValue { identity }); })
            .when_rejected([respond](Error& error) { respond(message_of(error)); });
        return;
    }
    respond(run(function_name, arguments.value().as_array()));
}

static void fire(StringView event_name, JsonObject change)
{
    JsonArray arguments;
    arguments.must_append(move(change));
    auto arguments_json = arguments.serialized();
    auto name = MUST(String::from_utf8(event_name));
    for (auto const& extension : Application::extension_registry().extensions()) {
        if (!extension->is_loaded() || !extension->has_api_permission("contextualIdentities"sv))
            continue;
        // NB: Private windows have no containers, so the pages in them hear of none (V10).
        WebContentPage::for_each_extension_document(*extension, [&](WebContentPage& page, Web::HTML::CrossProcessId document_id) {
            if (page.client().is_private() == IsPrivate::No)
                page.async_deliver_extension_event(document_id, {}, 0, name, arguments_json); }, WebContentPage::IncludeDocumentsToCommit::Yes);
    }
}

static void fire(StringView event_name, Container const& container)
{
    JsonObject change;
    change.set("contextualIdentity"sv, identity_json(container));
    fire(event_name, move(change));
}

static void site_associations_changed(ReadonlySpan<SiteAssociation> before, ReadonlySpan<SiteAssociation> after);

void containers_changed(ReadonlySpan<Container> before, ReadonlySpan<Container> after, ReadonlySpan<SiteAssociation> associations_before, ReadonlySpan<SiteAssociation> associations_after)
{
    auto find = [](ReadonlySpan<Container> containers, ContainerId const& id) -> Container const* {
        for (auto const& container : containers) {
            if (container.id == id)
                return &container;
        }
        return nullptr;
    };
    for (auto const& container : after) {
        auto const* old = find(before, container.id);
        if (!old)
            fire("contextualIdentities.onCreated"sv, container);
        else if (old->name != container.name || old->color != container.color || old->icon != container.icon)
            fire("contextualIdentities.onUpdated"sv, container);
    }
    // NB: An extension knows a container for as long as it hears of sites that open in it.
    site_associations_changed(associations_before, associations_after);
    for (auto const& container : before) {
        if (!find(after, container.id))
            fire("contextualIdentities.onRemoved"sv, container);
    }
}

// Fires contextualIdentities.onSiteAssociationChanged once for each host whose associations are not the same.
void site_associations_changed(ReadonlySpan<SiteAssociation> before, ReadonlySpan<SiteAssociation> after)
{
    auto of_host = [](ReadonlySpan<SiteAssociation> associations, String const& host) {
        Vector<SiteAssociation> found;
        for (auto const& association : associations) {
            if (association.host == host)
                found.append(association);
        }
        return found;
    };
    HashTable<String> compared_hosts;
    for (auto associations : { before, after }) {
        for (auto const& [host, container, includes_subdomains] : associations) {
            if (compared_hosts.set(host) != HashSetResult::InsertedNewEntry)
                continue;
            auto current = of_host(after, host);
            if (current == of_host(before, host))
                continue;
            JsonObject change;
            if (current.is_empty())
                change.set("site"sv, host);
            else
                change = association_json(current.first());
            fire("contextualIdentities.onSiteAssociationChanged"sv, move(change));
        }
    }
}

}
