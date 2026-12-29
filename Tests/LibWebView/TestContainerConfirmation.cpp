/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibWeb/UIEvents/InputEvent.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContainerConfirmation.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionBackgroundPage.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <signal.h>

namespace {

using WebView::Application;
using WebView::ContainerConfirmations;
using WebView::ContainerId;
using WebView::ContainerNavigation;
using WebView::DefaultSession;
using WebView::SessionKey;

struct Reopening {
    URL::URL url;
    SessionKey key;
    ContainerNavigation chain;
};

// A tab that keeps each request to reopen it in another session, and what it reports to be saved.
class Tab final : public WebView::HeadlessWebView {
public:
    static NonnullOwnPtr<Tab> create(SessionKey const& key = DefaultSession {})
    {
        auto theme = MUST(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
        auto tab = adopt_own(*new Tab(move(theme), MUST(Application::session_for_new_view(key))));
        MUST(tab->initialize_tab(Web::HTML::VisibilityState::Visible));
        tab->set_reports_session_history(true);
        tab->on_reopen_in_container = [tab = tab.ptr()](auto const& url, auto const& target, auto chain) {
            tab->reopenings.append({ url, target, move(chain) });
        };
        return tab;
    }

    bool is_at(URL::URL const& expected) const { return url() == expected && !is_loading(); }

    void wait_until_at(URL::URL const& expected)
    {
        // NB: The page that was just answered stays until the target replaces it. Another one means the tab asks again.
        auto answered = url();
        Core::EventLoop::current().spin_until([&] { return is_at(expected) || (asks() && url() != answered); });
        VERIFY(is_at(expected));
    }

    bool asks() const { return ContainerConfirmations::token_in(url()).has_value() && !is_loading(); }

    ByteString wait_until_asked()
    {
        Core::EventLoop::current().spin_until([&] { return asks() && title() == "Open in Container"sv; });
        return *ContainerConfirmations::token_in(url());
    }

    // Clicks a button of the page as soon as the page shows what it asks.
    void answer(StringView button, bool remember = false)
    {
        run_javascript(MUST(String::formatted(R"js(
            const timer = setInterval(() => {{
                if (document.querySelector("#confirmation").hidden) return;
                clearInterval(timer);
                if ({}) document.querySelector("#remember").click();
                document.querySelector("#{}").click();
            }}, 10);
        )js",
            remember, button)));
    }

    void send_answer(StringView token, StringView choice)
    {
        run_javascript(MUST(String::formatted("ladybird.sendMessage('answerContainerConfirmation', {{ token: '{}', choice: '{}', remember: true }});", token, choice)));
    }

    Vector<URL::URL> saved_urls() const
    {
        Vector<URL::URL> urls;
        for (auto const& entry : session_history_snapshot().entries)
            urls.append(entry.url);
        return urls;
    }

    size_t history_length() const { return traversable().session_history().used_step_count(); }

    Vector<Reopening> reopenings;
    Vector<URL::URL> reported_urls;
    Optional<u64> discard_generation;

private:
    virtual bool supports_discarding() const override { return true; }
    virtual void did_request_discard(u64 generation) override { discard_generation = generation; }

    Tab(Core::AnonymousBuffer theme, WebView::ViewSession session)
        : HeadlessWebView(move(theme), { 800, 600 }, move(session))
    {
    }

    virtual void did_change_session_history(WebView::SessionHistorySnapshot const& history, URL::URL const& url) override
    {
        reported_urls.append(url);
        for (auto const& entry : history.entries)
            reported_urls.append(entry.url);
    }
};

// A site that is assigned to the first container and asks, next to one that is not assigned.
struct Sites {
    Sites()
    {
        MUST(Application::set_assignment(host_key, container, false));
    }

    ContainerId container { Application::containers()[0].id };
    size_t requests { 0 };
    ByteString redirect;
    Test::PageServer assigned { [this](StringView) {
        ++requests;
        return Test::PageResponse { .body = "<title>assigned</title>"sv };
    } };
    Test::PageServer other { [this](StringView path) {
        if (path == "/redirect"sv)
            return Test::PageResponse { .status = "302 Found"sv, .headers = redirect };
        return Test::PageResponse { .body = "<title>other</title>"sv };
    } };
    URL::URL start { other.url("127.0.0.1"sv, "/start"sv) };
    URL::URL target { assigned.url("127.0.0.1"sv, "/target?secret=1"sv) };
    URL::URL next { assigned.url("127.0.0.1"sv, "/next"sv) };
    String host_key { *WebView::host_key_for_url(target) };
};

// Shows the crash page of a tab, as the browser with windows does.
class ApplicationWithCrashPage : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(ApplicationWithCrashPage)

public:
    explicit ApplicationWithCrashPage(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions& request_server_options, WebView::WebContentOptions& web_content_options) override
    {
        Test::HeadlessApplication::create_platform_options(browser_options, request_server_options, web_content_options);
        browser_options.headless_mode.clear();
    }
};

void expect_no_page_is_saved(Tab const& tab)
{
    for (auto const& url : tab.saved_urls())
        EXPECT(!url.serialize().contains("container-confirm"sv));
    for (auto const& url : tab.reported_urls)
        EXPECT(!url.serialize().contains("container-confirm"sv));
}

}

TEST_CASE(v20_v24_staying_replaces_the_page_and_holds_for_the_tab)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create();
    tab->load_from_browser_ui(sites.start);
    tab->wait_until_at(sites.start);

    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    EXPECT_EQ(sites.requests, 0u);
    EXPECT(!tab->url().serialize().contains("127.0.0.1"sv));
    EXPECT(!tab->url().serialize().contains("secret"sv));
    EXPECT_EQ(tab->history_length(), 2u);
    EXPECT_EQ(tab->saved_urls(), (Vector { sites.start, sites.target }));

    tab->answer("stay"sv);
    tab->wait_until_at(sites.target);
    EXPECT_EQ(sites.requests, 1u);
    EXPECT(tab->session_key() == SessionKey { DefaultSession {} });
    EXPECT_EQ(tab->history_length(), 2u);

    // Neither a reload, a link, nor going back asks again.
    tab->reload();
    Core::EventLoop::current().spin_until([&] { return (sites.requests == 2 && !tab->is_loading()) || tab->asks(); });
    EXPECT(tab->is_at(sites.target));
    tab->run_javascript(MUST(String::formatted("location.href = '{}';", sites.next)));
    tab->wait_until_at(sites.next);
    tab->traverse_the_history_by_delta(-1);
    tab->wait_until_at(sites.target);
    EXPECT(tab->reopenings.is_empty());
    EXPECT(Application::assignment_for(sites.target) == WebView::SiteAssignment { sites.host_key, sites.container, false });

    // Another tab is asked, and a site that no longer asks opens in its container from this one too.
    auto other_tab = Tab::create();
    other_tab->load_from_browser_ui(sites.target);
    other_tab->wait_until_asked();
    TRY_OR_FAIL(Application::set_assignment(sites.host_key, sites.container, true));
    tab->load_from_browser_ui(sites.next);
    Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty() || tab->is_at(sites.next); });
    VERIFY(tab->reopenings.size() == 1);
    EXPECT(tab->reopenings[0].key == SessionKey { sites.container });
    expect_no_page_is_saved(*tab);
    expect_no_page_is_saved(*other_tab);
}

TEST_CASE(v24_staying_holds_for_a_tab_that_was_discarded)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create();
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    tab->answer("stay"sv);
    tab->wait_until_at(sites.target);

    tab->set_current_tab_of_window(false);
    tab->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    tab->request_discard(WebView::ViewImplementation::DiscardReason::UserRequest);
    Core::EventLoop::current().spin_until([&] { return tab->discard_generation.has_value(); });
    auto state = tab->keep_state_for_discarding(*tab->discard_generation);
    VERIFY(state.has_value());

    auto loaded_again = Tab::create();
    loaded_again->restore_state_of_discarded_tab(*state);
    TRY_OR_FAIL(loaded_again->restore_session_history_from_snapshot(tab->session_history_snapshot()));
    loaded_again->wait_until_at(sites.target);
    EXPECT_EQ(sites.requests, 2u);
}

TEST_CASE(v24_explicit_pick_holds_when_a_stopped_or_crashed_load_is_retried)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ApplicationWithCrashPage>());
    Sites sites;
    auto holds = true;
    Test::PageServer server { [&](StringView) { return Test::PageResponse { .hold = holds }; } };
    auto url = server.url("127.0.0.1"sv, "/slow"sv);
    TRY_OR_FAIL(Application::set_assignment(*WebView::host_key_for_url(url), sites.container, true));

    for (auto crashes : { false, true }) {
        holds = true;
        auto tab = Tab::create();
        tab->load_from_browser_ui(sites.start);
        tab->wait_until_at(sites.start);
        tab->load_from_browser_ui(url, Web::Bindings::NavigationHistoryBehavior::Auto, ContainerNavigation { .chain_id = {}, .explicit_session = true });
        Core::EventLoop::current().spin_until([&] { return server.holds_a_response(); });
        if (crashes) {
            MUST(Core::System::kill(tab->web_content_pid(), SIGKILL));
            Core::EventLoop::current().spin_until([&] { return tab->crash_overlay_active(); });
        } else {
            tab->stop_loading();
        }
        server.drop_held_responses();

        holds = false;
        tab->reload();
        Core::EventLoop::current().spin_until([&] { return tab->is_at(url) || !tab->reopenings.is_empty(); });
        EXPECT(tab->reopenings.is_empty());
        EXPECT(tab->is_at(url));

        // The pick was for that load only.
        tab->load_from_browser_ui(sites.start);
        tab->wait_until_at(sites.start);
        tab->load_from_browser_ui(url);
        Core::EventLoop::current().spin_until([&] { return tab->is_at(url) || !tab->reopenings.is_empty(); });
        EXPECT_EQ(tab->reopenings.size(), 1u);
    }
}

// As tabs.duplicate() of an extension does.
TEST_CASE(v20_v24_copied_history_has_no_confirm_page_and_keeps_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create();
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    tab->load_from_browser_ui(sites.start);
    tab->wait_until_at(sites.start);

    auto copy = Tab::create();
    EXPECT(copy->copy_session_history_from(*tab));
    copy->wait_until_at(sites.start);
    EXPECT_EQ(copy->saved_urls(), (Vector { sites.target, sites.start }));
    expect_no_page_is_saved(*copy);

    // The copy of a page that is assigned elsewhere stays if its session was picked for it.
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    tab->answer("stay"sv);
    tab->wait_until_at(sites.target);
    TRY_OR_FAIL(Application::set_assignment(sites.host_key, sites.container, true));
    for (auto is_picked : { true, false }) {
        auto other_copy = Tab::create();
        Optional<ContainerNavigation> chain;
        if (is_picked)
            chain = ContainerNavigation { .chain_id = {}, .explicit_session = true };
        EXPECT(other_copy->copy_session_history_from(*tab, chain));
        Core::EventLoop::current().spin_until([&] { return other_copy->is_at(sites.target) || !other_copy->reopenings.is_empty(); });
        EXPECT_EQ(other_copy->reopenings.is_empty(), is_picked);
    }
}

TEST_CASE(v24_assigned_answer_reopens_once_and_remembers_only_if_asked_to)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    sites.redirect = ByteString::formatted("Location: {}\r\n", sites.target);

    for (auto remember : { false, true }) {
        auto tab = Tab::create();
        auto bystander = Tab::create();
        tab->load_from_browser_ui(sites.other.url("127.0.0.1"sv, "/redirect"sv));
        auto token = tab->wait_until_asked();
        bystander->load_from_browser_ui(sites.target);
        EXPECT_NE(bystander->wait_until_asked(), token);

        // The page of another tab cannot answer for this one.
        bystander->send_answer(token, "assigned"sv);
        bystander->answer("assigned"sv, false);
        Core::EventLoop::current().spin_until([&] { return !bystander->reopenings.is_empty(); });
        EXPECT(tab->reopenings.is_empty());
        EXPECT(!Application::assignment_for(sites.target)->never_ask);

        tab->answer("assigned"sv, remember);
        Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty(); });
        EXPECT_EQ(Application::assignment_for(sites.target)->never_ask, remember);
        auto const& reopening = tab->reopenings[0];
        EXPECT(reopening.url == sites.target);
        EXPECT(reopening.key == SessionKey { sites.container });
        EXPECT(reopening.chain.reopened_in.contains_slow(SessionKey { sites.container }));
        EXPECT(!reopening.chain.explicit_session);

        // A token answers once. The title comes after the answers on the same connection.
        tab->send_answer(token, "assigned"sv);
        tab->send_answer(token, "stay"sv);
        tab->run_javascript(R"js(
            document.addEventListener("WebUIMessage", ({ detail }) => (document.title = detail.data === null ? "expired" : "pending"));
            ladybird.sendMessage("loadContainerConfirmation");
        )js"_string);
        Core::EventLoop::current().spin_until([&] { return tab->title() != "Open in Container"sv; });
        EXPECT(tab->title() == "expired"sv);
        EXPECT_EQ(tab->reopenings.size(), 1u);
        EXPECT_EQ(sites.requests, 0u);
        expect_no_page_is_saved(*tab);
    }
}

TEST_CASE(v24_opening_without_a_container_holds_for_the_new_tab)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create(Application::containers()[1].id);
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    tab->answer("none"sv);
    Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty(); });
    auto reopening = tab->reopenings.take_first();
    EXPECT(reopening.url == sites.target);
    EXPECT(reopening.key == SessionKey { DefaultSession {} });
    EXPECT_EQ(sites.requests, 0u);

    auto replacement = Tab::create(reopening.key);
    replacement->load_from_browser_ui(reopening.url, Web::Bindings::NavigationHistoryBehavior::Auto, move(reopening.chain));
    replacement->wait_until_at(sites.target);
    replacement->load_from_browser_ui(sites.next);
    replacement->wait_until_at(sites.next);
    EXPECT(replacement->reopenings.is_empty());
}

TEST_CASE(v24_staying_in_an_isolated_container_holds_for_the_site_only)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto isolated = TRY_OR_FAIL(Application::create_container("Isolated"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Fence, true)).id;
    auto tab = Tab::create(isolated);
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    EXPECT(tab->reopenings.is_empty());
    tab->answer("stay"sv);
    tab->wait_until_at(sites.target);
    tab->load_from_browser_ui(sites.next);
    tab->wait_until_at(sites.next);
    EXPECT(tab->reopenings.is_empty());

    tab->load_from_browser_ui(sites.start);
    Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty() || tab->is_at(sites.start); });
    VERIFY(tab->reopenings.size() == 1);
    EXPECT(tab->reopenings[0].url == sites.start);
    EXPECT(tab->reopenings[0].key == SessionKey { DefaultSession {} });
}

TEST_CASE(v12_v24_staying_on_a_subdomain_holds_for_that_host_only)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    TRY_OR_FAIL(Application::set_assignment(MUST(String::formatted("*.site.localhost:{}", *sites.target.port())), sites.container, false));
    auto first = sites.assigned.url("a.site.localhost"sv, "/first"sv);
    auto next = sites.assigned.url("a.site.localhost"sv, "/next"sv);
    auto other = sites.assigned.url("b.site.localhost"sv, "/"sv);

    auto tab = Tab::create();
    tab->load_from_browser_ui(first);
    tab->wait_until_asked();
    tab->answer("stay"sv);
    tab->wait_until_at(first);
    tab->load_from_browser_ui(next);
    tab->wait_until_at(next);

    tab->load_from_browser_ui(other);
    tab->wait_until_asked();
    EXPECT(tab->reopenings.is_empty());
}

TEST_CASE(v12_v24_remembering_holds_for_that_host_only)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    TRY_OR_FAIL(Application::remove_assignment(sites.host_key));
    auto wildcard = MUST(String::formatted("*.site.localhost:{}", *sites.target.port()));
    auto url = sites.assigned.url("a.site.localhost"sv, "/"sv);
    auto exact = *WebView::host_key_for_url(url);
    auto remember_after = [&](auto change) {
        auto tab = Tab::create();
        tab->load_from_browser_ui(url);
        tab->wait_until_asked();
        change();
        tab->answer("assigned"sv, true);
        Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty() || tab->is_at(url); });
        EXPECT_EQ(tab->reopenings.size(), 1u);
    };

    TRY_OR_FAIL(Application::set_assignment(wildcard, sites.container, false));
    remember_after([] {});
    EXPECT_EQ(Application::site_assignments(), (Vector { WebView::SiteAssignment { wildcard, sites.container, false }, WebView::SiteAssignment { exact, sites.container, true } }));

    // Another subdomain still asks.
    auto other = Tab::create();
    other->load_from_browser_ui(sites.assigned.url("b.site.localhost"sv, "/"sv));
    other->wait_until_asked();
    EXPECT(other->reopenings.is_empty());

    // The wildcard is replaced by the exact host while the page is open. It must not come back.
    TRY_OR_FAIL(Application::remove_assignment(exact));
    remember_after([&] {
        MUST(Application::remove_assignment(wildcard));
        MUST(Application::set_assignment(exact, sites.container, false));
    });
    EXPECT_EQ(Application::site_assignments(), (Vector { WebView::SiteAssignment { exact, sites.container, true } }));
}

TEST_CASE(v12_v24_remembering_keeps_the_path)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    TRY_OR_FAIL(Application::remove_assignment(sites.host_key));
    auto wildcard = MUST(String::formatted("*.site.localhost:{}", *sites.target.port()));
    TRY_OR_FAIL(Application::set_assignment(wildcard, sites.container, false, "/team"_string));
    auto url = sites.assigned.url("a.site.localhost"sv, "/team/page?secret=1"sv);

    auto tab = Tab::create();
    tab->load_from_browser_ui(url);
    tab->wait_until_asked();
    // The page names what the user assigned, not the address of the page.
    tab->run_javascript(R"js(
        const shown = setInterval(() => {
            if (document.querySelector("#confirmation").hidden) return;
            clearInterval(shown);
            document.title = document.querySelector("#host").textContent;
        }, 10);
    )js"_string);
    Core::EventLoop::current().spin_until([&] { return tab->title() != "Open in Container"sv; });
    EXPECT(tab->title() == MUST(String::formatted("{}/team", wildcard)));

    tab->answer("assigned"sv, true);
    Core::EventLoop::current().spin_until([&] { return !tab->reopenings.is_empty() || tab->is_at(url); });
    EXPECT_EQ(tab->reopenings.size(), 1u);
    EXPECT_EQ(Application::site_assignments(), (Vector { WebView::SiteAssignment { wildcard, sites.container, false, "/team"_string }, WebView::SiteAssignment { *WebView::host_key_for_url(url), sites.container, true, "/team"_string } }));

    // The rest of the host is still not assigned.
    auto rest = sites.assigned.url("a.site.localhost"sv, "/login"sv);
    auto other = Tab::create();
    other->load_from_browser_ui(rest);
    Core::EventLoop::current().spin_until([&] { return !other->reopenings.is_empty() || other->is_at(rest); });
    EXPECT(other->reopenings.is_empty());
}

TEST_CASE(v12_v24_staying_holds_for_each_container_of_a_host)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    TRY_OR_FAIL(Application::set_assignment(sites.host_key, Application::containers()[1].id, false, "/next"_string));

    auto tab = Tab::create();
    for (auto const& url : { sites.target, sites.next }) {
        tab->load_from_browser_ui(url);
        tab->wait_until_asked();
        tab->answer("stay"sv);
        tab->wait_until_at(url);
    }
    for (auto const& url : { sites.target, sites.next }) {
        tab->load_from_browser_ui(url);
        tab->wait_until_at(url);
    }
    EXPECT(tab->reopenings.is_empty());
}

TEST_CASE(v20_restored_tab_asks_again_and_keeps_its_history)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create();
    tab->load_from_browser_ui(sites.start);
    tab->wait_until_at(sites.start);
    tab->load_from_browser_ui(sites.target);
    auto token = tab->wait_until_asked();
    auto snapshot = tab->session_history_snapshot();

    // A page the user went past is not saved either, and still asks when they come back to it.
    tab->load_from_browser_ui(sites.start);
    tab->wait_until_at(sites.start);
    EXPECT_EQ(tab->saved_urls(), (Vector { sites.start, sites.target, sites.start }));
    tab->traverse_the_history_by_delta(-1);
    EXPECT_EQ(tab->wait_until_asked(), token);
    expect_no_page_is_saved(*tab);

    auto restored = Tab::create();
    TRY_OR_FAIL(restored->restore_session_history_from_snapshot(move(snapshot)));
    EXPECT_NE(restored->wait_until_asked(), token);
    EXPECT_EQ(sites.requests, 0u);
    EXPECT_EQ(restored->saved_urls(), (Vector { sites.start, sites.target }));
    restored->answer("stay"sv);
    restored->wait_until_at(sites.target);
    EXPECT_EQ(restored->history_length(), 2u);
    restored->traverse_the_history_by_delta(-1);
    restored->wait_until_at(sites.start);
    expect_no_page_is_saved(*restored);
}

namespace {

enum class TabKind {
    Live,
    Restored,
    Duplicated,
};

enum class GoesBackBy {
    Button,
    Script,
};

// A tab whose history has a page that was assigned to a container after the tab showed it. The tab is at the page after
// that one, on the same origin or on another one.
struct HistoryWithAssignedPage {
    HistoryWithAssignedPage(TabKind kind, bool same_origin, bool never_ask)
        : page(same_origin ? sites.next : sites.start)
    {
        MUST(Application::remove_assignment(sites.host_key));
        auto source = Tab::create();
        for (auto const& url : { first, sites.target, page, last }) {
            source->load_from_browser_ui(url);
            source->wait_until_at(url);
        }
        source->traverse_the_history_by_delta(-1);
        source->wait_until_at(page);

        // NB: The path keeps the page on the same host in the session it is in.
        MUST(Application::set_assignment(sites.host_key, sites.container, never_ask, "/target"_string));

        if (kind == TabKind::Live) {
            tab = move(source);
        } else {
            tab = Tab::create();
            if (kind == TabKind::Restored)
                MUST(tab->restore_session_history_from_snapshot(source->session_history_snapshot()));
            else
                VERIFY(tab->copy_session_history_from(*source));
            tab->wait_until_at(page);
        }
        tab->on_web_content_crashed = [this](auto) { crashed = true; };
        requests = sites.requests;
    }

    bool wait_until(Function<bool()> condition)
    {
        return Test::spin_until([&] { return crashed || condition(); }) && !crashed;
    }

    void go_back(GoesBackBy by)
    {
        if (by == GoesBackBy::Button)
            tab->traverse_the_history_by_delta(-1);
        else
            tab->run_javascript("history.back();"_string);
    }

    bool goes_to(int delta, URL::URL const& url)
    {
        tab->traverse_the_history_by_delta(delta);
        return wait_until([&] { return tab->is_at(url); }) && page_runs_scripts();
    }

    bool page_runs_scripts()
    {
        auto title = MUST(String::formatted("script {}", ++scripts));
        tab->run_javascript(MUST(String::formatted("document.title = '{}';", title)));
        return wait_until([&] { return tab->title() == title.bytes_as_string_view(); });
    }

    size_t step_index() const { return tab->traversable().session_history().current_used_step_index(); }
    Vector<URL::URL> urls() const { return { first, sites.target, page, last }; }

    Sites sites;
    URL::URL first { sites.other.url("127.0.0.1"sv, "/first"sv) };
    URL::URL page;
    URL::URL last { sites.other.url("127.0.0.1"sv, "/last"sv) };
    OwnPtr<Tab> tab;
    size_t requests { 0 };
    size_t scripts { 0 };
    bool crashed { false };
};

void for_each_way_back(Function<void(TabKind, bool same_origin, GoesBackBy)> const& test)
{
    for (auto kind : { TabKind::Live, TabKind::Restored, TabKind::Duplicated }) {
        for (auto same_origin : { false, true }) {
            for (auto by : { GoesBackBy::Button, GoesBackBy::Script })
                test(kind, same_origin, by);
        }
    }
}

}

TEST_CASE(v20_v24_going_back_to_an_assigned_site_asks_in_its_place_in_the_history)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    for_each_way_back([](auto kind, auto same_origin, auto by) {
        HistoryWithAssignedPage history { kind, same_origin, false };
        auto& tab = *history.tab;
        history.go_back(by);
        EXPECT(history.wait_until([&] { return tab.asks() && tab.title() == "Open in Container"sv; }));
        if (!tab.asks())
            return;
        EXPECT_EQ(history.step_index(), 1u);
        EXPECT_EQ(tab.saved_urls(), history.urls());
        EXPECT(tab.can_navigate_back());
        EXPECT(tab.can_navigate_forward());
        EXPECT_EQ(history.sites.requests, history.requests);

        // The page that the user came from still works, and going back from it leads to the question again.
        EXPECT(history.goes_to(1, history.page));
        EXPECT_EQ(history.step_index(), 2u);
        history.go_back(by);
        EXPECT(history.wait_until([&] { return tab.asks() && tab.title() == "Open in Container"sv; }));

        tab.answer("stay"sv);
        EXPECT(history.wait_until([&] { return tab.is_at(history.sites.target); }));
        EXPECT_EQ(history.step_index(), 1u);
        EXPECT_EQ(tab.saved_urls(), history.urls());
        EXPECT(tab.reopenings.is_empty());
        EXPECT(history.goes_to(1, history.page));
        EXPECT(history.goes_to(1, history.last));
        EXPECT(history.goes_to(-3, history.first));
        EXPECT(history.goes_to(1, history.sites.target));
        expect_no_page_is_saved(tab);
    });
}

TEST_CASE(v24_each_answer_works_after_going_back_to_an_assigned_site)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    for (auto remember : { false, true }) {
        for_each_way_back([&](auto kind, auto same_origin, auto by) {
            HistoryWithAssignedPage history { kind, same_origin, false };
            auto& tab = *history.tab;
            history.go_back(by);
            EXPECT(history.wait_until([&] { return tab.asks(); }));
            if (!tab.asks())
                return;
            tab.answer("assigned"sv, remember);
            EXPECT(history.wait_until([&] { return !tab.reopenings.is_empty(); }));
            EXPECT_EQ(tab.reopenings.size(), 1u);
            if (tab.reopenings.is_empty())
                return;
            EXPECT_EQ(tab.reopenings[0].url, history.sites.target);
            EXPECT(tab.reopenings[0].key == SessionKey { history.sites.container });
            EXPECT_EQ(Application::assignment_for(history.sites.target)->never_ask, remember);
        });
    }
}

// The page stays where the tab is not replaced, as in a window that an extension opened.
TEST_CASE(v24_going_back_to_a_site_that_does_not_ask_reopens_it_and_leaves_the_page)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    for_each_way_back([](auto kind, auto same_origin, auto by) {
        HistoryWithAssignedPage history { kind, same_origin, true };
        auto& tab = *history.tab;
        for (size_t count = 1; count <= 2; ++count) {
            history.go_back(by);
            EXPECT(history.wait_until([&] { return tab.reopenings.size() == count; }));
            EXPECT(history.wait_until([&] { return tab.is_at(history.page) && history.step_index() == 2; }));
            if (history.crashed)
                return;
            EXPECT_EQ(tab.reopenings.last().url, history.sites.target);
            EXPECT(tab.reopenings.last().key == SessionKey { history.sites.container });
            EXPECT(history.page_runs_scripts());
            EXPECT(history.wait_until([&] { return history.step_index() == 2; }));
            EXPECT(tab.can_navigate_back());
            EXPECT(tab.can_navigate_forward());
            EXPECT_EQ(tab.saved_urls(), history.urls());
        }
        EXPECT_EQ(history.sites.requests, history.requests);
        EXPECT(history.goes_to(1, history.last));
        EXPECT(history.goes_to(-1, history.page));
        EXPECT(history.goes_to(-2, history.first));
        EXPECT_EQ(tab.reopenings.size(), 2u);
    });
}

// A reload has no place of its own in the history either.
TEST_CASE(v20_v24_reloading_a_page_that_was_assigned_meanwhile_keeps_the_history)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());

    for (auto never_ask : { false, true }) {
        HistoryWithAssignedPage history { TabKind::Live, true, never_ask };
        auto& tab = *history.tab;
        MUST(Application::set_assignment(history.sites.host_key, history.sites.container, never_ask, "/next"_string));
        tab.reload();
        if (never_ask) {
            EXPECT(history.wait_until([&] { return tab.reopenings.size() == 1 && tab.is_at(history.page); }));
            EXPECT(history.page_runs_scripts());
        } else {
            EXPECT(history.wait_until([&] { return tab.asks(); }));
        }
        EXPECT_EQ(history.step_index(), 2u);
        EXPECT_EQ(tab.saved_urls(), history.urls());
        EXPECT(history.goes_to(1, history.last));
    }
}

namespace {

// Gives the page user input and a beforeunload handler, so that leaving it asks the user.
void make_page_ask_before_unload(HistoryWithAssignedPage& history)
{
    auto& tab = *history.tab;
    tab.run_javascript("onbeforeunload = event => event.preventDefault(); onmousedown = () => document.title = 'clicked'; document.title = 'armed';"_string);
    EXPECT(history.wait_until([&] { return tab.title() == "armed"sv; }));
    tab.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseDown,
        .position = { 10, 10 },
        .screen_position = { 10, 10 },
        .button = Web::UIEvents::MouseButton::Primary,
        .buttons = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
    EXPECT(history.wait_until([&] { return tab.title() == "clicked"sv; }));
}

// Whether the page loads again and works, both when the user and when the page asks for it.
bool page_reloads(HistoryWithAssignedPage& history)
{
    auto& tab = *history.tab;
    auto url = tab.url();
    for (auto by_script : { false, true }) {
        if (!history.page_runs_scripts())
            return false;
        auto title = tab.title();
        if (by_script)
            tab.run_javascript("location.reload();"_string);
        else
            tab.reload();
        if (!history.wait_until([&] { return tab.is_at(url) && tab.title() != title; }))
            return false;
    }
    return history.page_runs_scripts();
}

}

TEST_CASE(v24_leaving_a_page_for_an_assigned_site_asks_once_whether_to_leave)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    enum class Way {
        BackButton,
        BackScript,
        AddressBar,
        Link,
    };
    for (auto way : { Way::BackButton, Way::BackScript, Way::AddressBar, Way::Link }) {
        for (auto same_origin : { false, true }) {
            HistoryWithAssignedPage history { TabKind::Live, same_origin, false };
            auto& tab = *history.tab;
            auto is_load = way == Way::AddressBar || way == Way::Link;
            size_t target_requests = 0;
            history.sites.assigned.on_request = [&](StringView request) {
                if (request.starts_with("GET /target"sv))
                    ++target_requests;
            };
            size_t prompts = 0;
            bool leaves = false;
            tab.on_request_before_unload = [&](auto const&, auto on_complete) {
                ++prompts;
                on_complete(leaves);
            };
            auto go = [&] {
                if (way == Way::AddressBar)
                    tab.load_from_browser_ui(history.sites.target);
                else if (way == Way::Link)
                    tab.run_javascript(MUST(String::formatted("location.href = '{}';", history.sites.target)));
                else
                    history.go_back(way == Way::BackButton ? GoesBackBy::Button : GoesBackBy::Script);
            };

            // The user stays, and nothing has changed for the page.
            make_page_ask_before_unload(history);
            go();
            EXPECT(history.wait_until([&] { return prompts > 0 && !tab.is_loading(); }));
            EXPECT(history.page_runs_scripts());
            EXPECT_EQ(prompts, 1u);
            EXPECT(tab.is_at(history.page));
            EXPECT_EQ(history.step_index(), 2u);
            EXPECT_EQ(tab.saved_urls(), history.urls());
            leaves = true;
            EXPECT(page_reloads(history));
            EXPECT_EQ(history.step_index(), 2u);

            // The user leaves, and has said so for the page that asks about the container too.
            make_page_ask_before_unload(history);
            prompts = 0;
            go();
            EXPECT(history.wait_until([&] { return tab.asks() && tab.title() == "Open in Container"sv; }));
            EXPECT_EQ(prompts, 1u);
            if (is_load) {
                EXPECT_EQ(history.step_index(), 3u);
                EXPECT_EQ(tab.saved_urls(), (Vector { history.first, history.sites.target, history.page, history.sites.target }));
                EXPECT(history.goes_to(-1, history.page));
            } else {
                EXPECT_EQ(history.step_index(), 1u);
                EXPECT_EQ(tab.saved_urls(), history.urls());
                EXPECT(history.goes_to(1, history.page));
            }
            EXPECT_EQ(target_requests, 0u);
        }
    }
}

// A frame of the assigned page has a step of its own, which comes after that of the page.
TEST_CASE(v24_going_back_to_a_step_of_a_frame_asks_at_that_step)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());

    for (auto reloads : { false, true }) {
        Sites sites;
        MUST(Application::remove_assignment(sites.host_key));
        auto tab = Tab::create();
        auto run = [&](StringView script, StringView title) {
            tab->run_javascript(MUST(String::from_utf8(script)));
            EXPECT(Test::spin_until([&] { return tab->title() == title && !tab->is_loading(); }));
        };
        tab->load_from_browser_ui(sites.target);
        tab->wait_until_at(sites.target);
        run("const frame = document.createElement('iframe'); frame.onload = () => { document.title = 'first'; }; frame.src = '/frame'; document.body.append(frame);"sv, "first"sv);
        run("history.pushState(null, '', '/pushed'); const pushed = document.querySelector('iframe'); pushed.onload = () => { document.title = 'second'; }; pushed.contentWindow.location.href = '/other-frame';"sv, "second"sv);
        EXPECT_EQ(tab->history_length(), 3u);
        tab->load_from_browser_ui(sites.start);
        tab->wait_until_at(sites.start);

        auto pushed_url = sites.assigned.url("127.0.0.1"sv, "/pushed"sv);
        if (reloads) {
            tab->traverse_the_history_by_delta(-1);
            tab->wait_until_at(pushed_url);
        }
        MUST(Application::set_assignment(sites.host_key, sites.container, false, "/pushed"_string));
        if (reloads)
            tab->reload();
        else
            tab->traverse_the_history_by_delta(-1);
        EXPECT(Test::spin_until([&] { return tab->asks() && tab->title() == "Open in Container"sv; }));
        EXPECT_EQ(tab->traversable().session_history().current_used_step_index(), 2u);
        // The step before is of the page that asks too, so a view that stays goes past it.
        EXPECT_EQ(tab->delta_from_container_confirmation(), Optional<i32> { reloads ? -2 : 1 });
        tab->traverse_the_history_by_delta(1);
        tab->wait_until_at(sites.start);
    }
}

// The user stops the page that asks before it is there, goes on with the old one, and then has the load made again.
TEST_CASE(v24_loading_a_stopped_question_again_asks_whether_to_leave)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    HistoryWithAssignedPage history { TabKind::Live, false, false };
    auto& tab = *history.tab;
    size_t prompts = 0;
    tab.on_request_before_unload = [&](auto const&, auto on_complete) {
        ++prompts;
        on_complete(true);
    };
    tab.load_from_browser_ui(history.sites.target);
    EXPECT(history.wait_until([&] {
        auto navigation = tab.traversable().uncommitted_navigation();
        return navigation && ContainerConfirmations::token_in(navigation->url).has_value();
    }));
    tab.stop_loading();
    EXPECT(history.wait_until([&] { return tab.is_at(history.page); }));
    make_page_ask_before_unload(history);
    EXPECT_EQ(prompts, 0u);
    tab.reload();
    EXPECT(history.wait_until([&] { return tab.asks() && tab.title() == "Open in Container"sv; }));
    EXPECT_EQ(prompts, 1u);
}

// The first traversal leads to the assigned site and the second one past it.
TEST_CASE(v24_going_back_twice_at_once_passes_an_assigned_site)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    for (auto never_ask : { true, false }) {
        for_each_way_back([&](auto kind, auto same_origin, auto by) {
            HistoryWithAssignedPage history { kind, same_origin, never_ask };
            auto& tab = *history.tab;
            auto go = [&](StringView direction, int delta) {
                if (by == GoesBackBy::Script) {
                    tab.run_javascript(MUST(String::formatted("history.{0}(); history.{0}();", direction)));
                } else {
                    tab.traverse_the_history_by_delta(delta);
                    tab.traverse_the_history_by_delta(delta);
                }
            };

            // NB: A second press of the button changes where the first one leads, so the tab may never reach the site.
            //     Two calls of a script lead to one page after the other.
            auto expect_reopenings = [&](size_t passes) {
                if (!never_ask)
                    EXPECT(tab.reopenings.is_empty());
                else if (by == GoesBackBy::Script)
                    EXPECT_EQ(tab.reopenings.size(), passes);
                else
                    EXPECT(tab.reopenings.size() <= passes);
            };

            go("back"sv, -1);
            EXPECT(history.wait_until([&] { return tab.is_at(history.first); }));
            EXPECT(history.page_runs_scripts());
            EXPECT(tab.is_at(history.first));
            EXPECT_EQ(history.step_index(), 0u);
            expect_reopenings(1);

            go("forward"sv, 1);
            EXPECT(history.wait_until([&] { return tab.is_at(history.page); }));
            EXPECT(history.page_runs_scripts());
            EXPECT(tab.is_at(history.page));
            EXPECT_EQ(history.step_index(), 2u);
            expect_reopenings(2);
            EXPECT_EQ(tab.saved_urls(), history.urls());
            EXPECT(history.goes_to(1, history.last));
        });
    }
}

namespace {

// An extension that cancels every request for the page /target, and tells the server of each one.
NonnullRefPtr<WebView::Extension> load_extension_that_cancels_the_target(Application& app, Test::TemporaryDirectory const& directory, URL::URL const& report_url)
{
    auto write_file = [&](StringView name, StringView contents) {
        auto file = MUST(Core::File::open(directory.path().append(name).string(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        MUST(file->write_until_depleted(contents.bytes()));
    };
    write_file("manifest.json"sv, R"json({
        "manifest_version": 2,
        "name": "Cancels a page",
        "version": "1.0",
        "permissions": ["webRequest", "webRequestBlocking", "<all_urls>"],
        "background": { "scripts": ["background.js"] }
    })json"sv);
    write_file("background.js"sv, MUST(String::formatted(R"js(browser.webRequest.onBeforeRequest.addListener(({{ url }}) => {{
        if (new URL(url).pathname !== "/target")
            return {{}};
        fetch("{}");
        return {{ cancel: true }};
    }}, {{ urls: ["<all_urls>"], types: ["main_frame"] }}, ["blocking"]);)js",
                                      report_url)));
    auto extension = MUST(app.load_extension_with_new_id_for_testing(directory.path().string()));
    Core::EventLoop::current().spin_until([&] {
        auto* background_page = extension->background_page();
        return background_page && background_page->has_finished_loading();
    });
    return extension;
}

}

TEST_CASE(traversal_that_an_extension_cancels_leaves_the_page_and_its_history)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv, 240 };
    auto app = TRY_OR_FAIL(environment.create_application());

    for_each_way_back([&](auto kind, auto same_origin, auto by) {
        HistoryWithAssignedPage history { kind, same_origin, false };
        auto& tab = *history.tab;
        MUST(Application::remove_assignment(history.sites.host_key, "/target"_string));
        size_t canceled = 0;
        history.sites.other.on_request = [&](StringView request) {
            if (request.starts_with("GET /canceled "sv))
                ++canceled;
        };
        Test::TemporaryDirectory directory { "TestContainerConfirmation"sv };
        auto extension = load_extension_that_cancels_the_target(*app, directory, history.sites.other.url("127.0.0.1"sv, "/canceled"sv));
        ScopeGuard unload = [&] { MUST(app->unload_extension(extension->id())); };

        history.go_back(by);
        EXPECT(history.wait_until([&] { return canceled == 1 && !tab.is_loading(); }));
        EXPECT(tab.is_at(history.page));
        EXPECT(page_reloads(history));
        EXPECT_EQ(history.step_index(), 2u);
        EXPECT_EQ(tab.saved_urls(), history.urls());
        EXPECT(tab.can_navigate_back());
        EXPECT(tab.can_navigate_forward());
        EXPECT(history.goes_to(1, history.last));
        EXPECT(history.goes_to(-1, history.page));
        EXPECT(history.goes_to(-2, history.first));

        // Going forward to it is no different.
        canceled = 0;
        if (by == GoesBackBy::Button)
            tab.traverse_the_history_by_delta(1);
        else
            tab.run_javascript("history.forward();"_string);
        EXPECT(history.wait_until([&] { return canceled == 1 && !tab.is_loading(); }));
        EXPECT(tab.is_at(history.first));
        EXPECT(page_reloads(history));
        EXPECT_EQ(history.step_index(), 0u);
        EXPECT(!tab.can_navigate_back());
        EXPECT(history.goes_to(2, history.page));

        // A page that the tab loads instead of a canceled one takes the place of the page that is shown.
        canceled = 0;
        history.go_back(by);
        EXPECT(history.wait_until([&] { return canceled == 1 && !tab.is_loading(); }));
        auto replacement = history.sites.other.url("127.0.0.1"sv, "/replacement"sv);
        tab.run_javascript(MUST(String::formatted("location.replace('{}');", replacement)));
        EXPECT(history.wait_until([&] { return tab.is_at(replacement); }));
        EXPECT_EQ(tab.saved_urls(), (Vector { history.first, history.sites.target, replacement, history.last }));
        EXPECT_EQ(history.step_index(), 2u);
    });
}

// The tab shows its initial about:blank, which its history does not hold.
TEST_CASE(restored_tab_whose_page_an_extension_cancels_loads_another_one_in_its_place)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    HistoryWithAssignedPage history { TabKind::Live, false, false };
    MUST(Application::remove_assignment(history.sites.host_key, "/target"_string));
    EXPECT(history.goes_to(-1, history.sites.target));
    auto snapshot = history.tab->session_history_snapshot();

    size_t canceled = 0;
    history.sites.other.on_request = [&](StringView request) {
        if (request.starts_with("GET /canceled "sv))
            ++canceled;
    };
    Test::TemporaryDirectory directory { "TestContainerConfirmation"sv };
    auto extension = load_extension_that_cancels_the_target(*app, directory, history.sites.other.url("127.0.0.1"sv, "/canceled"sv));
    history.tab = Tab::create();
    auto& tab = *history.tab;
    TRY_OR_FAIL(tab.restore_session_history_from_snapshot(move(snapshot)));
    EXPECT(history.wait_until([&] { return canceled == 1 && !tab.is_loading(); }));
    EXPECT_EQ(tab.saved_urls(), history.urls());
    EXPECT_EQ(history.step_index(), 1u);

    tab.load_from_browser_ui(history.last);
    EXPECT(history.wait_until([&] { return tab.is_at(history.last); }));
    EXPECT_EQ(tab.saved_urls(), (Vector { history.first, history.last, history.page, history.last }));
    EXPECT(history.goes_to(1, history.page));
    EXPECT(history.goes_to(-2, history.first));
}

TEST_CASE(v24_answer_follows_the_assignment_as_it_is_now)
{
    Test::HeadlessTestEnvironment environment { "TestContainerConfirmation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Sites sites;
    auto tab = Tab::create();
    tab->load_from_browser_ui(sites.target);
    tab->wait_until_asked();
    TRY_OR_FAIL(Application::remove_assignment(sites.host_key));
    tab->answer("assigned"sv, true);
    tab->wait_until_at(sites.target);
    EXPECT(tab->reopenings.is_empty());
    EXPECT(!Application::assignment_for(sites.target).has_value());
}
