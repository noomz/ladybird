/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Format.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Traits.h>
#include <LibHTTP/Proxy.h>
#include <LibWebView/Forward.h>

namespace WebView {

// The ID of a container, a random version 4 UUID in lowercase. It is generated once, and stays the same across restarts.
class WEBVIEW_API ContainerId {
public:
    static ContainerId generate();

    // NB: Container data lives in a directory named by the ID, so only the canonical UUID form is accepted.
    static Optional<ContainerId> from_string(StringView);

    String const& to_string() const { return m_value; }

    bool operator==(ContainerId const&) const = default;

private:
    explicit ContainerId(String value)
        : m_value(move(value))
    {
    }

    String m_value;
};

#define ENUMERATE_CONTAINER_COLORS(X) \
    X(Blue, "blue")                   \
    X(Turquoise, "turquoise")         \
    X(Green, "green")                 \
    X(Yellow, "yellow")               \
    X(Orange, "orange")               \
    X(Red, "red")                     \
    X(Pink, "pink")                   \
    X(Purple, "purple")               \
    X(Toolbar, "toolbar")

#define ENUMERATE_CONTAINER_ICONS(X) \
    X(Fingerprint, "fingerprint")    \
    X(Briefcase, "briefcase")        \
    X(Dollar, "dollar")              \
    X(Cart, "cart")                  \
    X(Circle, "circle")              \
    X(Gift, "gift")                  \
    X(Vacation, "vacation")          \
    X(Food, "food")                  \
    X(Fruit, "fruit")                \
    X(Pet, "pet")                    \
    X(Tree, "tree")                  \
    X(Chill, "chill")                \
    X(Fence, "fence")

#define __ENUMERATE_CONTAINER_VALUE(name, string) name,

// The colors and icons of contextual identities: https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities/ContextualIdentity
enum class ContainerColor : u8 {
    ENUMERATE_CONTAINER_COLORS(__ENUMERATE_CONTAINER_VALUE)
};

enum class ContainerIcon : u8 {
    ENUMERATE_CONTAINER_ICONS(__ENUMERATE_CONTAINER_VALUE)
};

#undef __ENUMERATE_CONTAINER_VALUE

WEBVIEW_API StringView container_color_to_string(ContainerColor);
WEBVIEW_API Optional<ContainerColor> container_color_from_string(StringView);

WEBVIEW_API StringView container_icon_to_string(ContainerIcon);
WEBVIEW_API StringView container_icon_path(ContainerIcon);
WEBVIEW_API Optional<ContainerIcon> container_icon_from_string(StringView);

enum class ClearContainerDataResult : u8 {
    Cleared,
    // The profile may be in use by another browser, so the next browser that has it to itself clears the data.
    Deferred,
};

enum class RemoveContainerResult : u8 {
    Removed,
    // The profile may be in use by another browser, so the next browser that has it to itself deletes the data and the
    // container. The container is gone from the list until then.
    Deferred,
};

struct WEBVIEW_API Container {
    // NB: A member that is missing or of the wrong type, or a value that is not known, is an error, not a default.
    //     Only the proxy and the temporary flag may be missing.
    static ErrorOr<Container> from_json(JsonObject const&);
    JsonObject to_json() const;

    bool operator==(Container const&) const = default;

    ContainerId id;
    String name;
    ContainerColor color { ContainerColor::Blue };
    ContainerIcon icon { ContainerIcon::Fingerprint };
    bool is_isolated { false };
    // What the container connects through, or nothing to connect the way the browser as a whole does.
    Optional<HTTP::Proxy> proxy {};
    // Whether the container is removed, with its data, once nothing uses it (SPEC V34).
    bool is_temporary { false };
};

}

namespace AK {

template<>
struct Traits<WebView::ContainerId> : public DefaultTraits<WebView::ContainerId> {
    static unsigned hash(WebView::ContainerId const& id) { return id.to_string().hash(); }
};

template<>
struct Formatter<WebView::ContainerId> : Formatter<StringView> {
    ErrorOr<void> format(FormatBuilder& builder, WebView::ContainerId const& id)
    {
        return Formatter<StringView>::format(builder, id.to_string());
    }
};

}
