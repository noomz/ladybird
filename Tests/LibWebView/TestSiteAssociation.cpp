/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/SiteAssociation.h>

using WebView::ContainerId;
using WebView::SiteAssignment;
using WebView::SiteAssociation;

static ContainerId const work = *ContainerId::from_string("0f8fad5b-d9cb-469f-a165-70867728950e"sv);
static ContainerId const bank = *ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv);

static SiteAssociation association(StringView host, ContainerId const& container, bool includes_subdomains)
{
    return { MUST(String::from_utf8(host)), container, includes_subdomains };
}

TEST_CASE(v35_site_is_a_host_and_nothing_else)
{
    EXPECT_EQ(WebView::parse_site("example.com"sv), "example.com"sv);
    EXPECT_EQ(WebView::parse_site("WWW.Example.COM"sv), "www.example.com"sv);
    EXPECT_EQ(WebView::parse_site("bücher.example"sv), "xn--bcher-kva.example"sv);
    EXPECT_EQ(WebView::parse_site("127.0.0.1"sv), "127.0.0.1"sv);
    for (auto site : { ""sv, "x:8080"sv, "x:"sv, "*.x"sv, "*"sv, "x/path"sv, "u@x"sv, "[::1]"sv, "::1"sv, "https://x"sv, "x?q"sv, "x#f"sv, "a b"sv, "%2A.x"sv })
        EXPECT(!WebView::parse_site(site).has_value());

    // NB: This is a short form of an address.
    EXPECT_EQ(WebView::parse_site("1.2"sv), "1.0.0.2"sv);

    // NB: DNS has no longer names, and to look for the public suffix of one with many labels takes long.
    auto longest = MUST(String::formatted("a{}", MUST(String::repeated(".a"_string, 126))));
    EXPECT_EQ(longest.byte_count(), 253u);
    EXPECT(WebView::parse_site(longest).has_value());
    EXPECT(WebView::parse_site(MUST(String::formatted("{}.", longest))).has_value());
    EXPECT(!WebView::parse_site(MUST(String::formatted("a{}", longest))).has_value());
    EXPECT(!WebView::parse_site(MUST(String::formatted("{}..", longest))).has_value());
    EXPECT(!WebView::parse_site(MUST(String::formatted("com{}", MUST(String::repeated("."_string, 60000))))).has_value());
}

TEST_CASE(v35_ip_address_and_public_suffix_have_no_subdomains)
{
    for (auto host : { "example.com"sv, "a.example.co.uk"sv, "someone.github.io"sv })
        EXPECT(WebView::site_can_include_subdomains(host));
    for (auto host : { "com"sv, "co.uk"sv, "github.io"sv, "localhost"sv, "127.0.0.1"sv, "[::1]"sv })
        EXPECT(!WebView::site_can_include_subdomains(host));
}

TEST_CASE(v35_associations_merge_the_rules_of_a_host)
{
    Vector<SiteAssignment> assignments {
        { "exact.example"_string, work, false },
        { "*.wildcard.example"_string, work, true },
        { "both.example"_string, work, true },
        { "*.both.example"_string, work, false },
        { "*.split.example"_string, bank, true },
        { "split.example"_string, work, true },
    };
    Vector<SiteAssociation> expected {
        association("exact.example"sv, work, false),
        association("wildcard.example"sv, work, true),
        association("both.example"sv, work, true),
        // NB: The association of the exact host is first, whichever rule was made first.
        association("split.example"sv, work, false),
        association("split.example"sv, bank, true),
    };
    EXPECT(WebView::site_associations_of(assignments) == expected);
}

TEST_CASE(v35_path_port_ipv6_and_dead_rules_are_no_associations)
{
    Vector<SiteAssignment> assignments {
        { "path.example"_string, work, true, "/team"_string },
        { "*.path.example"_string, work, true, "/team"_string },
        { "port.example:8080"_string, work, true },
        { "*.port.example:8080"_string, work, true },
        { "[::1]"_string, work, true },
        { "[::1]:8080"_string, work, true },
        // NB: This matches nothing (V12).
        { "*.github.io"_string, work, true },
    };
    EXPECT(WebView::site_associations_of(assignments).is_empty());
    for (auto host : { "path.example"sv, "a.path.example"sv, "port.example"sv, "a.github.io"sv })
        EXPECT(!WebView::site_association_for_host(assignments, host).has_value());
}

TEST_CASE(v35_host_follows_the_rule_that_a_load_follows)
{
    Vector<SiteAssignment> assignments {
        { "*.example.com"_string, work, false },
        { "example.com"_string, work, true },
        { "shop.example.com"_string, bank, false },
        // NB: A path rule must not hide the rule of the host behind it.
        { "docs.example.com"_string, bank, true, "/"_string },
        { "*.docs.example.com"_string, bank, true, "/team"_string },
        { "*.split.example"_string, bank, true },
        { "split.example"_string, work, true },
    };
    EXPECT(WebView::site_association_for_host(assignments, "example.com"sv) == association("example.com"sv, work, true));
    EXPECT(WebView::site_association_for_host(assignments, "a.b.example.com"sv) == association("example.com"sv, work, true));
    EXPECT(WebView::site_association_for_host(assignments, "docs.example.com"sv) == association("example.com"sv, work, true));
    EXPECT(WebView::site_association_for_host(assignments, "shop.example.com"sv) == association("shop.example.com"sv, bank, false));
    EXPECT(WebView::site_association_for_host(assignments, "a.shop.example.com"sv) == association("example.com"sv, work, true));
    EXPECT(WebView::site_association_for_host(assignments, "split.example"sv) == association("split.example"sv, work, false));
    EXPECT(WebView::site_association_for_host(assignments, "a.split.example"sv) == association("split.example"sv, bank, true));
    EXPECT(!WebView::site_association_for_host(assignments, "com"sv).has_value());
}
