/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Random.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerProxy.h>

namespace WebView {

ContainerId ContainerId::generate()
{
    return ContainerId { generate_random_uuid() };
}

Optional<ContainerId> ContainerId::from_string(StringView value)
{
    // NB: This is the form that generate_random_uuid() writes: 8-4-4-4-12 lowercase hexadecimal digits.
    if (value.length() != 36)
        return {};

    for (size_t i = 0; i < value.length(); ++i) {
        auto character = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (character != '-')
                return {};
        } else if (!is_ascii_digit(character) && !(character >= 'a' && character <= 'f')) {
            return {};
        }
    }

    return ContainerId { MUST(String::from_utf8(value)) };
}

StringView container_color_to_string(ContainerColor color)
{
    switch (color) {
#define __ENUMERATE_CONTAINER_VALUE(name, string) \
    case ContainerColor::name:                    \
        return string##sv;
        ENUMERATE_CONTAINER_COLORS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    }
    VERIFY_NOT_REACHED();
}

Optional<ContainerColor> container_color_from_string(StringView value)
{
#define __ENUMERATE_CONTAINER_VALUE(name, string) \
    if (value == string##sv)                      \
        return ContainerColor::name;
    ENUMERATE_CONTAINER_COLORS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    return {};
}

// The same 16 px grid as the toolbar icons.
StringView container_icon_path(ContainerIcon icon)
{
    switch (icon) {
    case ContainerIcon::Fingerprint:
        return "M1.5 8a6 6 0 0 1 12 0v2M2.5 12q1-1 1-4a4 4 0 0 1 8 0q0 3 1 5M4.5 13.5q1-2 1-5.5a2 2 0 0 1 4 0q0 4 1 6M7.5 8q0 4-1 6.5"sv;
    case ContainerIcon::Briefcase:
        return "M2.5 4.5h11q1 0 1 1v7q0 1-1 1h-11q-1 0-1-1v-7q0-1 1-1zM5.5 4.5v-2h5v2M1.5 8.5h13M7.5 8.5v2h1v-2"sv;
    case ContainerIcon::Dollar:
        return "M7.5 1.5v13M11 4q-1.5-1-3.5-1c-5 0-5 4.5 0 5s5 5 0 5q-2 0-3.5-1"sv;
    case ContainerIcon::Cart:
        return "M1 2.5h2l2 8h7l2-6h-10M6.5 13a1 1 0 1 1-2 0a1 1 0 1 1 2 0M12.5 13a1 1 0 1 1-2 0a1 1 0 1 1 2 0"sv;
    case ContainerIcon::Circle:
        return "M14 8a6 6 0 1 1-12 0a6 6 0 1 1 12 0"sv;
    case ContainerIcon::Gift:
        return "M1.5 5.5h12v3h-12zM2.5 8.5v5h10v-5M7.5 5.5v8M7.5 5.5c-7 0-3-8 0 0c7 0 3-8 0 0"sv;
    case ContainerIcon::Vacation:
        return "M1.5 8a6.5 6.5 0 0 1 13 0zM5 8q0-4 3-6.5q3 2.5 3 6.5M8 8v5.5M2 13.5h12"sv;
    case ContainerIcon::Food:
        return "M2.5 1.5v4a2 2 0 0 0 4 0v-4M4.5 1.5v13M12.5 14.5v-13q-3 2-3 7h3"sv;
    case ContainerIcon::Fruit:
        return "M8 5c-8-3-6 7-3 9q1 .5 3 0q2 .5 3 0c3-2 5-12-3-9zM8 5q0-3-2-4M8 4q1-3 4-3q-1 3-4 3"sv;
    case ContainerIcon::Pet:
        return "M8 7c-2 0-7 7-3 7q3-1 6 0c4 0-1-7-3-7zM2.5 6v1M6 3v1M10 3v1M13.5 6v1"sv;
    case ContainerIcon::Tree:
        return "M7.5 1.5l-4 5h2l-3 5h10l-3-5h2zM7.5 11.5v3"sv;
    case ContainerIcon::Chill:
        return "M14 8a6 6 0 1 1-12 0a6 6 0 1 1 12 0M2.5 6.5h11M4.5 6.5v2h2v-2M9.5 6.5v2h2v-2M6.5 11q1.5 1 3 0"sv;
    case ContainerIcon::Fence:
        return "M1.5 13.5v-9l1.5-2 1.5 2v9zM6.5 13.5v-9l1.5-2 1.5 2v9zM11.5 13.5v-9l1.5-2 1.5 2v9zM4.5 6.5h2M9.5 6.5h2M4.5 10.5h2M9.5 10.5h2"sv;
    }
    VERIFY_NOT_REACHED();
}

StringView container_icon_to_string(ContainerIcon icon)
{
    switch (icon) {
#define __ENUMERATE_CONTAINER_VALUE(name, string) \
    case ContainerIcon::name:                     \
        return string##sv;
        ENUMERATE_CONTAINER_ICONS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    }
    VERIFY_NOT_REACHED();
}

Optional<ContainerIcon> container_icon_from_string(StringView value)
{
#define __ENUMERATE_CONTAINER_VALUE(name, string) \
    if (value == string##sv)                      \
        return ContainerIcon::name;
    ENUMERATE_CONTAINER_ICONS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
    return {};
}

ErrorOr<Container> Container::from_json(JsonObject const& object)
{
    auto id_string = object.get_string("id"sv);
    if (!id_string.has_value())
        return Error::from_string_literal("Container has no ID");
    auto id = ContainerId::from_string(*id_string);
    if (!id.has_value())
        return Error::from_string_literal("Container ID is not a UUID");

    auto name = object.get_string("name"sv);
    if (!name.has_value() || name->is_empty())
        return Error::from_string_literal("Container has no name");

    auto color_string = object.get_string("color"sv);
    if (!color_string.has_value())
        return Error::from_string_literal("Container has no color");
    auto color = container_color_from_string(*color_string);
    if (!color.has_value())
        return Error::from_string_literal("Container color is not known");

    auto icon_string = object.get_string("icon"sv);
    if (!icon_string.has_value())
        return Error::from_string_literal("Container has no icon");
    auto icon = container_icon_from_string(*icon_string);
    if (!icon.has_value())
        return Error::from_string_literal("Container icon is not known");

    auto is_isolated = object.get_bool("is_isolated"sv);
    if (!is_isolated.has_value())
        return Error::from_string_literal("Container has no isolation flag");

    // NB: Files written before containers had proxies have none. A proxy that cannot be used is an error, so that the
    //     container never connects without the proxy it was given.
    Optional<HTTP::Proxy> proxy;
    if (object.has("proxy"sv)) {
        auto proxy_string = object.get_string("proxy"sv);
        if (!proxy_string.has_value())
            return Error::from_string_literal("Container proxy is not a string");
        proxy = TRY(parse_container_proxy(*proxy_string));
    }

    // NB: Files written before containers could be temporary have no such flag.
    auto is_temporary = false;
    if (object.has("is_temporary"sv)) {
        auto temporary_flag = object.get_bool("is_temporary"sv);
        if (!temporary_flag.has_value())
            return Error::from_string_literal("Container temporary flag is not a boolean");
        is_temporary = *temporary_flag;
    }

    return Container {
        .id = id.release_value(),
        .name = *name,
        .color = *color,
        .icon = *icon,
        .is_isolated = *is_isolated,
        .proxy = move(proxy),
        .is_temporary = is_temporary,
    };
}

JsonObject Container::to_json() const
{
    JsonObject object;
    object.set("id"sv, id.to_string());
    object.set("name"sv, name);
    object.set("color"sv, container_color_to_string(color));
    object.set("icon"sv, container_icon_to_string(icon));
    object.set("is_isolated"sv, is_isolated);
    if (proxy.has_value())
        object.set("proxy"sv, serialize_container_proxy(*proxy));
    if (is_temporary)
        object.set("is_temporary"sv, true);
    return object;
}

}
