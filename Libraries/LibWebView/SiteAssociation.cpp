/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/SiteAssociation.h>

namespace WebView {

static constexpr auto wildcard_prefix = "*."sv;

// https://www.rfc-editor.org/rfc/rfc1035#section-2.3.4
// NB: The longest name in the form that is sent, which has 255 bytes, is written with 253 characters.
static constexpr size_t maximum_host_length = 253;

static StringView host_of(SiteAssignment const& assignment)
{
    auto host_key = assignment.host_key.bytes_as_string_view();
    return is_wildcard_host_key(host_key) ? host_key.substring_view(wildcard_prefix.length()) : host_key;
}

static String wildcard_of(StringView host)
{
    return MUST(String::formatted("{}{}", wildcard_prefix, host));
}

// Whether an association can stand for the assignment, which it cannot for one with a path, a port or an IPv6 address.
// NB: A stored wildcard whose domain became a public suffix matches nothing, so no site is associated by it.
static bool fits_an_association(SiteAssignment const& assignment)
{
    return !assignment.path.has_value() && !assignment.host_key.contains(':') && !is_wildcard_of_public_suffix(assignment.host_key);
}

Optional<String> parse_site(StringView input)
{
    // NB: A host key may have a port, a wildcard, or an IPv6 address in brackets, none of which a site has.
    if (input.contains(':') || input.contains('*') || input.contains('['))
        return {};
    auto host = parse_host_key(input);
    // NB: Only one dot at the end is not part of the name, as it stands for the root.
    if (host.has_value() && host->byte_count() - (host->ends_with('.') ? 1 : 0) > maximum_host_length)
        return {};
    return host;
}

bool site_can_include_subdomains(StringView host)
{
    auto wildcard = parse_host_key(wildcard_of(host));
    return wildcard.has_value() && !is_wildcard_of_public_suffix(*wildcard);
}

Vector<SiteAssociation> site_associations_of(ReadonlySpan<SiteAssignment> assignments)
{
    Vector<SiteAssociation> associations;
    for (auto const& assignment : assignments) {
        if (!fits_an_association(assignment))
            continue;

        auto host = host_of(assignment);
        auto is_wildcard = is_wildcard_host_key(assignment.host_key);
        SiteAssociation association { .host = MUST(String::from_utf8(host)), .container = assignment.container, .includes_subdomains = is_wildcard };

        // NB: A host has at most two of these assignments, the exact one and the wildcard.
        auto index = associations.find_first_index_if([&](auto const& existing) { return existing.host == host; });
        if (!index.has_value())
            associations.append(move(association));
        else if (associations[*index].container == association.container)
            associations[*index].includes_subdomains = true;
        else
            associations.insert(is_wildcard ? *index + 1 : *index, move(association));
    }
    return associations;
}

Optional<SiteAssociation> site_association_for_host(ReadonlySpan<SiteAssignment> assignments, StringView host)
{
    auto url = URL::Parser::basic_parse(MUST(String::formatted("https://{}/", host)));
    if (!url.has_value())
        return {};

    // NB: These are left out before matching, so that they do not hide an assignment that an association stands for.
    Vector<SiteAssignment> candidates;
    for (auto const& assignment : assignments) {
        if (fits_an_association(assignment))
            candidates.append(assignment);
    }
    auto assignment = assignment_for_url(candidates, *url);
    if (!assignment.has_value())
        return {};
    for (auto const& association : site_associations_of(candidates)) {
        if (association.host == host_of(*assignment) && association.container == assignment->container)
            return association;
    }
    VERIFY_NOT_REACHED();
}

bool is_assignment_of_site(SiteAssignment const& assignment, StringView host)
{
    return fits_an_association(assignment) && host_of(assignment) == host;
}

void apply_site_association(Vector<SiteAssignment>& assignments, String const& host, ContainerId const& container, Optional<bool> includes_subdomains)
{
    auto wildcard = wildcard_of(host);
    auto find = [&](String const& host_key) {
        return assignments.first_matching([&](auto& assignment) { return assignment.host_key == host_key && !assignment.path.has_value(); });
    };

    auto exact_assignment = find(host);
    auto wildcard_assignment = find(wildcard);
    auto has_wildcard = wildcard_assignment.has_value() && !is_wildcard_of_public_suffix(wildcard);
    auto has_both = has_wildcard && exact_assignment.has_value();
    auto is_split = has_both && exact_assignment->container != wildcard_assignment->container;

    // NB: The exact assignment may hold that the user chose not to be asked for that host, so it stays too.
    if (has_both && !is_split && exact_assignment->container == container && includes_subdomains != false)
        return;

    auto uses_wildcard = includes_subdomains.value_or(has_wildcard && !is_split);
    auto const& host_key = uses_wildcard ? wildcard : host;
    if (auto assignment = find(host_key); !assignment.has_value()) {
        assignments.append({ .host_key = host_key, .container = container, .never_ask = true });
    } else if (assignment->container != container) {
        assignment->container = container;
        assignment->never_ask = true;
    }

    if (is_split && !includes_subdomains.has_value())
        return;
    assignments.remove_all_matching([&](auto const& assignment) { return is_assignment_of_site(assignment, host) && assignment.host_key != host_key; });
}

}
