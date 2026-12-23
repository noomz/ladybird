/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/LexicalPath.h>
#include <LibCore/EventLoop.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContainerNavigation.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>

namespace {

using WebView::Application;
using WebView::ContainerNavigation;
using WebView::DefaultSession;
using WebView::HeadlessWebView;
using WebView::SessionKey;

Optional<WebView::ContainerId> target_of(ContainerNavigation const& chain, SessionKey const& current, URL::URL const& url, StringView method, bool has_body)
{
    auto assignment = chain.assignment_to_follow(current, url, method, has_body);
    if (!assignment.has_value())
        return {};
    return assignment->container;
}

Core::AnonymousBuffer load_theme()
{
    return MUST(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
}

}

TEST_CASE(v10_v12_v24_only_eligible_assignments_override_the_current_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto containers = Application::containers();
    auto id = containers.first().id;
    auto url = URL::Parser::basic_parse("https://EXAMPLE.test:443/path"sv).release_value();
    ContainerNavigation chain;
    TRY_OR_FAIL(Application::set_assignment("example.test"sv, id, false));
    // The user confirms the first one, and the second one needs no answer.
    EXPECT(chain.assignment_to_follow(DefaultSession {}, url, "GET"sv, false) == WebView::SiteAssignment { "example.test"_string, id, false });
    TRY_OR_FAIL(Application::set_assignment("example.test"sv, id, true));
    EXPECT(chain.assignment_to_follow(DefaultSession {}, url, "GET"sv, false) == WebView::SiteAssignment { "example.test"_string, id, true });
    EXPECT(target_of(chain, DefaultSession {}, url, "GET"sv, false) == id);
    EXPECT(target_of(chain, containers.last().id, url, "HEAD"sv, false) == id);
    EXPECT(!target_of(chain, id, url, "GET"sv, false).has_value());
    EXPECT(!target_of(chain, WebView::PrivateSession {}, url, "GET"sv, false).has_value());
    EXPECT(!target_of(chain, DefaultSession {}, url, "POST"sv, false).has_value());
    EXPECT(!target_of(chain, DefaultSession {}, url, "GET"sv, true).has_value());
    for (auto other : { "https://sub.example.test/"sv, "https://example.test:444/"sv, "ftp://example.test/"sv })
        EXPECT(!target_of(chain, DefaultSession {}, URL::Parser::basic_parse(other).release_value(), "GET"sv, false).has_value());

    chain.explicit_session = true;
    EXPECT(!target_of(chain, DefaultSession {}, url, "GET"sv, false).has_value());
    EXPECT(Application::set_assignment("unknown.test"sv, WebView::ContainerId::generate(), true).is_error());
}

TEST_CASE(v16_redirect_chain_allows_five_distinct_targets)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto url = URL::Parser::basic_parse("https://example.test/"sv).release_value();
    ContainerNavigation chain;
    SessionKey current = DefaultSession {};
    for (size_t i = 0; i < 6; ++i) {
        auto container = TRY_OR_FAIL(Application::create_container(MUST(String::formatted("Target {}", i)), WebView::ContainerColor::Blue, WebView::ContainerIcon::Circle, false));
        TRY_OR_FAIL(Application::set_assignment("example.test"sv, container.id, true));
        auto target = target_of(chain, current, url, "GET"sv, false);
        if (i == 5) {
            EXPECT(!target.has_value());
            break;
        }
        VERIFY(target == container.id);
        chain.reopened_in.append(*target);
        current = *target;
    }
}

TEST_CASE(v16_redirect_loop_bounded)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto containers = Application::containers();
    auto theme = load_theme();

    // Both ports have assignments. The second redirect back to the first port must stay in the second container.
    ByteString to_second;
    ByteString to_first;
    Test::PageServer first { [&](StringView path) {
        if (path == "/start"sv)
            return Test::PageResponse { .status = "302 Found"sv, .headers = to_second };
        return Test::PageResponse { .body = "<title>done</title>"sv };
    } };
    Test::PageServer second { [&](StringView) {
        return Test::PageResponse { .status = "302 Found"sv, .headers = to_first };
    } };
    auto start = first.url("127.0.0.1"sv, "/start"sv);
    auto middle = second.url("127.0.0.1"sv, "/middle"sv);
    auto end = first.url("127.0.0.1"sv, "/end"sv);
    to_second = ByteString::formatted("Location: {}\r\n", middle);
    to_first = ByteString::formatted("Location: {}\r\n", end);
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(start), containers[0].id, true));
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(middle), containers[1].id, true));

    auto view = HeadlessWebView::create(theme, { 800, 600 });
    Optional<ContainerNavigation> chain;
    Optional<WebView::ContainerId> target;
    URL::URL destination;
    bool finished = false;
    auto install_callbacks = [&] {
        view->on_load_finish = [&](auto const& url) { finished |= url == end; };
        view->on_reopen_in_container = [&](URL::URL const& url, SessionKey const& key, ContainerNavigation next) {
            destination = url;
            target = key.get<WebView::ContainerId>();
            chain = move(next);
        };
    };
    install_callbacks();
    view->load_from_browser_ui(start);
    Utf16String chain_id;
    for (size_t i = 0; i < 2; ++i) {
        Core::EventLoop::current().spin_until([&] { return finished || target.has_value(); });
        VERIFY(target.has_value());
        EXPECT(*target == containers[i].id);
        EXPECT(destination == (i == 0 ? start : middle));
        EXPECT_EQ(chain->reopened_in.size(), i + 1);
        if (i == 0)
            chain_id = chain->chain_id;
        EXPECT(!chain_id.is_empty());
        EXPECT(chain_id == chain->chain_id);

        view = HeadlessWebView::create(theme, { 800, 600 }, target.release_value());
        install_callbacks();
        view->load_from_browser_ui(destination, Web::Bindings::NavigationHistoryBehavior::Auto, chain.release_value());
    }
    Core::EventLoop::current().spin_until([&] { return finished || target.has_value(); });
    EXPECT(!target.has_value());
    EXPECT(finished);
    EXPECT(view->session_key() == SessionKey { containers[1].id });
}

TEST_CASE(v12_v24_isolated_container_keeps_only_its_own_sites)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto isolated = TRY_OR_FAIL(Application::create_container("Isolated"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Fence, true)).id;
    auto other = Application::containers().first().id;
    auto parse = [](StringView url) { return URL::Parser::basic_parse(url).release_value(); };
    auto url = parse("https://example.test/"sv);
    ContainerNavigation chain;

    EXPECT(chain.leaves_isolated_container(isolated, url, "GET"sv, false));
    EXPECT(chain.leaves_isolated_container(isolated, url, "HEAD"sv, false));
    EXPECT(!chain.leaves_isolated_container(isolated, url, "POST"sv, false));
    EXPECT(!chain.leaves_isolated_container(isolated, url, "GET"sv, true));
    for (auto const& current : { SessionKey { other }, SessionKey { DefaultSession {} }, SessionKey { WebView::PrivateSession {} } })
        EXPECT(!chain.leaves_isolated_container(current, url, "GET"sv, false));
    for (auto page : { "about:blank"sv, "about:container-confirm?token=1"sv, "ftp://example.test/"sv, "data:text/html,"sv })
        EXPECT(!chain.leaves_isolated_container(isolated, parse(page), "GET"sv, false));

    ContainerNavigation chosen_by_user { .chain_id = {}, .explicit_session = true };
    EXPECT(!chosen_by_user.leaves_isolated_container(isolated, url, "GET"sv, false));

    ContainerNavigation has_been_in_default { .chain_id = {}, .reopened_in = { DefaultSession {} } };
    EXPECT(!has_been_in_default.leaves_isolated_container(isolated, url, "GET"sv, false));
    ContainerNavigation at_the_limit;
    for (size_t i = 0; i < 5; ++i)
        at_the_limit.reopened_in.append(WebView::ContainerId::generate());
    EXPECT(!at_the_limit.leaves_isolated_container(isolated, url, "GET"sv, false));

    // An assignment decides on its own, whether or not it is followed.
    for (auto const& container : { isolated, other }) {
        TRY_OR_FAIL(Application::set_assignment("example.test"sv, container, true));
        EXPECT(!chain.leaves_isolated_container(isolated, url, "GET"sv, false));
    }
    EXPECT(target_of(chain, isolated, url, "GET"sv, false) == other);

    // A wildcard keeps every subdomain in the container.
    TRY_OR_FAIL(Application::set_assignment("*.site.test"sv, isolated, true));
    auto subdomain = parse("https://a.b.site.test/"sv);
    EXPECT(!chain.leaves_isolated_container(isolated, subdomain, "GET"sv, false));
    EXPECT(target_of(chain, DefaultSession {}, subdomain, "GET"sv, false) == isolated);
    EXPECT(chain.leaves_isolated_container(isolated, parse("https://badsite.test/"sv), "GET"sv, false));
}

TEST_CASE(v16_redirect_loop_through_an_isolated_container_is_bounded)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto isolated = TRY_OR_FAIL(Application::create_container("Isolated"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Fence, true)).id;
    auto theme = load_theme();

    // The unassigned site leaves the container, and the assigned one goes back to it. The second time, the unassigned
    // site must stay.
    ByteString to_assigned;
    ByteString to_unassigned;
    Test::PageServer unassigned { [&](StringView path) {
        if (path == "/start"sv)
            return Test::PageResponse { .status = "302 Found"sv, .headers = to_assigned };
        return Test::PageResponse { .body = "<title>done</title>"sv };
    } };
    Test::PageServer assigned { [&](StringView) {
        return Test::PageResponse { .status = "302 Found"sv, .headers = to_unassigned };
    } };
    auto start = unassigned.url("127.0.0.1"sv, "/start"sv);
    auto middle = assigned.url("127.0.0.1"sv, "/middle"sv);
    auto end = unassigned.url("127.0.0.1"sv, "/end"sv);
    to_assigned = ByteString::formatted("Location: {}\r\n", middle);
    to_unassigned = ByteString::formatted("Location: {}\r\n", end);
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(middle), isolated, true));

    struct Reopening {
        URL::URL url;
        SessionKey key;
        ContainerNavigation chain;
    };
    Optional<Reopening> reopening;
    bool finished = false;
    OwnPtr<HeadlessWebView> view;
    auto open_view = [&](SessionKey const& key) {
        view = HeadlessWebView::create(theme, { 800, 600 }, key);
        view->on_load_finish = [&](auto const& url) { finished |= url == end; };
        view->on_reopen_in_container = [&](URL::URL const& url, SessionKey const& key, ContainerNavigation chain) {
            reopening = Reopening { url, key, move(chain) };
        };
    };
    open_view(isolated);
    view->load_from_browser_ui(start);

    Reopening const expected[] = {
        { start, DefaultSession {}, { .chain_id = {}, .reopened_in = { DefaultSession {} } } },
        { middle, isolated, { .chain_id = {}, .reopened_in = { DefaultSession {}, isolated } } },
    };
    for (auto const& step : expected) {
        Core::EventLoop::current().spin_until([&] { return finished || reopening.has_value(); });
        VERIFY(reopening.has_value());
        auto next = reopening.release_value();
        EXPECT(next.url == step.url);
        EXPECT(next.key == step.key);
        EXPECT(next.chain.reopened_in == step.chain.reopened_in);
        open_view(next.key);
        view->load_from_browser_ui(next.url, Web::Bindings::NavigationHistoryBehavior::Auto, move(next.chain));
    }
    Core::EventLoop::current().spin_until([&] { return finished || reopening.has_value(); });
    EXPECT(finished);
    EXPECT(!reopening.has_value());
    EXPECT(view->session_key() == SessionKey { isolated });
}

TEST_CASE(v12_path_container_keeps_rest_of_its_host)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto work = TRY_OR_FAIL(Application::create_container("Isolated"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Fence, true)).id;
    auto containers = Application::containers();
    auto personal = containers[0].id;
    auto bank = containers[1].id;
    auto parse = [](StringView url) { return URL::Parser::basic_parse(url).release_value(); };
    auto login = parse("https://site.example.test/login"sv);
    ContainerNavigation chain;
    auto stays = [&](SessionKey const& current, URL::URL const& url) {
        return !target_of(chain, current, url, "GET"sv, false).has_value() && !chain.leaves_isolated_container(current, url, "GET"sv, false);
    };

    // Isolated mode sends a site away until the container has a path of its host.
    EXPECT(!stays(work, login));
    for (auto host_key : { "site.example.test"sv, "*.example.test"sv }) {
        TRY_OR_FAIL(Application::set_assignment(host_key, work, true, "/team"_string));
        EXPECT(stays(work, login));
        EXPECT(!stays(work, parse("https://site.example.test:8443/login"sv)));
        EXPECT(!stays(work, parse("https://example.org/login"sv)));

        // It also outranks an assignment of the whole host or of a wildcard, but only in that container.
        for (auto whole : { "site.example.test"sv, "*.example.test"sv }) {
            TRY_OR_FAIL(Application::set_assignment(whole, personal, true));
            EXPECT(stays(work, login));
            EXPECT(target_of(chain, DefaultSession {}, login, "GET"sv, false) == personal);
            EXPECT(target_of(chain, bank, login, "GET"sv, false) == personal);
            EXPECT(target_of(chain, personal, parse("https://site.example.test/team/x"sv), "GET"sv, false) == (whole == host_key || host_key == "site.example.test"sv ? Optional<WebView::ContainerId> { work } : Optional<WebView::ContainerId> {}));
            TRY_OR_FAIL(Application::remove_assignment(whole));
        }

        // The path of another container still opens there.
        TRY_OR_FAIL(Application::set_assignment(host_key, bank, true, "/login"_string));
        EXPECT(target_of(chain, work, login, "GET"sv, false) == bank);
        TRY_OR_FAIL(Application::remove_assignment(host_key, "/login"_string));
        TRY_OR_FAIL(Application::remove_assignment(host_key, "/team"_string));
    }
}

TEST_CASE(v12_path_container_follows_its_site_to_the_sign_in_page)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto containers = Application::containers();
    Test::PageServer server { [](StringView path) {
        if (path == "/team"sv)
            return Test::PageResponse { .status = "302 Found"sv, .headers = "Location: /login\r\n"sv };
        return Test::PageResponse { .body = "<title>done</title>"sv };
    } };
    auto team = server.url("127.0.0.1"sv, "/team"sv);
    auto login = server.url("127.0.0.1"sv, "/login"sv);
    auto host_key = *WebView::host_key_for_url(team);
    TRY_OR_FAIL(Application::set_assignment(host_key, containers[0].id, true));
    TRY_OR_FAIL(Application::set_assignment(host_key, containers[1].id, true, "/team"_string));

    auto view = HeadlessWebView::create(load_theme(), { 800, 600 }, containers[1].id);
    bool reopened = false;
    bool loaded = false;
    view->on_reopen_in_container = [&](auto const&, auto const&, auto) { reopened = true; };
    view->on_load_finish = [&](auto const& url) { loaded |= url == login; };
    view->load_from_browser_ui(team);
    Core::EventLoop::current().spin_until([&] { return loaded || reopened; });
    EXPECT(loaded);
    EXPECT(!reopened);
}

TEST_CASE(v12_path_is_not_followed_until_a_document_loads)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto id = Application::containers().first().id;
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<title>start</title>"sv }; } };
    auto start = server.url("127.0.0.1"sv, "/start"sv);
    auto team = server.url("127.0.0.1"sv, "/team"sv);
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(team), id, true, "/team"_string));

    auto view = HeadlessWebView::create(load_theme(), { 800, 600 });
    Optional<SessionKey> reopened_in;
    bool loaded = false;
    view->on_reopen_in_container = [&](auto const&, SessionKey const& key, auto) { reopened_in = key; };
    view->on_load_finish = [&](auto const& url) { loaded |= url == start; };
    view->load_from_browser_ui(start);
    Core::EventLoop::current().spin_until([&] { return loaded || reopened_in.has_value(); });

    view->run_javascript("history.pushState({}, '', '/team'); document.title = 'pushed';"_string);
    Core::EventLoop::current().spin_until([&] { return (view->title() == "pushed"sv && view->url() == team) || reopened_in.has_value(); });
    EXPECT(!reopened_in.has_value());

    view->reload();
    Core::EventLoop::current().spin_until([&] { return reopened_in.has_value(); });
    EXPECT(*reopened_in == SessionKey { id });
}

TEST_CASE(v12_post_and_body_preserving_redirects_stay_in_the_original_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerNavigation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto view = HeadlessWebView::create(load_theme(), { 800, 600 });
    Test::PageServer destination { [](StringView) { return Test::PageResponse { .body = "<title>done</title>"sv }; } };
    auto url = destination.url("127.0.0.1"sv, "/end"sv);
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(url), Application::containers().first().id, true));
    auto location = ByteString::formatted("Location: {}\r\n", url);
    Test::PageServer redirects { [&](StringView path) {
        return Test::PageResponse { .status = path == "/307"sv ? "307 Temporary Redirect"sv : "308 Permanent Redirect"sv, .headers = location };
    } };
    bool reopened = false;
    bool loaded = false;
    view->on_reopen_in_container = [&](auto const&, auto const&, auto) { reopened = true; };
    view->on_load_finish = [&](auto const& loaded_url) { loaded |= loaded_url == url; };
    for (auto const& target : { url, redirects.url("127.0.0.1"sv, "/307"sv), redirects.url("127.0.0.1"sv, "/308"sv) }) {
        loaded = false;
        view->traversable().navigate(target, Web::HTML::POSTResource { .request_body = MUST(ByteBuffer::copy("field=value"sv.bytes())) });
        Core::EventLoop::current().spin_until([&] { return loaded || reopened; });
        EXPECT(!reopened);
        EXPECT(loaded);
    }
}
