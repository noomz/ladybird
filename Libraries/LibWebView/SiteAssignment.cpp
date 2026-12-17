/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/CharacterTypes.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/SiteAssignment.h>

namespace WebView {

static String host_key_from_parts(URL::Host const& host, Optional<u16> port)
{
    if (!port.has_value())
        return host.serialize();
    return MUST(String::formatted("{}:{}", host.serialize(), *port));
}

static bool is_assignable_host(URL::Host const& host)
{
    // NB: http and https URLs always have a domain or an IP address, never an opaque or empty host.
    return !host.is_empty_host() && !host.has<URL::OpaqueHost>();
}

Optional<String> host_key_for_url(URL::URL const& url)
{
    // NB: Sites are only assigned by http and https URLs.
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return {};

    // NB: The URL parser has already lowercased the host, converted it to ASCII, and dropped a default port.
    auto host = url.host();
    if (!host.has_value() || !is_assignable_host(*host))
        return {};

    return host_key_from_parts(*host, url.port());
}

Optional<String> parse_host_key(StringView input)
{
    auto host_input = input;
    Optional<u16> port;

    // NB: The colons of an IPv6 address are inside its brackets, so only a colon after them starts a port.
    auto port_separator = input.find_last(':');
    auto closing_bracket = input.find_last(']');
    if (port_separator.has_value() && (!closing_bracket.has_value() || *port_separator > *closing_bracket)) {
        auto port_input = input.substring_view(*port_separator + 1);
        if (port_input.is_empty() || !all_of(port_input, is_ascii_digit))
            return {};
        port = port_input.to_number<u16>();
        if (!port.has_value())
            return {};
        host_input = input.substring_view(0, *port_separator);
    }

    if (host_input.is_empty())
        return {};

    auto host = URL::Parser::parse_host(host_input);
    if (!host.has_value() || !is_assignable_host(*host))
        return {};

    return host_key_from_parts(*host, port);
}

ErrorOr<SiteAssignment> SiteAssignment::from_json(JsonObject const& object)
{
    auto host_key = object.get_string("host_key"sv);
    if (!host_key.has_value())
        return Error::from_string_literal("Site assignment has no host key");

    // NB: Matching is by exact host key, so a key that is not canonical would never match.
    if (parse_host_key(*host_key) != host_key)
        return Error::from_string_literal("Site assignment host key is not canonical");

    auto container_string = object.get_string("container"sv);
    if (!container_string.has_value())
        return Error::from_string_literal("Site assignment has no container");
    auto container = ContainerId::from_string(*container_string);
    if (!container.has_value())
        return Error::from_string_literal("Site assignment container is not a UUID");

    auto never_ask = object.get_bool("never_ask"sv);
    if (!never_ask.has_value())
        return Error::from_string_literal("Site assignment has no never ask flag");

    return SiteAssignment {
        .host_key = *host_key,
        .container = container.release_value(),
        .never_ask = *never_ask,
    };
}

JsonObject SiteAssignment::to_json() const
{
    JsonObject object;
    object.set("host_key"sv, host_key);
    object.set("container"sv, container.to_string());
    object.set("never_ask"sv, never_ask);
    return object;
}

}
