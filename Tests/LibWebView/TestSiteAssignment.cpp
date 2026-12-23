/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/SiteAssignment.h>

using WebView::host_key_for_url;
using WebView::parse_host_key;
using WebView::SiteAssignment;

static Optional<String> key_for(StringView url)
{
    auto parsed = URL::Parser::basic_parse(url);
    VERIFY(parsed.has_value());
    return host_key_for_url(*parsed);
}

TEST_CASE(v12_host_key_is_lowercase_without_path)
{
    EXPECT_EQ(key_for("HTTPS://Example.COM/Some/Path?q=1#top"sv), "example.com"sv);
    EXPECT_EQ(key_for("https://user:secret@example.com/"sv), "example.com"sv);
}

TEST_CASE(v12_host_key_drops_only_the_default_port_of_the_scheme)
{
    EXPECT_EQ(key_for("https://example.com:443/"sv), "example.com"sv);
    EXPECT_EQ(key_for("http://example.com:80/"sv), "example.com"sv);
    EXPECT_EQ(key_for("http://example.com:443/"sv), "example.com:443"sv);
    EXPECT_EQ(key_for("https://example.com:80/"sv), "example.com:80"sv);
    EXPECT_EQ(key_for("https://example.com:8443/"sv), "example.com:8443"sv);
}

TEST_CASE(v12_host_key_uses_ascii_and_canonical_addresses)
{
    EXPECT_EQ(key_for("https://Bücher.example/"sv), "xn--bcher-kva.example"sv);
    EXPECT_EQ(key_for("http://0x7f.1/"sv), "127.0.0.1"sv);
    EXPECT_EQ(key_for("http://[0:0:0:0:0:0:0:1]:8080/"sv), "[::1]:8080"sv);
    EXPECT_EQ(key_for("https://[2001:DB8::1]/"sv), "[2001:db8::1]"sv);
}

TEST_CASE(v12_host_key_is_only_for_http_and_https)
{
    EXPECT(!key_for("file:///etc/hosts"sv).has_value());
    EXPECT(!key_for("about:blank"sv).has_value());
    EXPECT(!key_for("data:text/html,hello"sv).has_value());
    EXPECT(!key_for("ftp://example.com/"sv).has_value());
    EXPECT(!key_for("ws://example.com/"sv).has_value());
    EXPECT(!key_for("blob:https://example.com/0f8fad5b-d9cb-469f-a165-70867728950e"sv).has_value());
}

TEST_CASE(v12_parse_host_key_canonicalizes)
{
    EXPECT_EQ(parse_host_key("Example.COM"sv), "example.com"sv);
    EXPECT_EQ(parse_host_key("example.com:443"sv), "example.com:443"sv);
    EXPECT_EQ(parse_host_key("[0:0::1]"sv), "[::1]"sv);
    EXPECT_EQ(parse_host_key("[::1]:8080"sv), "[::1]:8080"sv);
    EXPECT_EQ(parse_host_key("Bücher.example"sv), "xn--bcher-kva.example"sv);
    EXPECT_EQ(parse_host_key("example.com:0080"sv), "example.com:80"sv);
}

TEST_CASE(v12_parse_host_key_rejects_what_is_not_a_host)
{
    EXPECT(!parse_host_key(""sv).has_value());
    EXPECT(!parse_host_key(":80"sv).has_value());
    EXPECT(!parse_host_key("example.com:"sv).has_value());
    EXPECT(!parse_host_key("example.com:http"sv).has_value());
    EXPECT(!parse_host_key("example.com:+80"sv).has_value());
    EXPECT(!parse_host_key("example.com:65536"sv).has_value());
    EXPECT(!parse_host_key("::1"sv).has_value());
    EXPECT(!parse_host_key("[::1"sv).has_value());
    EXPECT(!parse_host_key("exa mple.com"sv).has_value());
    EXPECT(!parse_host_key("example.com/path"sv).has_value());
    EXPECT(!parse_host_key("user@example.com"sv).has_value());
}

TEST_CASE(v12_parse_wildcard_host_key)
{
    EXPECT_EQ(parse_host_key("*.Example.COM"sv), "*.example.com"sv);
    EXPECT_EQ(parse_host_key("*.a.b.example.com:8443"sv), "*.a.b.example.com:8443"sv);
    EXPECT_EQ(parse_host_key("*.Bücher.example"sv), "*.xn--bcher-kva.example"sv);

    for (auto input : { "*"sv, "*."sv, "*.:80"sv, "*:80"sv, "**.example.com"sv, "*example.com"sv, "foo*.example.com"sv, "a.*.example.com"sv,
             "*.*.example.com"sv, "*..example.com"sv, "%2A.example.com"sv, "*.%2A.example.com"sv, "*.127.0.0.1"sv, "*.0x7f.1"sv, "*.[::1]"sv, "*.example.com/path"sv })
        EXPECT(!parse_host_key(input).has_value());
}

TEST_CASE(v12_url_with_an_asterisk_does_not_make_a_wildcard)
{
    EXPECT(!key_for("https://*.example.com/"sv).has_value());
    EXPECT(!key_for("https://foo*.example.com/"sv).has_value());
}

TEST_CASE(v12_wildcard_of_public_suffix)
{
    for (auto host_key : { "*.com"sv, "*.co.uk"sv, "*.github.io"sv, "*.localhost"sv, "*.com:8080"sv })
        EXPECT(WebView::is_wildcard_of_public_suffix(host_key));
    for (auto host_key : { "*.example.com"sv, "*.example.co.uk"sv, "*.opendream.github.io"sv, "*.a.example.com:8080"sv, "com"sv, "github.io"sv })
        EXPECT(!WebView::is_wildcard_of_public_suffix(host_key));
}

static Optional<String> rule_for(ReadonlySpan<StringView> host_keys, StringView url)
{
    Vector<SiteAssignment> assignments;
    for (auto host_key : host_keys)
        assignments.append({ MUST(String::from_utf8(host_key)), WebView::ContainerId::generate(), false });
    auto assignment = WebView::assignment_for_url(assignments, *URL::Parser::basic_parse(url));
    if (!assignment.has_value())
        return {};
    return assignment->host_key;
}

TEST_CASE(v12_wildcard_matches_its_domain_and_all_subdomains)
{
    Vector<StringView> rules { "*.example.com"sv };
    for (auto url : { "https://example.com/"sv, "http://a.example.com/path"sv, "https://A.b.C.example.com:443/"sv })
        EXPECT_EQ(rule_for(rules, url), "*.example.com"sv);
    for (auto url : { "https://badexample.com/"sv, "https://example.com.evil.test/"sv, "https://com/"sv, "https://a.example.com:8443/"sv,
             "http://a.example.com:443/"sv, "ws://a.example.com/"sv, "https://127.0.0.1/"sv })
        EXPECT(!rule_for(rules, url).has_value());

    rules = { "*.example.com:8443"sv };
    EXPECT_EQ(rule_for(rules, "https://example.com:8443/"sv), "*.example.com:8443"sv);
    EXPECT_EQ(rule_for(rules, "https://a.example.com:8443/"sv), "*.example.com:8443"sv);
    EXPECT(!rule_for(rules, "https://a.example.com/"sv).has_value());
    EXPECT(!rule_for(rules, "https://a.example.com:18443/"sv).has_value());
}

TEST_CASE(v12_most_specific_assignment_wins_in_any_order)
{
    Vector<StringView> rules { "a.b.example.com"sv, "*.b.example.com"sv, "*.example.com"sv };
    for (size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(rule_for(rules, "https://a.b.example.com/"sv), "a.b.example.com"sv);
        EXPECT_EQ(rule_for(rules, "https://x.a.b.example.com/"sv), "*.b.example.com"sv);
        EXPECT_EQ(rule_for(rules, "https://b.example.com/"sv), "*.b.example.com"sv);
        EXPECT_EQ(rule_for(rules, "https://c.example.com/"sv), "*.example.com"sv);
        rules.reverse();
    }

    EXPECT_EQ(rule_for({ { "*.example.com"sv, "example.com"sv } }, "https://example.com/"sv), "example.com"sv);
}

static Optional<String> path_of(StringView input)
{
    return MUST(WebView::parse_assignment_path(input));
}

TEST_CASE(v12_parse_assignment_path)
{
    for (auto input : { "/"sv, "//"sv, "/."sv, "/a/.."sv, "/a/%2e%2e/"sv })
        EXPECT(!path_of(input).has_value());
    for (auto input : { "/opendream"sv, "/opendream/"sv, "/opendream//"sv, "/opendream/."sv, "/a/../opendream"sv, "/opendream\\"sv })
        EXPECT_EQ(path_of(input), "/opendream"sv);
    EXPECT_EQ(path_of("/OpenDream/a b"sv), "/OpenDream/a%20b"sv);
    EXPECT_EQ(path_of("/caf\xc3\xa9"sv), "/caf%C3%A9"sv);
    EXPECT_EQ(path_of("/a//b"sv), "/a//b"sv);

    for (auto input : { ""sv, "opendream"sv, "/a?b"sv, "/a#b"sv, "/a/*"sv, "/*"sv })
        EXPECT(WebView::parse_assignment_path(input).is_error());

    // A path that changed when it is read back would make the containers file malformed.
    for (auto input : { "/foo//"sv, "/foo/."sv, "/foo\\"sv, "/\xc3\xa9"sv, "/a b"sv, "/a%2Fb/"sv, "/a//.."sv, "//a"sv, "/a/ "sv, "/%"sv }) {
        auto path = path_of(input);
        VERIFY(path.has_value());
        EXPECT_EQ(path_of(*path), path);
    }
}

struct Rule {
    StringView host_key;
    StringView path;
};

static Optional<String> site_for(Vector<Rule> const& rules, StringView url)
{
    Vector<SiteAssignment> assignments;
    for (auto const& rule : rules) {
        SiteAssignment assignment { MUST(String::from_utf8(rule.host_key)), WebView::ContainerId::generate(), false };
        if (!rule.path.is_empty())
            assignment.path = MUST(String::from_utf8(rule.path));
        assignments.append(move(assignment));
    }
    auto assignment = WebView::assignment_for_url(assignments, *URL::Parser::basic_parse(url));
    if (!assignment.has_value())
        return {};
    return assignment->site();
}

TEST_CASE(v12_path_matches_whole_segments)
{
    Vector<Rule> rules { { "github.com"sv, "/opendream"sv } };
    for (auto url : { "https://github.com/opendream"sv, "https://github.com/opendream/"sv, "https://github.com/opendream/repo/issues"sv,
             "https://github.com/opendream?tab=repositories"sv, "https://github.com/opendream#top"sv, "https://github.com/x/../opendream"sv })
        EXPECT_EQ(site_for(rules, url), "github.com/opendream"sv);
    for (auto url : { "https://github.com/"sv, "https://github.com/opendream-labs"sv, "https://github.com/Opendream"sv, "https://github.com/login"sv,
             "https://github.com/x/opendream"sv, "https://github.com/?/opendream"sv, "https://github.com:8443/opendream"sv, "https://gist.github.com/opendream"sv })
        EXPECT(!site_for(rules, url).has_value());

    rules = { { "example.com"sv, "/caf%C3%A9"sv } };
    EXPECT_EQ(site_for(rules, "https://example.com/caf\xc3\xa9/menu"sv), "example.com/caf%C3%A9"sv);
}

TEST_CASE(v12_host_then_longest_path_wins_in_any_order)
{
    Vector<Rule> rules {
        { "a.example.com"sv, "/x"sv },
        { "a.example.com"sv, "/x/y"sv },
        { "b.example.com"sv, ""sv },
        { "*.example.com"sv, "/x/y/z"sv },
        { "*.example.com"sv, ""sv },
    };
    for (size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(site_for(rules, "https://a.example.com/x/y/z"sv), "a.example.com/x/y"sv);
        EXPECT_EQ(site_for(rules, "https://a.example.com/x/z"sv), "a.example.com/x"sv);
        // A path that does not match leaves the page to a wildcard.
        EXPECT_EQ(site_for(rules, "https://a.example.com/login"sv), "*.example.com"sv);
        EXPECT_EQ(site_for(rules, "https://b.example.com/x/y/z"sv), "b.example.com"sv);
        EXPECT_EQ(site_for(rules, "https://c.example.com/x/y/z"sv), "*.example.com/x/y/z"sv);
        rules.reverse();
    }
}

TEST_CASE(v12_site_assignment_json_round_trip)
{
    SiteAssignment assignment {
        .host_key = "example.com:8443"_string,
        .container = *WebView::ContainerId::from_string("0f8fad5b-d9cb-469f-a165-70867728950e"sv),
        .never_ask = true,
    };

    auto parsed = TRY_OR_FAIL(SiteAssignment::from_json(assignment.to_json()));
    EXPECT_EQ(parsed, assignment);

    assignment.host_key = "*.example.com:8443"_string;
    parsed = TRY_OR_FAIL(SiteAssignment::from_json(assignment.to_json()));
    EXPECT_EQ(parsed, assignment);
    EXPECT(!assignment.to_json().has("path"sv));

    assignment.path = "/team"_string;
    parsed = TRY_OR_FAIL(SiteAssignment::from_json(assignment.to_json()));
    EXPECT_EQ(parsed, assignment);
}

static bool parses(StringView json)
{
    auto value = MUST(JsonValue::from_string(json));
    return !SiteAssignment::from_json(value.as_object()).is_error();
}

TEST_CASE(v12_site_assignment_json_is_strict)
{
    auto parses_path = [](StringView path) {
        return parses(MUST(String::formatted(R"({{ "host_key": "example.com", "path": {}, "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false }})", path)));
    };
    EXPECT(parses_path(R"("/team")"sv));
    for (auto path : { "null"sv, "1"sv, R"("")"sv, R"("/")"sv, R"("team")"sv, R"("/team/")"sv, R"("/a b")"sv, R"("/a?b")"sv, R"("/a/../b")"sv })
        EXPECT(!parses_path(path));

    EXPECT(parses(R"({ "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false })"sv));

    EXPECT(!parses(R"({ "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false })"sv));
    EXPECT(!parses(R"({ "host_key": "Example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false })"sv));
    EXPECT(!parses(R"({ "host_key": "example.com:0443", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false })"sv));
    EXPECT(!parses(R"({ "host_key": "example.com", "container": "Work", "never_ask": false })"sv));
    EXPECT(!parses(R"({ "host_key": "example.com", "never_ask": false })"sv));
    EXPECT(!parses(R"({ "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": "yes" })"sv));
    EXPECT(!parses(R"({ "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e" })"sv));
}
