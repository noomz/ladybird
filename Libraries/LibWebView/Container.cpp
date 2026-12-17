/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Random.h>
#include <LibWebView/Container.h>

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

    return Container {
        .id = id.release_value(),
        .name = *name,
        .color = *color,
        .icon = *icon,
        .is_isolated = *is_isolated,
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
    return object;
}

}
