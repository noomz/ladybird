/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWebView/ContainerIPC.h>

namespace IPC {

template<>
ErrorOr<void> encode(Encoder& encoder, WebView::ContainerColor const& color)
{
    return encoder.encode(WebView::container_color_to_string(color));
}

template<>
ErrorOr<WebView::ContainerColor> decode(Decoder& decoder)
{
    auto value = TRY(decoder.decode<String>());
    if (auto color = WebView::container_color_from_string(value); color.has_value())
        return *color;
    return Error::from_string_literal("Unknown container color");
}

template<>
ErrorOr<void> encode(Encoder& encoder, WebView::ContainerIcon const& icon)
{
    return encoder.encode(WebView::container_icon_to_string(icon));
}

template<>
ErrorOr<WebView::ContainerIcon> decode(Decoder& decoder)
{
    auto value = TRY(decoder.decode<String>());
    if (auto icon = WebView::container_icon_from_string(value); icon.has_value())
        return *icon;
    return Error::from_string_literal("Unknown container icon");
}

static ErrorOr<JsonObject> decode_json_object(Decoder& decoder)
{
    auto value = TRY(JsonValue::from_string(TRY(decoder.decode<String>())));
    if (!value.is_object())
        return Error::from_string_literal("Expected a JSON object");
    return move(value.as_object());
}

template<>
ErrorOr<void> encode(Encoder& encoder, WebView::Container const& container)
{
    return encoder.encode(container.to_json().serialized());
}

template<>
ErrorOr<WebView::Container> decode(Decoder& decoder)
{
    return WebView::Container::from_json(TRY(decode_json_object(decoder)));
}

template<>
ErrorOr<void> encode(Encoder& encoder, WebView::SiteAssignment const& assignment)
{
    return encoder.encode(assignment.to_json().serialized());
}

template<>
ErrorOr<WebView::SiteAssignment> decode(Decoder& decoder)
{
    return WebView::SiteAssignment::from_json(TRY(decode_json_object(decoder)));
}

}
