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

static constexpr auto wildcard_prefix = "*."sv;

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

    auto host_key = host_key_from_parts(*host, url.port());
    if (host_key.contains('*'))
        return {};
    return host_key;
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

    auto is_wildcard = host_input.starts_with(wildcard_prefix);
    if (is_wildcard)
        host_input = host_input.substring_view(wildcard_prefix.length());

    if (host_input.is_empty())
        return {};

    auto host = URL::Parser::parse_host(host_input);
    if (!host.has_value() || !is_assignable_host(*host))
        return {};

    // NB: The host parser accepts a "*" anywhere, and turns "%2A" into one.
    auto host_key = host_key_from_parts(*host, port);
    if (host_key.contains('*'))
        return {};
    if (!is_wildcard)
        return host_key;

    if (!host->is_domain() || host_key.starts_with_bytes("."sv))
        return {};
    return MUST(String::formatted("{}{}", wildcard_prefix, host_key));
}

bool is_wildcard_host_key(StringView host_key)
{
    return host_key.starts_with(wildcard_prefix);
}

bool is_wildcard_of_public_suffix(StringView host_key)
{
    if (!is_wildcard_host_key(host_key))
        return false;

    // NB: The base of a wildcard is a domain, so a colon can only start its port.
    auto base = host_key.substring_view(wildcard_prefix.length());
    if (auto port_separator = base.find(':'); port_separator.has_value())
        base = base.substring_view(0, *port_separator);

    auto host = URL::Parser::parse_host(base);
    return !host.has_value() || !host->registrable_domain().has_value();
}

ErrorOr<Optional<String>> parse_assignment_path(StringView input)
{
    // NB: A "*" would look like a wildcard, which paths do not have.
    if (!input.starts_with('/') || input.contains('?') || input.contains('#') || input.contains('*'))
        return Error::from_string_literal("Site assignment path is not valid");

    // NB: Matching compares with the paths of URLs, so the URL parser resolves dots and encodes characters here as well.
    auto url = URL::Parser::basic_parse(MUST(String::formatted("https://host{}", input)));
    if (!url.has_value())
        return Error::from_string_literal("Site assignment path is not valid");

    auto path = url->serialize_path().trim("/"sv, TrimMode::Right);
    if (path.is_empty())
        return Optional<String> {};
    return MUST(String::from_utf8(path));
}

static bool host_key_covers(StringView rule, StringView host_key)
{
    if (!is_wildcard_host_key(rule))
        return rule == host_key;

    // NB: Both keys end with their port, if any, so this compares the ports as well. Keeping the dot of the wildcard
    //     matches whole labels only.
    if (host_key != rule.substring_view(wildcard_prefix.length()) && !host_key.ends_with(rule.substring_view(1)))
        return false;
    return !is_wildcard_of_public_suffix(rule);
}

static bool path_covers(StringView rule, StringView path)
{
    return path.starts_with(rule) && (path.length() == rule.length() || path[rule.length()] == '/');
}

// NB: Both assignments cover the same URL, so equally long host keys are the same one.
static bool is_more_specific(SiteAssignment const& a, SiteAssignment const& b)
{
    auto a_is_exact = !is_wildcard_host_key(a.host_key);
    if (a_is_exact == is_wildcard_host_key(b.host_key))
        return a_is_exact;

    auto a_host_length = a.host_key.bytes().size();
    auto b_host_length = b.host_key.bytes().size();
    if (a_host_length != b_host_length)
        return a_host_length > b_host_length;

    auto path_length = [](auto const& assignment) { return assignment.path.has_value() ? assignment.path->bytes().size() : 0; };
    return path_length(a) > path_length(b);
}

Optional<SiteAssignment> assignment_for_url(ReadonlySpan<SiteAssignment> assignments, URL::URL const& url)
{
    auto host_key = host_key_for_url(url);
    if (!host_key.has_value())
        return {};
    auto path = url.serialize_path();

    SiteAssignment const* most_specific = nullptr;
    for (auto const& assignment : assignments) {
        if (assignment.path.has_value() && !path_covers(*assignment.path, path))
            continue;
        if (!host_key_covers(assignment.host_key, *host_key))
            continue;
        if (!most_specific || is_more_specific(assignment, *most_specific))
            most_specific = &assignment;
    }

    if (!most_specific)
        return {};
    return *most_specific;
}

bool path_assignment_keeps_url(ReadonlySpan<SiteAssignment> assignments, ContainerId const& container, URL::URL const& url)
{
    auto host_key = host_key_for_url(url);
    if (!host_key.has_value())
        return false;
    auto path = url.serialize_path();

    bool container_has_path = false;
    for (auto const& assignment : assignments) {
        if (!assignment.path.has_value() || !host_key_covers(assignment.host_key, *host_key))
            continue;
        if (path_covers(*assignment.path, path))
            return false;
        container_has_path |= assignment.container == container;
    }
    return container_has_path;
}

ErrorOr<SiteAssignment> SiteAssignment::from_json(JsonObject const& object)
{
    auto host_key = object.get_string("host_key"sv);
    if (!host_key.has_value())
        return Error::from_string_literal("Site assignment has no host key");

    // NB: Matching compares canonical host keys, so a key that is not canonical would never match.
    if (parse_host_key(*host_key) != host_key)
        return Error::from_string_literal("Site assignment host key is not canonical");

    // NB: Files written before paths could be assigned have none.
    Optional<String> path;
    if (object.has("path"sv)) {
        path = object.get_string("path"sv).copy();
        if (!path.has_value() || TRY(parse_assignment_path(*path)) != path)
            return Error::from_string_literal("Site assignment path is not canonical");
    }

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
        .path = move(path),
    };
}

String SiteAssignment::site() const
{
    if (!path.has_value())
        return host_key;
    return MUST(String::formatted("{}{}", host_key, *path));
}

JsonObject SiteAssignment::to_json() const
{
    JsonObject object;
    object.set("host_key"sv, host_key);
    if (path.has_value())
        object.set("path"sv, *path);
    object.set("container"sv, container.to_string());
    object.set("never_ask"sv, never_ask);
    return object;
}

}
