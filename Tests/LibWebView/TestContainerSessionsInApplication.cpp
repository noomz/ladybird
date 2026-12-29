/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/AnyOf.h>
#include <AK/LexicalPath.h>
#include <AK/TemporaryChange.h>
#include <AK/Utf16String.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/Cookie/ParsedCookie.h>
#include <LibHTTP/HSTS/ParsedHSTSPolicy.h>
#include <LibRequests/RequestClient.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerExtensionOrigins.h>
#include <LibWebView/ContainerRegistry.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Extension.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/ImageDecoderControlClient.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/ProcessSnapshot.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/ServiceWorkerRegistry.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/Settings.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    Function<void(ContainerTabs const&, bool)> on_close_tabs;
    HashMap<u64, WebView::ContainerId> unloaded_tabs;

    virtual CloseTabs close_tabs_in_ui(bool keep_for_reopening) override
    {
        return [this, keep_for_reopening](ContainerTabs tabs, Function<void()> done) {
            if (on_close_tabs)
                on_close_tabs(tabs, keep_for_reopening);
            done();
        };
    }

    virtual Vector<u64> unloaded_tab_ids(WebView::ContainerId const& id) const override
    {
        Vector<u64> tab_ids;
        for (auto const& [tab_id, container_id] : unloaded_tabs) {
            if (container_id == id)
                tab_ids.append(tab_id);
        }
        return tab_ids;
    }
};

// NB: A view that opens no page, so that what it says of its session does not depend on the process its page would get.
class ViewWithoutPage final : public WebView::HeadlessWebView {
public:
    static ErrorOr<NonnullOwnPtr<ViewWithoutPage>> create(Core::AnonymousBuffer theme, WebView::SessionKey const& key)
    {
        auto session = TRY(WebView::Application::session_for_new_view(key));
        return adopt_own(*new ViewWithoutPage(move(theme), move(session)));
    }

private:
    ViewWithoutPage(Core::AnonymousBuffer theme, WebView::ViewSession session)
        : HeadlessWebView(move(theme), { 800, 600 }, move(session))
    {
    }
};

ErrorOr<Core::AnonymousBuffer> load_test_theme()
{
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    return Gfx::load_system_theme(theme_path.string());
}

}

// NB: A headless run disables the database, so the container sessions here keep their data in memory. Where a
//     container keeps its data on disk is tested in TestContainerSessions.
TEST_CASE(v26_application_session_for_follows_the_session_key)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    auto default_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::DefaultSession {}));
    EXPECT_EQ(default_session.ptr(), &WebView::Application::default_session());

    auto private_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::PrivateSession {}));
    EXPECT(private_session->is_private() == WebView::IsPrivate::Yes);

    auto const& containers = WebView::Application::containers();
    EXPECT_EQ(containers.size(), 4u);
    auto first_key = WebView::SessionKey { containers[0].id };
    auto container_session = TRY_OR_FAIL(WebView::Application::session_for(first_key));
    auto container_session_again = TRY_OR_FAIL(WebView::Application::session_for(first_key));
    auto other_container_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::SessionKey { containers[1].id }));

    EXPECT_EQ(container_session.ptr(), container_session_again.ptr());
    EXPECT_NE(container_session.ptr(), default_session.ptr());
    EXPECT_NE(container_session.ptr(), private_session.ptr());
    EXPECT_NE(container_session.ptr(), other_container_session.ptr());
    EXPECT(container_session->is_private() == WebView::IsPrivate::No);
    EXPECT(container_session->permission_manager);

    auto unknown_id = WebView::ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv).release_value();
    EXPECT(WebView::Application::session_for(WebView::SessionKey { unknown_id }).is_error());

    // NB: The application is torn down while the container sessions are alive.
}

TEST_CASE(v5_view_browses_in_the_session_of_its_key)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto const& containers = WebView::Application::containers();

    WebView::SessionKey const keys[] = { WebView::DefaultSession {}, WebView::PrivateSession {}, containers[0].id, containers[1].id };
    for (auto const& key : keys) {
        auto view = TRY_OR_FAIL(ViewWithoutPage::create(theme, key));
        EXPECT(view->session_key() == key);
        EXPECT_EQ(&view->session(), TRY_OR_FAIL(WebView::Application::session_for(key)).ptr());
        EXPECT(view->is_private() == WebView::is_private(key));
    }

    auto first = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[0].id));
    auto second = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[1].id));
    EXPECT_NE(&first->session(), &second->session());
    EXPECT_NE(&first->session(), &WebView::Application::default_session());
}

TEST_CASE(v26_view_of_unknown_container_fails_without_falling_back)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());

    auto unknown_id = WebView::ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv).release_value();
    EXPECT(WebView::Application::session_for_new_view(unknown_id).is_error());
    EXPECT(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, unknown_id).is_error());
}

TEST_CASE(v10_private_page_cannot_list_or_change_containers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto original = WebView::Application::containers();
    auto view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, WebView::PrivateSession {}));
    auto url = URL::Parser::basic_parse("about:containers"sv).release_value();
    bool loaded = false;
    bool timed_out = false;
    Utf16String title;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
    timeout->start();
    view->on_load_finish = [&](auto const& loaded_url) { loaded = loaded_url == url; };
    view->on_title_change = [&](Utf16String const& new_title) { title = new_title; };
    view->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loaded || timed_out; });
    VERIFY(loaded);

    // Send writes directly, then wait for the next read on the same connection.
    auto session = TRY_OR_FAIL(WebView::Application::session_for(original[0].id));
    auto origin = URL::Parser::basic_parse("https://example.com"sv)->origin();
    auto camera = Web::Permissions::PermissionName::Camera;
    session->permission_manager->set_decision(camera, origin, WebView::PermissionDecision::Block);
    view->run_javascript(MUST(String::formatted("window.testId = '{}';", original[0].id.to_string())));
    view->run_javascript(R"js(
        ladybird.sendMessage("saveContainer", { name: "Private", color: "blue", icon: "cart", is_isolated: false });
        ladybird.sendMessage("addContainerSite", { id: window.testId, host_key: "example.com", never_ask: true });
        ladybird.sendMessage("loadContainerPermissions", { id: window.testId });
        ladybird.sendMessage("revokeContainerPermission", { id: window.testId, origin: "https://example.com", name: "camera" });
        for (const remove of [false, true]) {
            ladybird.sendMessage("prepareContainerAction", { id: window.testId, remove });
            ladybird.sendMessage("confirmContainerAction", { id: window.testId, remove });
        }
        document.addEventListener("WebUIMessage", event => {
            if (event.detail.name === "containersUnavailable" || event.detail.name === "loadContainers")
                document.title = event.detail.name;
        });
        ladybird.sendMessage("loadContainers");
    )js"_string);
    Core::EventLoop::current().spin_until([&] { return timed_out || title == "containersUnavailable"sv || title == "loadContainers"sv; });
    EXPECT(title == "containersUnavailable"sv);
    EXPECT_EQ(WebView::Application::containers(), original);
    EXPECT(WebView::Application::site_assignments().is_empty());
    EXPECT(session->permission_manager->site_permission(camera, origin).decision == WebView::PermissionDecision::Block);
}

TEST_CASE(v19_container_permissions_list_and_revoke_only_the_selected_sessions_decision)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto containers = WebView::Application::containers();
    auto first = TRY_OR_FAIL(WebView::Application::session_for(containers[0].id));
    auto other = TRY_OR_FAIL(WebView::Application::session_for(containers[1].id));
    auto& ordinary = *WebView::Application::default_session().permission_manager;
    auto origin = URL::Parser::basic_parse("https://example.com:8443"sv)->origin();
    auto camera = Web::Permissions::PermissionName::Camera;
    auto microphone = Web::Permissions::PermissionName::Microphone;
    ordinary.set_decision(camera, origin, WebView::PermissionDecision::Block);
    other->permission_manager->set_decision(camera, origin, WebView::PermissionDecision::Allow);
    first->permission_manager->set_decision(camera, origin, WebView::PermissionDecision::AllowOnce);
    first->permission_manager->set_decision(microphone, origin, WebView::PermissionDecision::Block);

    auto theme = TRY_OR_FAIL(load_test_theme());
    auto view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, WebView::DefaultSession {}));
    auto url = URL::Parser::basic_parse("about:containers"sv).release_value();
    bool loaded = false;
    bool timed_out = false;
    Utf16String title;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
    timeout->start();
    view->on_load_finish = [&](auto const& loaded_url) { loaded = loaded_url == url; };
    view->on_title_change = [&](Utf16String const& new_title) { title = new_title; };
    view->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loaded || timed_out; });
    VERIFY(loaded);
    view->run_javascript(R"js(
        let opened = false;
        let checkedOther = false;
        document.addEventListener("WebUIMessage", ({ detail: { name, data } }) => {
            if (name === "loadContainers" && !opened) {
                opened = true;
                document.querySelector(".sites").click();
            } else if (name === "containerPermissions" && !checkedOther) {
                const rows = document.querySelectorAll("#permissions li");
                if (rows.length !== 2 || !rows[0].textContent.includes("https://example.com:8443") ||
                    !rows[0].textContent.includes("Camera · Allowed once") || !rows[1].textContent.includes("Microphone · Blocked")) {
                    document.title = "failed";
                    return;
                }
                const id = document.querySelectorAll(".row")[1].dataset.id;
                ladybird.sendMessage("revokeContainerPermission", { id, origin: "https://example.com:8443", name: "camera" });
            } else if (name === "containerPermissionRevoked") {
                if (!checkedOther && !data) {
                    checkedOther = true;
                    document.querySelector("#permissions button").click();
                } else {
                    const rows = document.querySelectorAll("#permissions li");
                    document.title = checkedOther && data && rows.length === 1 && rows[0].textContent.includes("Microphone") ? "done" : "failed";
                }
            }
        });
        ladybird.sendMessage("loadContainers");
    )js"_string);
    Core::EventLoop::current().spin_until([&] { return timed_out || title == "done"sv || title == "failed"sv; });
    EXPECT(title == "done"sv);
    EXPECT(!first->permission_manager->site_permission(camera, origin).decision.has_value());
    EXPECT(first->permission_manager->site_permission(microphone, origin).decision == WebView::PermissionDecision::Block);
    EXPECT(other->permission_manager->site_permission(camera, origin).decision == WebView::PermissionDecision::Allow);
    EXPECT(ordinary.site_permission(camera, origin).decision == WebView::PermissionDecision::Block);

    // The Settings page should still list only the ordinary session's block.
    url = URL::Parser::basic_parse("about:settings"sv).release_value();
    loaded = false;
    view->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loaded || timed_out; });
    VERIFY(loaded);
    view->run_javascript(R"js(
        document.addEventListener("WebUIMessage", ({ detail: { name, data } }) => {
            if (name !== "loadSettings" || !data.siteSettings) return;
            const { camera, microphone } = data.siteSettings;
            const sites = camera.siteFilters;
            document.title = sites.length === 1 && sites[0].filter === "https://example.com:8443" &&
                sites[0].policy === "block" && !microphone.siteFilters.length ? "ordinary" : "unexpected";
        });
        ladybird.sendMessage("loadCurrentSettings");
    )js"_string);
    Core::EventLoop::current().spin_until([&] { return timed_out || title == "ordinary"sv || title == "unexpected"sv; });
    EXPECT(title == "ordinary"sv);
}

TEST_CASE(v6_pages_and_child_frames_of_a_tab_stay_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html>frame"sv }; } };

    WebView::SessionKey const keys[] = { WebView::Application::containers()[0].id, WebView::PrivateSession {} };
    for (auto const& key : keys) {
        auto view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, key));
        EXPECT_EQ(&view->page().client().session(), &view->session());
        EXPECT_NE(&view->page().client().session(), &WebView::Application::default_session());

        size_t loads_finished = 0;
        bool crashed = false;
        Utf16String title;
        view->on_load_finish = [&](auto const&) { ++loads_finished; };
        view->on_web_content_crashed = [&](auto) { crashed = true; };
        view->on_title_change = [&](Utf16String const& new_title) { title = new_title; };
        Core::EventLoop::current().spin_until([&] { return loads_finished >= 1; });

        // NB: No process hosts the frame's site yet, so the frame gets a process launched for it.
        view->run_javascript(MUST(String::formatted(R"js(
            const frame = document.createElement("iframe");
            frame.onload = () => (document.title = "loaded");
            frame.src = "{}";
            document.body.append(frame);
        )js",
            server.url("127.0.0.1"sv, "/frame"sv))));
        Core::EventLoop::current().spin_until([&] { return crashed || title == "loaded"sv; });
        EXPECT(!crashed);

        auto& traversable = view->traversable();
        VERIFY(traversable.children().size() == 1);
        EXPECT(!view->page().hosts_active_document_of(*traversable.children().first()));

        size_t hosting_pages = 0;
        traversable.for_each_hosting_page([&](WebView::WebContentPage& page) {
            ++hosting_pages;
            EXPECT_EQ(&page.client().session(), &view->session());
        });
        EXPECT(hosting_pages >= 2);
    }
}

// The Task Manager tells the rows of one site apart by the session that each process names.
TEST_CASE(v7_process_snapshots_name_the_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto const& containers = WebView::Application::containers();
    auto site = "https://example.com"_utf16;

    WebView::SessionKey const keys[] = { WebView::DefaultSession {}, WebView::PrivateSession {}, containers[0].id, containers[1].id };
    for (auto const& key : keys) {
        auto view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, key));
        auto page_child_id = view->page().client().child_id();
        (void)TRY_OR_FAIL(WebView::Application::request_server_manager().instance_for_site(view->session(), site));
        auto image_decoder = TRY_OR_FAIL(WebView::launch_image_decoder_process(page_child_id, view->is_private(), site));

        auto snapshots = WebView::process_snapshots(WebView::Application::process_manager());
        auto count = [&](auto const& matches) {
            size_t matching = 0;
            for (auto const& snapshot : snapshots) {
                if (snapshot.session_key == key && matches(snapshot))
                    ++matching;
            }
            return matching;
        };
        EXPECT_EQ(count([&](auto const& snapshot) { return snapshot.child_id == page_child_id; }), 1u);
        EXPECT_EQ(count([&](auto const& snapshot) { return snapshot.type == WebView::ProcessType::RequestServer && snapshot.site_url == URL::Parser::basic_parse(site); }), 1u);
        EXPECT_EQ(count([&](auto const& snapshot) { return snapshot.type == WebView::ProcessType::ImageDecoder && snapshot.owner_child_id == page_child_id && snapshot.site_url.has_value(); }), 1u);
    }
}

TEST_CASE(v6_request_server_client_of_the_ui_follows_the_session_key)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    auto key = WebView::SessionKey { WebView::Application::containers()[0].id };
    auto client = TRY_OR_FAIL(WebView::Application::request_server_client(*TRY_OR_FAIL(WebView::Application::session_for(key))));
    auto client_id = client->send_sync<Messages::RequestServer::GetClientId>()->client_id();
    EXPECT_EQ(app->session_for_request_server_client(client_id).ptr(), TRY_OR_FAIL(WebView::Application::session_for(key)).ptr());

    auto unknown_id = WebView::ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv).release_value();
    EXPECT(WebView::Application::session_for(unknown_id).is_error());
}

TEST_CASE(v19_clear_browsing_data_reaches_container_sessions)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto const& containers = WebView::Application::containers();
    auto url = URL::Parser::basic_parse("https://clear.example.test/"sv).release_value();
    auto storage_key = "https://clear.example.test"_string;

    WebView::SessionKey const keys[] = { WebView::DefaultSession {}, WebView::PrivateSession {}, containers[0].id, containers[1].id };
    Vector<NonnullRefPtr<WebView::BrowsingSession>> sessions;
    for (auto const& key : keys)
        sessions.append(TRY_OR_FAIL(WebView::Application::session_for(key)));

    auto holds_data = [&](WebView::BrowsingSession& session) {
        return !session.cookie_jar->get_all_cookies().is_empty()
            || session.storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16).has_value()
            || session.authentication_store.authorization_for_url("https://example.test"_utf16, url).has_value();
    };
    for (auto& session : sessions) {
        auto cookie = HTTP::Cookie::parse_cookie(url, "marker=set; Max-Age=3600"sv).release_value();
        session->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
        session->storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16, "set"_utf16);
        session->authentication_store.set_credentials("https://example.test"_utf16, url, "realm"sv, { "user"sv, "password"sv });
        EXPECT(holds_data(*session));
    }

    auto cleared = false;
    app->clear_browsing_data({ .delete_site_data = WebView::Application::ClearBrowsingDataOptions::Delete::Yes })->when_resolved([&](Empty) { cleared = true; });
    Core::EventLoop::current().spin_until([&] { return cleared; });

    for (auto& session : sessions)
        EXPECT(!holds_data(*session));
}

TEST_CASE(v19_container_session_follows_global_permission_defaults)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto const& containers = WebView::Application::containers();
    auto camera = Web::Permissions::PermissionName::Camera;

    // A container session that exists when the setting changes follows the change.
    auto existing = TRY_OR_FAIL(WebView::Application::session_for(containers[0].id));
    EXPECT(existing->permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Prompt);
    app->settings().apply_changes(R"({"camera":{"policy":"block"}})"sv);
    EXPECT(WebView::Application::default_session().permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Denied);
    EXPECT(existing->permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Denied);

    // A container session created after the change starts with it.
    auto created_later = TRY_OR_FAIL(WebView::Application::session_for(containers[1].id));
    EXPECT(created_later->permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Denied);

    app->settings().apply_changes(R"({"camera":{"policy":"ask"}})"sv);
    EXPECT(existing->permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Prompt);
    EXPECT(created_later->permission_manager->global_default(camera) == Web::Permissions::EffectiveState::Prompt);
}

TEST_CASE(v19_permission_expiry_runs_in_container_sessions)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto session = TRY_OR_FAIL(WebView::Application::session_for(WebView::Application::containers()[0].id));
    auto& manager = *session->permission_manager;
    auto origin = URL::Parser::basic_parse("https://expiry.example.test/"sv)->origin();
    auto geolocation = Web::Permissions::PermissionName::Geolocation;

    // NB: Most of the 16 hours that a one-time grant lasts at most pass at once, so that it ends a moment from now. The
    //     browser looks for the next deadline when a decision is made, not when time passes for a test.
    manager.set_decision(geolocation, origin, WebView::PermissionDecision::AllowOnce);
    manager.age_origin_for_testing(origin, AK::Duration::from_seconds(16 * 60 * 60) - AK::Duration::from_milliseconds(100));
    manager.set_decision(geolocation, URL::Parser::basic_parse("https://other.example.test/"sv)->origin(), WebView::PermissionDecision::Allow);
    EXPECT(manager.site_permission(geolocation, origin).decision == WebView::PermissionDecision::AllowOnce);

    // NB: Should the browser never expire the container's grants, this timer ends the wait.
    auto gave_up = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { gave_up = true; });
    timeout->start();
    Core::EventLoop::current().spin_until([&] { return gave_up || !manager.site_permission(geolocation, origin).decision.has_value(); });
    EXPECT(!gave_up);
}

namespace {

// NB: Unlike a headless run, this one keeps the profile's data on disk, so a container can have data that the
//     application has not loaded.
class PersistentTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(PersistentTestApplication)

public:
    explicit PersistentTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

private:
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::No;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }
};

u64 estimate_site_data_size(WebView::Application& app)
{
    Optional<u64> size;
    app.estimate_browsing_data_size_accessed_since(UnixDateTime::earliest())->when_resolved([&](WebView::Application::BrowsingDataSizes sizes) { size = sizes.total_site_data_size; });
    Core::EventLoop::current().spin_until([&] { return size.has_value(); });
    return *size;
}

}

TEST_CASE(v19_clearing_reaches_container_that_the_application_has_not_loaded)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto const& paths = app->profile().paths();
    auto const& containers = WebView::Application::containers();
    auto url = URL::Parser::basic_parse("https://dormant.example.test/"sv).release_value();
    auto empty_profile_size = estimate_site_data_size(*app);

    // NB: A test runs on a temporary profile of its own, so the data that an earlier run of the browser left in a
    //     container is written to the container's directory here, without the application loading the container.
    auto leave_cookie_in = [&](WebView::ContainerId const& container_id) {
        WebView::ContainerSessions earlier_run {
            WebView::ContainerRegistry::load(paths.config),
            paths.data,
            { .disable_sql_database = WebView::DisableSQLDatabase::No, .might_share_profile = true, .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard },
        };
        auto session = MUST(earlier_run.session_for(container_id));
        auto cookie = HTTP::Cookie::parse_cookie(url, "marker=set; Max-Age=3600"sv).release_value();
        session->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    };

    // The estimate counts the data of one container, and the clearing then reaches the data of another, as each
    // loads the containers it finds on disk.
    leave_cookie_in(containers[1].id);
    EXPECT(estimate_site_data_size(*app) > empty_profile_size);

    leave_cookie_in(containers[0].id);
    auto cleared = false;
    app->clear_browsing_data({ .delete_site_data = WebView::Application::ClearBrowsingDataOptions::Delete::Yes })->when_resolved([&](Empty) { cleared = true; });
    Core::EventLoop::current().spin_until([&] { return cleared; });

    auto session = TRY_OR_FAIL(WebView::Application::session_for(containers[0].id));
    EXPECT(session->cookie_jar->get_all_cookies().is_empty());
}

namespace {

// NB: Unlike a headless run, which may share its profile with a browser already running, this one has the profile to
//     itself, so it clears the data of a container right away.
class ExclusiveTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(ExclusiveTestApplication)

public:
    explicit ExclusiveTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

private:
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::No;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }
};

// Leaves the containers as an earlier run of the browser would, with a site in the first one, and in the second one a
// directory without any data of the site, which no session of the application has loaded.
void leave_data_in_dormant_containers(WebView::Profile const& profile, URL::Origin const& origin)
{
    WebView::ContainerSessions earlier_run {
        WebView::ContainerRegistry::load(profile.paths().config),
        profile.paths().data,
        { .disable_sql_database = WebView::DisableSQLDatabase::No, .might_share_profile = true, .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard },
    };
    auto containers = earlier_run.registry().containers();
    auto session = MUST(earlier_run.session_for(containers[0].id));
    session->storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, origin.serialize(), "marker"_utf16, "set"_utf16);
    (void)MUST(earlier_run.session_for(containers[1].id));
}

// Whether the first container still has the data that leave_data_in_dormant_containers() left. The others are to have
// gained nothing on disk.
bool dormant_container_has_data(WebView::Profile const& profile, URL::Origin const& origin)
{
    auto const& data = profile.paths().data;
    auto containers = WebView::Application::containers();
    EXPECT(!FileSystem::exists(LexicalPath::join(WebView::ContainerSessions::container_directory(data, containers[1].id), "Cache"sv).string()));
    EXPECT(!FileSystem::exists(WebView::ContainerSessions::container_directory(data, containers[2].id)));
    auto session = MUST(WebView::Application::session_for(containers[0].id));
    return session->storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, origin.serialize(), "marker"_utf16).has_value();
}

constexpr auto forgotten_extension_url = "moz-extension://6f0c1c9e-6d0a-4c55-9c4f-0f6e5f6d7a11/"sv;
constexpr auto forgotten_extension_without_data = "moz-extension://0c8b2c0e-1f4e-4a53-8a52-3a3f0b1d2c33"sv;

// What an earlier run listed as the extensions whose data a container may hold, if it kept a complete list.
Optional<Vector<String>> s_listed_extension_origins;

WebView::ContainerExtensionOrigins extension_origins_of(WebView::Profile const& profile)
{
    return WebView::ContainerExtensionOrigins { LexicalPath::join(profile.paths().data, "Extensions"sv, "ContainerExtensionOrigins.json"sv).string() };
}

// A browser that owns its profile, where an extension that is gone left data in a container before the start.
class ProfileOwnerTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(ProfileOwnerTestApplication)

public:
    explicit ProfileOwnerTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

private:
    virtual bool should_coordinate_browser_process() const override { return true; }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::No;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }

    // NB: This runs once the profile and its containers are there, and before the extensions are looked at.
    virtual void create_platform_actions() override
    {
        // NB: Without the list of UUIDs, no data is taken for that of an extension that is gone.
        auto extensions_directory = LexicalPath::join(profile().paths().data, "Extensions"sv).string();
        MUST(Core::Directory::create(extensions_directory, Core::Directory::CreateDirectories::Yes));
        auto uuids = MUST(Core::File::open(LexicalPath::join(extensions_directory, "ExtensionUUIDs.json"sv).string(), Core::File::OpenMode::Write));
        MUST(uuids->write_until_depleted("{}"sv));

        for (auto url : { forgotten_extension_url, "https://site.example.test/"sv })
            leave_data_in_dormant_containers(profile(), URL::Parser::basic_parse(url)->origin());

        if (s_listed_extension_origins.has_value())
            MUST(extension_origins_of(profile()).did_scan_containers(*s_listed_extension_origins, {}));
    }
};

ErrorOr<WebView::ClearContainerDataResult> clear_container_data(WebView::Application& app, WebView::ContainerId const& id)
{
    Optional<WebView::ClearContainerDataResult> result;
    auto rejected = false;
    app.clear_container_data(id)
        ->when_resolved([&](WebView::ClearContainerDataResult cleared) { result = cleared; })
        .when_rejected([&](Error&) { rejected = true; });
    Core::EventLoop::current().spin_until([&] { return rejected || result.has_value(); });
    if (rejected)
        return Error::from_string_literal("Clearing the data of the container failed");
    return *result;
}

constexpr auto clear_host = "clear.example.test"sv;

constexpr size_t DATA_KIND_COUNT = 6;

void put_data_in(WebView::BrowsingSession& session)
{
    auto url = URL::Parser::basic_parse("https://clear.example.test/"sv).release_value();
    auto cookie = HTTP::Cookie::parse_cookie(url, "marker=set; Max-Age=3600"sv).release_value();
    session.cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    session.storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://clear.example.test"_string, "marker"_utf16, "set"_utf16);
    session.hsts_store->store_policy(MUST(String::from_utf8(clear_host)), HTTP::HSTS::ParsedHSTSPolicy { AK::Duration::from_seconds(3600), false });
    session.authentication_store.set_credentials("https://example.test"_utf16, url, "realm"sv, { "user"sv, "password"sv });
    session.permission_manager->set_decision(Web::Permissions::PermissionName::Camera, url.origin(), WebView::PermissionDecision::Allow);
    session.trusted_certificates.append({ .host = clear_host, .port = 443, .fingerprint = "fingerprint", .errors = Requests::CertificateError::None, .error_details = {} });
}

// Each kind of data that put_data_in() leaves, so that a failure names what was not cleared.
Vector<StringView> data_left_in(WebView::BrowsingSession& session)
{
    auto url = URL::Parser::basic_parse("https://clear.example.test/"sv).release_value();
    Vector<StringView> kinds;
    if (!session.cookie_jar->get_all_cookies().is_empty())
        kinds.append("cookie"sv);
    if (session.storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://clear.example.test"_string, "marker"_utf16).has_value())
        kinds.append("localStorage"sv);
    if (session.hsts_store->is_known_hsts_host(clear_host))
        kinds.append("HSTS"sv);
    if (session.authentication_store.authorization_for_url("https://example.test"_utf16, url).has_value())
        kinds.append("HTTP authentication"sv);
    if (session.permission_manager->site_permission(Web::Permissions::PermissionName::Camera, url.origin()).decision.has_value())
        kinds.append("permission"sv);
    if (!session.trusted_certificates.is_empty())
        kinds.append("certificate exception"sv);
    return kinds;
}

}

TEST_CASE(v19_removed_extension_leaves_no_data_in_dormant_containers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto directory = TRY_OR_FAIL(FileSystem::real_path("../LibWeb/Extensions/action"sv));
    auto extension = MUST(app->load_extension(directory));
    auto origin = extension->base_url().origin();
    leave_data_in_dormant_containers(app->profile(), origin);

    (void)MUST(app->forget_extension_and_load_again_for_testing(extension->id()));
    EXPECT(!dormant_container_has_data(app->profile(), origin));
}

TEST_CASE(v19_start_clears_what_a_forgotten_extension_left_in_dormant_containers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ProfileOwnerTestApplication>());
    EXPECT(!dormant_container_has_data(app->profile(), URL::Parser::basic_parse(forgotten_extension_url)->origin()));
    // The data of a site stays.
    EXPECT(dormant_container_has_data(app->profile(), URL::Parser::basic_parse("https://site.example.test/"sv)->origin()));

    // The list is complete from now on. It keeps the extension until a later start has seen that its data is gone.
    EXPECT_EQ(extension_origins_of(app->profile()).complete_list(), (Vector { URL::Parser::basic_parse(forgotten_extension_url)->origin().serialize() }));
}

TEST_CASE(v19_clear_browsing_data_gives_an_error_for_containers_out_of_reach)
{
    auto site_origin = URL::Parser::basic_parse("https://site.example.test/"sv)->origin();
    for (auto becomes_unreadable : { false, true }) {
        Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
        auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
        leave_data_in_dormant_containers(app->profile(), site_origin);
        auto& default_storage = *WebView::Application::default_session().storage_jar;
        default_storage.set_item(WebView::StorageEndpointType::LocalStorage, site_origin.serialize(), "marker"_utf16, "set"_utf16);

        if (becomes_unreadable) {
            auto file = MUST(Core::File::open(LexicalPath::join(app->profile().paths().config, "Containers.json"sv).string(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
            MUST(file->write_until_depleted("{"sv));
            file->close();
            EXPECT(WebView::Application::create_container("New"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Circle, false).is_error());
            EXPECT(WebView::Application::containers_are_read_only());
        }

        auto cleared = false;
        auto failed = false;
        app->clear_browsing_data({ .delete_site_data = WebView::Application::ClearBrowsingDataOptions::Delete::Yes })
            ->when_resolved([&](Empty) { cleared = true; })
            .when_rejected([&](Error&) { failed = true; });
        Core::EventLoop::current().spin_until([&] { return cleared || failed; });
        EXPECT_EQ(failed, becomes_unreadable);
        // What can be reached is cleared all the same.
        EXPECT(!default_storage.get_item(WebView::StorageEndpointType::LocalStorage, site_origin.serialize(), "marker"_utf16).has_value());
    }
}

// Whether the start loaded the session of the first container. A session reads its permissions once, as it is loaded, so
// one that is loaded only now has a decision that is saved now.
static bool start_loaded_the_container(WebView::Profile const& profile)
{
    auto origin = URL::Parser::basic_parse("https://saved-after-the-start.example.test/"sv)->origin();
    auto id = WebView::Application::containers()[0].id;
    {
        WebView::ContainerSessions other_run {
            WebView::ContainerRegistry::load(profile.paths().config),
            profile.paths().data,
            { .disable_sql_database = WebView::DisableSQLDatabase::No, .might_share_profile = true, .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard },
        };
        MUST(other_run.session_for(id))->permission_manager->set_decision(Web::Permissions::PermissionName::Camera, origin, WebView::PermissionDecision::Allow);
    }
    auto session = MUST(WebView::Application::session_for(id));
    return !session->permission_manager->site_permission(Web::Permissions::PermissionName::Camera, origin).decision.has_value();
}

// NB: The container has data of an extension that the list leaves out, which a start that looked there would delete.
TEST_CASE(v19_ordinary_start_loads_no_dormant_container)
{
    // Without a list, the start has to look into the container.
    {
        Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
        auto app = TRY_OR_FAIL(environment.create_application<ProfileOwnerTestApplication>());
        EXPECT(start_loaded_the_container(app->profile()));
    }

    TemporaryChange listed_origins { s_listed_extension_origins, Optional<Vector<String>> { Vector<String> {} } };
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ProfileOwnerTestApplication>());
    EXPECT(!start_loaded_the_container(app->profile()));
    EXPECT(dormant_container_has_data(app->profile(), URL::Parser::basic_parse(forgotten_extension_url)->origin()));

    // An extension that loads is listed, as it can leave data in a container from then on.
    auto extension = MUST(app->load_extension(TRY_OR_FAIL(FileSystem::real_path("../LibWeb/Extensions/action"sv))));
    EXPECT_EQ(extension_origins_of(app->profile()).complete_list(), (Vector { extension->base_url().origin().serialize() }));
}

TEST_CASE(v19_start_clears_what_a_listed_extension_left_in_dormant_containers)
{
    auto forgotten_origin = URL::Parser::basic_parse(forgotten_extension_url)->origin();
    TemporaryChange listed_origins { s_listed_extension_origins, Optional<Vector<String>> { Vector { forgotten_origin.serialize(), MUST(String::from_utf8(forgotten_extension_without_data)) } } };
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ProfileOwnerTestApplication>());
    EXPECT(!dormant_container_has_data(app->profile(), forgotten_origin));
    EXPECT(dormant_container_has_data(app->profile(), URL::Parser::basic_parse("https://site.example.test/"sv)->origin()));
    // The extension that left nothing is dropped, and the other one once a later start finds nothing of it.
    EXPECT_EQ(extension_origins_of(app->profile()).complete_list(), (Vector { forgotten_origin.serialize() }));
}

TEST_CASE(v9_v15_container_page_closes_only_the_confirmed_tabs)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto containers = WebView::Application::containers();
    auto id = containers[0].id;
    TRY_OR_FAIL(WebView::Application::set_assignment(clear_host, id, false));
    OwnPtr<WebView::HeadlessWebView> first = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, id));
    OwnPtr<WebView::HeadlessWebView> second = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, id));
    auto other = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, containers[1].id));
    put_data_in(first->session());
    put_data_in(other->session());

    auto page = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, WebView::DefaultSession {}));
    auto url = URL::Parser::basic_parse("about:containers"sv).release_value();
    bool loaded = false;
    bool timed_out = false;
    Utf16String title;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
    timeout->start();
    page->on_load_finish = [&](auto const& loaded_url) { loaded = loaded_url == url; };
    page->on_title_change = [&](Utf16String const& new_title) { title = new_title; };
    page->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loaded || timed_out; });
    VERIFY(loaded);
    auto run = [&](String script, StringView expected) {
        page->run_javascript(script);
        Core::EventLoop::current().spin_until([&] { return title == expected || timed_out; });
        EXPECT(title == expected);
    };
    run(R"js(
        document.addEventListener("WebUIMessage", ({ detail: { name, data } }) => {
            if (name === "loadContainers") document.title = "ready";
            if (name === "containerActionPrepared") document.title = document.querySelector("#tab-count").textContent;
            if (name === "containerActionFinished") document.title = data;
        });
        ladybird.sendMessage("loadContainers");
    )js"_string,
        "ready"sv);

    auto clear = R"js(document.querySelector(".clear").click())js"_string;
    auto confirm = R"js(document.querySelector("#confirm-action").click())js"_string;
    auto two_tabs = "This will close 2 open tabs in this container."sv;
    run(clear, two_tabs);
    // A replacement tab has not been confirmed, even though the count is unchanged.
    first = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, id));
    run(confirm, "changed"sv);
    EXPECT_EQ(data_left_in(first->session()).size(), DATA_KIND_COUNT);
    run(clear, two_tabs);
    run(confirm, "failed"sv);
    EXPECT_EQ(data_left_in(first->session()).size(), DATA_KIND_COUNT);

    app->on_close_tabs = [&](WebView::Application::ContainerTabs const& tabs, bool keep_for_reopening) {
        auto const& ids = tabs.view_ids;
        EXPECT_EQ(keep_for_reopening, !!second);
        EXPECT_EQ(ids.size(), second ? 2u : 1u);
        EXPECT(ids.contains_slow(first->view_id()));
        if (second)
            EXPECT(ids.contains_slow(second->view_id()));
        first.clear();
        second.clear();
    };
    run(clear, two_tabs);
    run(confirm, "cleared"sv);
    EXPECT(data_left_in(*TRY_OR_FAIL(WebView::Application::session_for(id))).is_empty());
    EXPECT_EQ(WebView::Application::site_assignments().size(), 1u);
    first = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, id));
    run(R"js(document.querySelector(".delete").click())js"_string, "This will close 1 open tab in this container."sv);
    run(confirm, "removed"sv);
    EXPECT(WebView::Application::session_for(id).is_error());
    EXPECT(WebView::Application::site_assignments().is_empty());
    EXPECT_EQ(data_left_in(other->session()).size(), DATA_KIND_COUNT);
}

TEST_CASE(v15_clear_container_data_wipes_that_container_alone)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto containers = WebView::Application::containers();
    auto cleared_id = containers[0].id;

    WebView::SessionKey const keys[] = { WebView::DefaultSession {}, cleared_id, containers[1].id };
    Vector<NonnullRefPtr<WebView::BrowsingSession>> sessions;
    for (auto const& key : keys) {
        sessions.append(TRY_OR_FAIL(WebView::Application::session_for(key)));
        put_data_in(sessions.last());
        EXPECT_EQ(data_left_in(sessions.last()).size(), DATA_KIND_COUNT);
    }

    // NB: The disk cache of a site that no RequestServer has open is left as an earlier run of the browser left it.
    auto site_cache = LexicalPath::join(*sessions[1]->cache_directory, "RequestServer"sv, "Sites"sv, "site"sv).string();
    MUST(Core::Directory::create(site_cache, Core::Directory::CreateDirectories::Yes));

    EXPECT(TRY_OR_FAIL(clear_container_data(*app, cleared_id)) == WebView::ClearContainerDataResult::Cleared);

    EXPECT_EQ(data_left_in(sessions[1]), Vector<StringView> {});
    EXPECT(!FileSystem::exists(site_cache));
    EXPECT_EQ(data_left_in(sessions[0]).size(), DATA_KIND_COUNT);
    EXPECT_EQ(data_left_in(sessions[2]).size(), DATA_KIND_COUNT);

    // The container keeps its session, so that its tabs opened later share it, and its place among the containers.
    EXPECT_EQ(TRY_OR_FAIL(WebView::Application::session_for(cleared_id)).ptr(), sessions[1].ptr());
    EXPECT_EQ(WebView::Application::containers().size(), containers.size());
    for (size_t i = 0; i < containers.size(); ++i)
        EXPECT_EQ(WebView::Application::containers()[i].id, containers[i].id);

    // A container that does not exist has no data to clear.
    EXPECT(clear_container_data(*app, WebView::ContainerId::generate()).is_error());
}

TEST_CASE(v15_clear_container_data_reaches_container_that_the_application_has_not_loaded)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto const& paths = app->profile().paths();
    auto const& containers = WebView::Application::containers();
    auto url = URL::Parser::basic_parse("https://dormant.example.test/"sv).release_value();

    // NB: As in v19_clearing_reaches_container_that_the_application_has_not_loaded, an earlier run of the browser left
    //     a cookie in the container.
    {
        WebView::ContainerSessions earlier_run {
            WebView::ContainerRegistry::load(paths.config),
            paths.data,
            { .disable_sql_database = WebView::DisableSQLDatabase::No, .might_share_profile = true, .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard },
        };
        auto session = MUST(earlier_run.session_for(containers[0].id));
        auto cookie = HTTP::Cookie::parse_cookie(url, "marker=set; Max-Age=3600"sv).release_value();
        session->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    }

    EXPECT(TRY_OR_FAIL(clear_container_data(*app, containers[0].id)) == WebView::ClearContainerDataResult::Cleared);
    auto session = TRY_OR_FAIL(WebView::Application::session_for(containers[0].id));
    EXPECT(session->cookie_jar->get_all_cookies().is_empty());

    // A container that has nothing on disk is not given a directory by being cleared.
    auto untouched_directory = WebView::ContainerSessions::container_directory(paths.data, containers[1].id);
    EXPECT(!FileSystem::exists(untouched_directory));
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, containers[1].id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!FileSystem::exists(untouched_directory));
}

TEST_CASE(v15_clear_container_data_waits_for_its_tabs_to_close)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    put_data_in(*session);

    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));
    EXPECT(clear_container_data(*app, container_id).is_error());
    EXPECT_EQ(data_left_in(*session).size(), DATA_KIND_COUNT);

    // NB: A headless run keeps the data of containers in memory, where no other browser sees it, so it is cleared now.
    view.clear();
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT_EQ(data_left_in(*session), Vector<StringView> {});
}

TEST_CASE(v15_clear_container_data_of_shared_profile_is_deferred)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    put_data_in(*session);

    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Deferred);
    EXPECT_EQ(data_left_in(*session).size(), DATA_KIND_COUNT);
    auto registry = WebView::ContainerRegistry::load(app->profile().paths().config);
    EXPECT(registry.pending_clear().contains_slow(container_id));
}

namespace {

ErrorOr<WebView::RemoveContainerResult> remove_container(WebView::Application& app, WebView::ContainerId const& id)
{
    Optional<WebView::RemoveContainerResult> result;
    auto rejected = false;
    app.remove_container(id)
        ->when_resolved([&](WebView::RemoveContainerResult removed) { result = removed; })
        .when_rejected([&](Error& error) {
            warnln("Removing the container failed: {}", error);
            rejected = true;
        });
    Core::EventLoop::current().spin_until([&] { return rejected || result.has_value(); });
    if (rejected)
        return Error::from_string_literal("Removing the container failed");
    return *result;
}

bool lists_container(WebView::ContainerId const& id)
{
    return WebView::Application::containers().first_matching([&](auto const& container) { return container.id == id; }).has_value();
}

}

TEST_CASE(v9_remove_container_deletes_its_data_and_drops_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto const& paths = app->profile().paths();
    auto containers = WebView::Application::containers();
    auto removed_id = containers[0].id;
    auto kept_id = containers[1].id;
    auto removed_directory = WebView::ContainerSessions::container_directory(paths.data, removed_id);

    RefPtr<WebView::BrowsingSession> removed_session = TRY_OR_FAIL(WebView::Application::session_for(removed_id));
    auto kept_session = TRY_OR_FAIL(WebView::Application::session_for(kept_id));
    put_data_in(*removed_session);
    put_data_in(kept_session);
    EXPECT(FileSystem::exists(removed_directory));
    auto weak_session = removed_session->make_weak_ptr();
    removed_session = nullptr;

    EXPECT(TRY_OR_FAIL(remove_container(*app, removed_id)) == WebView::RemoveContainerResult::Removed);

    // Nothing holds the session any more, so nothing has the files of the container open.
    EXPECT(!weak_session.strong_ref());
    EXPECT(!FileSystem::exists(removed_directory));
    EXPECT(!lists_container(removed_id));
    EXPECT_EQ(WebView::Application::containers().size(), containers.size() - 1);
    EXPECT(WebView::Application::session_for(removed_id).is_error());

    auto registry = WebView::ContainerRegistry::load(paths.config);
    EXPECT(!registry.find(removed_id).has_value());
    EXPECT(registry.pending_delete().is_empty());

    // The other containers keep their data.
    EXPECT_EQ(data_left_in(kept_session).size(), DATA_KIND_COUNT);
    EXPECT(lists_container(kept_id));

    // A container that is gone cannot be removed again.
    EXPECT(remove_container(*app, removed_id).is_error());
}

TEST_CASE(v9_remove_container_waits_for_its_tabs_to_close)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;

    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));
    EXPECT(remove_container(*app, container_id).is_error());
    EXPECT(lists_container(container_id));
    EXPECT(TRY_OR_FAIL(WebView::Application::session_for(container_id))->is_private() == WebView::IsPrivate::No);

    // NB: A headless run keeps the data of containers in memory, where no other browser sees it, so it is removed now.
    view.clear();
    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
    EXPECT(!lists_container(container_id));
    EXPECT(WebView::Application::session_for(container_id).is_error());
}

namespace {

// Asks for the container to be removed or cleared, and holds what the UI is asked to close until the test closes it.
template<typename Result>
struct ThroughTheUI {
    RefPtr<Core::Promise<Result>> promise;
    Optional<WebView::Application::ContainerTabs> asked_to_close;
    Function<void()> done;
    Optional<Result> result;
    bool rejected { false };

    WebView::Application::CloseTabs close_tabs()
    {
        return [this](WebView::Application::ContainerTabs tabs, Function<void()> closed) {
            asked_to_close = move(tabs);
            done = move(closed);
        };
    }

    void watch(NonnullRefPtr<Core::Promise<Result>> started)
    {
        promise = move(started);
        promise->when_resolved([this](Result finished) { result = finished; }).when_rejected([this](Error&) { rejected = true; });
    }

    void wait()
    {
        Core::EventLoop::current().spin_until([&] { return rejected || result.has_value(); });
    }
};

}

TEST_CASE(v9_remove_container_closes_its_views_through_the_ui_first)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto containers = WebView::Application::containers();
    auto container_id = containers[0].id;

    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));
    auto view_of_other_container = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[1].id));
    auto view_of_default_session = TRY_OR_FAIL(ViewWithoutPage::create(theme, WebView::DefaultSession {}));

    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(container_id, removal.close_tabs()));

    // The UI is asked to close the views of that container alone, and nothing is removed while they stay open.
    EXPECT(removal.asked_to_close == WebView::Application::ContainerTabs { .view_ids = { view->view_id() }, .unloaded_tab_ids = {} });
    Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!removal.result.has_value() && !removal.rejected);
    EXPECT(lists_container(container_id));

    view.clear();
    removal.done();
    removal.wait();
    EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
    EXPECT(!lists_container(container_id));
    EXPECT(WebView::Application::session_for(container_id).is_error());
    EXPECT(lists_container(containers[1].id));
}

TEST_CASE(v9_remove_container_fails_when_the_ui_keeps_its_views_open)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    auto view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));

    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(container_id, removal.close_tabs()));
    EXPECT(removal.asked_to_close.has_value());

    // The user kept the tab, so the container is not marked for deletion, and stays as it was.
    removal.done();
    removal.wait();
    EXPECT(removal.rejected);
    EXPECT(lists_container(container_id));
    EXPECT(!WebView::Application::session_for(container_id).is_error());
}

TEST_CASE(v9_v15_unloaded_tab_is_in_the_way_of_its_container_alone)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto containers = WebView::Application::containers();
    auto id = containers[0].id;
    constexpr u64 tab_id = 7;
    app->unloaded_tabs.set(tab_id, id);
    app->unloaded_tabs.set(tab_id + 1, containers[1].id);

    // Nobody has used the container in this run, so it has no session either.
    EXPECT(clear_container_data(*app, id).is_error());
    EXPECT(remove_container(*app, id).is_error());
    EXPECT(lists_container(id));

    // The UI is asked to close it, and the change goes on once it is gone.
    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(id, removal.close_tabs()));
    EXPECT(removal.asked_to_close == WebView::Application::ContainerTabs { .view_ids = {}, .unloaded_tab_ids = { tab_id } });
    Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!removal.result.has_value() && !removal.rejected);
    app->unloaded_tabs.remove(tab_id);
    removal.done();
    removal.wait();
    EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
}

TEST_CASE(v9_remove_container_without_views_asks_the_ui_for_nothing)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto containers = WebView::Application::containers();
    auto view_of_other_container = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[1].id));

    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(containers[0].id, removal.close_tabs()));
    removal.wait();
    EXPECT(!removal.asked_to_close.has_value());
    EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
    EXPECT(!lists_container(containers[0].id));
}

TEST_CASE(v15_clear_container_data_closes_its_views_through_the_ui_first)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
    EXPECT(clearing.asked_to_close == WebView::Application::ContainerTabs { .view_ids = { view->view_id() }, .unloaded_tab_ids = {} });
    Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!clearing.result.has_value() && !clearing.rejected);

    view.clear();
    clearing.done();
    clearing.wait();
    EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT(lists_container(container_id));
}

TEST_CASE(v9_remove_container_of_shared_profile_is_deferred)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto const& paths = app->profile().paths();
    auto container_id = WebView::Application::containers()[0].id;
    auto container_directory = WebView::ContainerSessions::container_directory(paths.data, container_id);
    put_data_in(*TRY_OR_FAIL(WebView::Application::session_for(container_id)));
    EXPECT(FileSystem::exists(container_directory));

    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Deferred);

    // The container is gone for this browser, but its data waits for one that has the profile to itself.
    EXPECT(!lists_container(container_id));
    EXPECT(WebView::Application::session_for(container_id).is_error());
    EXPECT(FileSystem::exists(container_directory));
    EXPECT(WebView::ContainerRegistry::load(paths.config).pending_delete().contains_slow(container_id));

    WebView::ContainerSessions next_exclusive_start {
        WebView::ContainerRegistry::load(paths.config, paths.data),
        paths.data,
        { .disable_sql_database = WebView::DisableSQLDatabase::No, .might_share_profile = false, .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard },
    };
    EXPECT(!FileSystem::exists(container_directory));
    EXPECT(!next_exclusive_start.registry().find(container_id).has_value());
}

namespace {

ErrorOr<WebView::RemoveContainerResult> remove_temporary_container(WebView::Application& app, WebView::ContainerId const& id)
{
    Optional<WebView::RemoveContainerResult> result;
    auto rejected = false;
    app.remove_temporary_container(id)
        ->when_resolved([&](WebView::RemoveContainerResult removed) { result = removed; })
        .when_rejected([&](Error&) { rejected = true; });
    Core::EventLoop::current().spin_until([&] { return rejected || result.has_value(); });
    if (rejected)
        return Error::from_string_literal("Removing the temporary container failed");
    return *result;
}

// A refusal leaves the container listed, and a later start does not delete it either.
void expect_refusal(WebView::Application& app, WebView::ContainerId const& id)
{
    EXPECT(remove_temporary_container(app, id).is_error());
    EXPECT(lists_container(id));
    EXPECT(WebView::ContainerRegistry::load(app.profile().paths().config).pending_delete().is_empty());
}

}

TEST_CASE(v34_unused_temporary_container_is_removed_with_its_data)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto ordinary_id = WebView::Application::containers()[0].id;
    auto id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    auto directory = WebView::ContainerSessions::container_directory(app->profile().paths().data, id);
    put_data_in(*TRY_OR_FAIL(WebView::Application::session_for(id)));
    EXPECT(FileSystem::exists(directory));

    expect_refusal(*app, ordinary_id);
    EXPECT(remove_temporary_container(*app, WebView::ContainerId::generate()).is_error());

    EXPECT(TRY_OR_FAIL(remove_temporary_container(*app, id)) == WebView::RemoveContainerResult::Removed);
    EXPECT(!lists_container(id));
    EXPECT(!FileSystem::exists(directory));
    EXPECT(remove_temporary_container(*app, id).is_error());
}

TEST_CASE(v34_temporary_container_with_a_view_is_kept)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;

    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, id));
    expect_refusal(*app, id);

    view.clear();
    EXPECT(TRY_OR_FAIL(remove_temporary_container(*app, id)) == WebView::RemoveContainerResult::Removed);
}

TEST_CASE(v34_temporary_container_with_an_active_download_is_kept)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    auto other_id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    auto url = URL::Parser::basic_parse("http://127.0.0.1:1/file"sv).release_value();
    auto destination = LexicalPath { LexicalPath::join(app->profile().paths().data, "file.bin"sv).string() };

    auto& downloader = app->file_downloader();
    auto download_id = downloader.start_download(WebView::SessionKey { id }, url, destination, 100);
    EXPECT(downloader.download(download_id)->status == WebView::FileDownloader::DownloadStatus::InProgress);
    expect_refusal(*app, id);
    // The download is in the way of its own container alone.
    EXPECT(TRY_OR_FAIL(remove_temporary_container(*app, other_id)) == WebView::RemoveContainerResult::Removed);

    downloader.cancel_download(download_id);
    EXPECT(TRY_OR_FAIL(remove_temporary_container(*app, id)) == WebView::RemoveContainerResult::Removed);
}

TEST_CASE(v34_temporary_container_of_a_shared_profile_is_kept)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    expect_refusal(*app, id);
}

TEST_CASE(v34_container_whose_tabs_the_user_has_closed_to_remove_it_is_removed_once)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, id));

    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(id, removal.close_tabs()));
    view.clear();
    // The UI asks as soon as the last tab is gone, while the removal that closed the tab has yet to go on.
    expect_refusal(*app, id);

    removal.done();
    removal.wait();
    EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
    EXPECT(!lists_container(id));
}

TEST_CASE(v9_remove_container_drops_session_that_has_no_request_server)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto container_id = WebView::Application::containers()[0].id;

    // NB: No tab has used the session, so it has no RequestServer, and stopping them is done before it is asked.
    RefPtr<WebView::BrowsingSession> session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    auto weak_session = session->make_weak_ptr();
    session = nullptr;

    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
    EXPECT(!weak_session.strong_ref());
}

TEST_CASE(v9_v15_request_servers_stop_when_their_container_is_removed_or_cleared)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto container_directory = WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id);
    auto& manager = WebView::Application::request_server_manager();

    // NB: A RequestServer that goes on would keep the certificates that were trusted, and could write to its cache.
    auto start_request_servers = [&] -> ErrorOr<Vector<NonnullRefPtr<WebView::RequestServerInstance>>> {
        auto session = TRY(WebView::Application::session_for(container_id));
        put_data_in(session);
        Vector<NonnullRefPtr<WebView::RequestServerInstance>> instances;
        instances.append(TRY(manager.browser_instance(session)));
        instances.append(TRY(manager.instance_for_site(session, "https://clear.example.test"_utf16)));
        return instances;
    };
    auto of_default_session = TRY_OR_FAIL(manager.browser_instance(WebView::Application::default_session()));

    // NB: A process goes on for as long as its RequestServer is held here, and both wait for each of the session.
    auto release_once_retired = [](Vector<NonnullRefPtr<WebView::RequestServerInstance>>& instances, bool& are_retired) {
        auto timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(5), [&] {
            if (are_retired || any_of(instances, [](auto const& instance) { return !instance->is_retired(); }))
                return;
            are_retired = true;
            instances.clear();
        });
        timer->start();
        return timer;
    };

    auto cleared = TRY_OR_FAIL(start_request_servers());
    EXPECT_NE(cleared[0].ptr(), cleared[1].ptr());
    for (auto const& instance : cleared)
        EXPECT(!instance->is_retired());
    auto cleared_are_retired = false;
    auto release_cleared = release_once_retired(cleared, cleared_are_retired);
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(cleared_are_retired);
    release_cleared->stop();

    auto removed = TRY_OR_FAIL(start_request_servers());
    for (auto const& instance : removed)
        EXPECT(!instance->is_retired());
    EXPECT(FileSystem::exists(container_directory));
    auto weak_session = TRY_OR_FAIL(WebView::Application::session_for(container_id))->make_weak_ptr();
    auto are_retired = false;
    auto release_removed = release_once_retired(removed, are_retired);
    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
    EXPECT(are_retired);
    EXPECT(!of_default_session->is_retired());
    EXPECT(!weak_session.strong_ref());
    EXPECT(!FileSystem::exists(container_directory));
    EXPECT(!WebView::ContainerRegistry::load(app->profile().paths().config).find(container_id).has_value());
}

// A process that still exits can change the files of its cache while they are deleted, which made the removal fail.
TEST_CASE(v9_remove_container_waits_until_its_request_servers_have_exited)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto& manager = WebView::Application::request_server_manager();
    auto process_count = [] {
        size_t count = 0;
        WebView::Application::process_manager().for_each_process([&](WebView::Process& process) {
            if (process.type() == WebView::ProcessType::RequestServer)
                ++count;
        });
        return count;
    };
    auto count_without_container = process_count();
    {
        auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
        (void)TRY_OR_FAIL(manager.browser_instance(session));
        (void)TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16));
    }
    EXPECT_EQ(process_count(), count_without_container + 2);

    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
    EXPECT_EQ(process_count(), count_without_container);
}

TEST_CASE(v9_remove_container_after_its_tab_with_a_page_closes)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title>"sv }; } };
    auto container_id = WebView::Application::containers()[0].id;
    auto container_directory = WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id);

    // NB: The page of the tab is loaded through the RequestServer of the session, in a WebContent process of its own.
    OwnPtr<WebView::HeadlessWebView> view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, container_id));
    Utf16String title;
    bool crashed = false;
    view->on_title_change = [&](Utf16String const& new_title) { title = new_title; };
    view->on_web_content_crashed = [&](auto) { crashed = true; };
    view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
    Core::EventLoop::current().spin_until([&] { return crashed || title == "loaded"sv; });
    EXPECT(!crashed);
    EXPECT(FileSystem::exists(container_directory));
    auto weak_session = view->session().make_weak_ptr();

    // NB: The UI closes the tab later, as it deletes its tabs once back in its event loop.
    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(container_id, [&](WebView::Application::ContainerTabs tabs, Function<void()> done) {
        removal.asked_to_close = move(tabs);
        Core::deferred_invoke([&view, done = move(done)] {
            view.clear();
            done();
        });
    }));
    removal.wait();

    EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
    EXPECT(!weak_session.strong_ref());
    EXPECT(!FileSystem::exists(container_directory));
    EXPECT(!lists_container(container_id));
    EXPECT(!WebView::ContainerRegistry::load(app->profile().paths().config).find(container_id).has_value());
}

namespace {

bool has_web_content_process_of(WebView::BrowsingSession const& session)
{
    auto has_process = false;
    WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
        has_process = &client.session() == &session && WebView::Application::process_manager().find_child(client.child_id()).has_value();
        return has_process ? IterationDecision::Break : IterationDecision::Continue;
    });
    return has_process;
}

// A page whose service worker is busy: it still installs, or it handles an event that never ends.
constexpr auto page_with_service_worker = R"html(<!DOCTYPE html><script>
navigator.serviceWorker.register("/worker.js" + location.search).then(registration => {
    if (location.search === "?installs")
        document.title = "ready";
});
navigator.serviceWorker.ready.then(registration => {
    navigator.serviceWorker.onmessage = () => { document.title = "ready"; };
    registration.active.postMessage("");
});
</script>)html"sv;
constexpr auto busy_service_worker = R"js(
if (location.search === "?installs")
    oninstall = event => event.waitUntil(new Promise(() => {}));
onmessage = event => {
    event.waitUntil(new Promise(() => {}));
    event.source.postMessage("");
};
)js"sv;

Test::PageResponse answer_service_worker_page(StringView path)
{
    if (path.starts_with("/worker.js"sv))
        return { .content_type = "text/javascript"sv, .body = busy_service_worker };
    return { .body = page_with_service_worker };
}

// Loads the page in a tab of the container, and closes the tab once the service worker runs.
ErrorOr<WeakPtr<WebView::BrowsingSession>> leave_service_worker_in(WebView::ContainerId const& container_id, Test::PageServer const& server, StringView query)
{
    auto view = TRY(WebView::HeadlessWebView::try_create(TRY(load_test_theme()), { 800, 600 }, container_id));
    view->load_from_browser_ui(server.url("127.0.0.1"sv, ByteString::formatted("/{}", query)));
    if (!Test::spin_until([&] { return view->title() == "ready"sv; }))
        return Error::from_string_literal("The service worker did not run");
    return view->session().make_weak_ptr<WebView::BrowsingSession>();
}

}

TEST_CASE(v9_remove_container_ends_its_service_workers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv, 120 };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    // NB: Test mode ends busy workers, and those without clients, much sooner than the browser does.
    WebView::ServiceWorkerRegistry::set_time_limit_for_testing(AK::Duration::from_seconds(600));
    Test::PageServer server { answer_service_worker_page };
    auto containers = WebView::Application::containers();

    size_t index = 0;
    for (auto query : { "?runs"sv, "?installs"sv }) {
        auto container_id = containers[index++].id;
        auto session = TRY_OR_FAIL(leave_service_worker_in(container_id, server, query));
        VERIFY(session);
        EXPECT(has_web_content_process_of(*session));

        EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
        EXPECT(!session);
        EXPECT(!FileSystem::exists(WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id)));
    }
    WebView::ServiceWorkerRegistry::set_time_limit_for_testing({});
}

// The page of a tab that closes can be busy, and what it wrote by then still arrives.
TEST_CASE(v15_nothing_that_a_closing_page_writes_outlives_the_clearing)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    // NB: The page is busy for as long as it is told that its tab is open, which it asks without giving up its script.
    size_t times_asked = 0;
    auto tab_is_closed = false;
    Test::PageServer server { [&](StringView path) {
        if (path.starts_with("/closed"sv)) {
            ++times_asked;
            return Test::PageResponse { .content_type = "text/plain"sv, .body = tab_is_closed ? "yes"sv : "no"sv };
        }
        return Test::PageResponse { .body = R"html(<!DOCTYPE html><script>
        localStorage.setItem("marker", "early");
        const opening = indexedDB.open("database");
        opening.onupgradeneeded = () => opening.result.createObjectStore("store");
        opening.onsuccess = () => {
            setTimeout(() => {
                for (;;) {
                    const request = new XMLHttpRequest();
                    try {
                        request.open("GET", "/closed", false);
                        request.send();
                    } catch {
                        break;
                    }
                    if (request.responseText !== "no")
                        break;
                }
                localStorage.setItem("marker", "late");
                opening.result.transaction("store", "readwrite").objectStore("store").put("late", "marker");
            }, 0);
        };
    </script>)html"sv };
    } };
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));

    OwnPtr<WebView::HeadlessWebView> view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(TRY_OR_FAIL(load_test_theme()), { 800, 600 }, container_id));
    auto url = server.url("127.0.0.1"sv, "/"sv);
    view->load_from_browser_ui(url);
    EXPECT(Test::spin_until([&] { return times_asked > 0; }));
    view.clear();

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id));
    tab_is_closed = true;
    clearing.wait();
    EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
    // Nothing is left that could write.
    EXPECT(!has_web_content_process_of(session));
    EXPECT(Test::spin_until([&] { return !has_web_content_process_of(session); }));
    EXPECT(!session->storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, url.origin().serialize(), "marker"_utf16).has_value());
    EXPECT_EQ(session->indexed_db_store->storage_keys_written_since(UnixDateTime::earliest()).size(), 0u);
}

TEST_CASE(v15_clear_container_data_ends_its_service_workers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv, 120 };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    WebView::ServiceWorkerRegistry::set_time_limit_for_testing(AK::Duration::from_seconds(600));
    Test::PageServer server { answer_service_worker_page };
    auto container_id = WebView::Application::containers()[0].id;

    // NB: The second round shows that service workers run again after the clearing.
    for (auto query : { "?runs"sv, "?installs"sv }) {
        auto session = TRY_OR_FAIL(leave_service_worker_in(container_id, server, query));
        VERIFY(session);
        EXPECT(has_web_content_process_of(*session));
        EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
        VERIFY(session);
        EXPECT(!has_web_content_process_of(*session));
    }
    WebView::ServiceWorkerRegistry::set_time_limit_for_testing({});
}

TEST_CASE(v15_tab_that_opens_while_its_container_is_cleared_keeps_its_data)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title>"sv }; } };
    auto container_id = WebView::Application::containers()[0].id;
    OwnPtr<WebView::HeadlessWebView> view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, container_id));
    view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
    EXPECT(Test::spin_until([&] { return view->title() == "loaded"sv; }));
    put_data_in(view->session());
    view.clear();

    OwnPtr<ViewWithoutPage> opened_meanwhile;
    Core::deferred_invoke([&] { opened_meanwhile = MUST(ViewWithoutPage::create(theme, container_id)); });
    EXPECT(clear_container_data(*app, container_id).is_error());
    VERIFY(opened_meanwhile);
    EXPECT_EQ(data_left_in(opened_meanwhile->session()).size(), DATA_KIND_COUNT);
}

namespace {

pid_t pid_of(WebView::RequestServerInstance& instance)
{
    Optional<pid_t> pid;
    WebView::Application::process_manager().for_each_process([&](WebView::Process& process) {
        if (process.type() == WebView::ProcessType::RequestServer && process.client<Requests::RequestControlClient>() == &instance.control_client())
            pid = process.pid();
    });
    return pid.value();
}

// Keeps a process from doing anything, also from exiting, until this goes away.
class StoppedProcess {
    AK_ALLOC_WITH_KMALLOC;
    AK_MAKE_NONCOPYABLE(StoppedProcess);
    AK_MAKE_NONMOVABLE(StoppedProcess);

public:
    explicit StoppedProcess(pid_t pid)
        : m_pid(pid)
    {
        MUST(Core::System::kill(m_pid, SIGSTOP));
    }

    ~StoppedProcess()
    {
        // NB: The browser may have killed it.
        (void)Core::System::kill(m_pid, SIGCONT);
    }

private:
    pid_t m_pid { 0 };
};

struct ShortProcessExitTimeLimit {
    ShortProcessExitTimeLimit() { WebView::Application::the().set_process_exit_time_limit_for_testing(AK::Duration::from_milliseconds(300)); }
    ~ShortProcessExitTimeLimit() { WebView::Application::the().set_process_exit_time_limit_for_testing({}); }
};

bool is_pending_clear(WebView::Application& app, WebView::ContainerId const& id)
{
    return WebView::ContainerRegistry::load(app.profile().paths().config).pending_clear().contains_slow(id);
}

ErrorOr<void> write_file_in(ByteString const& directory)
{
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    auto file = TRY(Core::File::open(LexicalPath::join(directory, "left-over"sv).string(), Core::File::OpenMode::Write));
    return file->write_until_depleted("left over"sv);
}

}

TEST_CASE(v15_clear_that_a_page_process_outlives_gives_an_error)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title>"sv }; } };
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    OwnPtr<WebView::HeadlessWebView> view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(TRY_OR_FAIL(load_test_theme()), { 800, 600 }, container_id));
    view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
    EXPECT(Test::spin_until([&] { return view->title() == "loaded"sv; }));
    put_data_in(session);
    RefPtr<WebView::RequestServerInstance> request_server = TRY_OR_FAIL(WebView::Application::request_server_manager().browser_instance(session));

    {
        ShortProcessExitTimeLimit time_limit;
        OwnPtr<StoppedProcess> stopped;
        WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
            if (&client.session() == session.ptr())
                stopped = make<StoppedProcess>(WebView::Application::process_manager().find_child(client.child_id())->pid());
            return IterationDecision::Continue;
        });
        VERIFY(stopped);
        view.clear();
        EXPECT(clear_container_data(*app, container_id).is_error());
        // NB: The process is stopped, so it does not exit by itself. The clear ends it, so that trying again does not
        //     fail for the same reason. A process whose tab has closed is ended in any case, but only after 5 s.
        EXPECT(Test::spin_until([&] { return !has_web_content_process_of(session); }, AK::Duration::from_seconds(2)));
        // What the page still asks for is not cut off by a clear that does not happen.
        EXPECT(!request_server->is_retired());
    }
    request_server = nullptr;
    EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    // The next start must not delete what the user keeps in the container from now on.
    EXPECT(!is_pending_clear(*app, container_id));

    EXPECT(Test::spin_until([&] { return !has_web_content_process_of(session); }));
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});
}

TEST_CASE(v15_tab_that_opens_while_the_cache_of_its_container_is_cleared_keeps_its_data)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));

    // The tab opens while the RequestServer is asked to clear its cache, then while the RequestServer exits.
    for (auto opens_once_retired : { false, true }) {
        put_data_in(session);
        RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(WebView::Application::request_server_manager().browser_instance(session));
        OwnPtr<StoppedProcess> stopped = make<StoppedProcess>(pid_of(*instance));

        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        clearing.watch(app->clear_container_data(container_id));
        OwnPtr<ViewWithoutPage> opened_meanwhile;
        if (opens_once_retired) {
            // NB: The process goes on for as long as its RequestServer is held here.
            stopped = nullptr;
            EXPECT(Test::spin_until([&] { return instance->is_retired(); }));
        } else {
            for (size_t i = 0; i < 20; ++i)
                Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
            EXPECT(!instance->is_retired());
        }
        EXPECT(!clearing.rejected && !clearing.result.has_value());
        opened_meanwhile = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));
        stopped = nullptr;
        instance = nullptr;

        EXPECT(Test::spin_until([&] { return clearing.rejected || clearing.result.has_value(); }));
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        EXPECT(!is_pending_clear(*app, container_id));
    }
}

TEST_CASE(v9_v15_v34_only_one_clear_or_removal_of_a_container_runs_at_a_time)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = TRY_OR_FAIL(WebView::Application::create_temporary_container()).id;
    auto other_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    put_data_in(session);
    OwnPtr<StoppedProcess> stopped = make<StoppedProcess>(pid_of(TRY_OR_FAIL(WebView::Application::request_server_manager().browser_instance(session))));

    ThroughTheUI<WebView::ClearContainerDataResult> first;
    first.watch(app->clear_container_data(container_id, first.close_tabs()));

    ThroughTheUI<WebView::ClearContainerDataResult> second;
    second.watch(app->clear_container_data(container_id, second.close_tabs()));
    ThroughTheUI<WebView::RemoveContainerResult> removal;
    removal.watch(app->remove_container(container_id, removal.close_tabs()));
    EXPECT(Test::spin_until([&] { return second.rejected && removal.rejected; }, AK::Duration::from_seconds(2)));
    // One that is refused changes nothing for the one that runs.
    EXPECT(remove_temporary_container(*app, container_id).is_error());
    EXPECT(is_pending_clear(*app, container_id));
    EXPECT(lists_container(container_id));
    EXPECT(!first.rejected && !first.result.has_value());
    // Another container is not held up.
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, other_id)) == WebView::ClearContainerDataResult::Cleared);

    stopped.clear();
    EXPECT(Test::spin_until([&] { return first.rejected || first.result.has_value(); }));
    EXPECT(first.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
}

TEST_CASE(v15_container_is_pending_clear_until_its_clear_has_ended)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));

    // Refused, as the tab stays open.
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
        EXPECT(clearing.asked_to_close.has_value());
        EXPECT(is_pending_clear(*app, container_id));
        clearing.done();
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT(!is_pending_clear(*app, container_id));
    }
    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
    view.clear();
    EXPECT(is_pending_clear(*app, container_id));
    clearing.done();
    clearing.wait();
    EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!is_pending_clear(*app, container_id));
}

// Another browser on the profile leaves its clear to the next start, and has told its user so.
TEST_CASE(v15_clear_that_fails_keeps_the_mark_that_another_browser_made_meanwhile)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
    TRY_OR_FAIL(WebView::ContainerRegistry::load(app->profile().paths().config).mark_pending_clear(container_id));
    clearing.done();
    clearing.wait();
    EXPECT(clearing.rejected);
    EXPECT(is_pending_clear(*app, container_id));

    // A clear that is done has done what the other browser asked for too.
    view.clear();
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!is_pending_clear(*app, container_id));
}

// A mark that stayed would make the next start delete what the user keeps in the container from now on.
TEST_CASE(v15_clear_that_is_done_leaves_no_mark_and_one_that_fails_takes_back_only_its_own)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    OwnPtr<ViewWithoutPage> view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));

    // NB: The mark of something else: of a clear that could not take its own back, or of another browser.
    TRY_OR_FAIL(WebView::ContainerRegistry::load(app->profile().paths().config).mark_pending_clear(container_id));
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
        clearing.done();
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT(is_pending_clear(*app, container_id));
    }

    view.clear();
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!is_pending_clear(*app, container_id));
}

namespace {

// A browser that has the profile to itself, and a UI that is asked to drop page state and answers when the test says.
class TestApplicationWithUI : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplicationWithUI)

public:
    explicit TestApplicationWithUI(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    struct Asked {
        u64 request_id { 0 };
        WebView::ContainerId container_id;
    };
    Vector<Asked> asked_to_drop_page_state;
    Function<void()> on_asked_to_drop_page_state;

private:
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::No;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }

    virtual bool ask_ui_to_drop_page_state(u64 request_id, WebView::ContainerId const& container_id) override
    {
        asked_to_drop_page_state.append({ request_id, container_id });
        if (on_asked_to_drop_page_state)
            on_asked_to_drop_page_state();
        return true;
    }
};

}

// The UI keeps the state of the pages of the container's tabs. A clear that is done has left none of it, so the UI
// drops it before the data of the container goes, and a clear that the UI does not answer is no clear.
TEST_CASE(v15_clear_has_the_ui_drop_page_state_before_it_wipes)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplicationWithUI>());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title>"sv }; } };
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    auto load_a_page_and_close_it = [&] {
        OwnPtr<WebView::HeadlessWebView> view = MUST(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, container_id));
        view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
        VERIFY(Test::spin_until([&] { return view->title() == "loaded"sv; }));
    };
    auto start_clear = [&](ThroughTheUI<WebView::ClearContainerDataResult>& clearing) {
        app->asked_to_drop_page_state.clear();
        clearing.watch(app->clear_container_data(container_id));
        VERIFY(Test::spin_until([&] { return !app->asked_to_drop_page_state.is_empty() || clearing.rejected || clearing.result.has_value(); }));
        VERIFY(app->asked_to_drop_page_state.size() == 1);
        EXPECT(app->asked_to_drop_page_state[0].container_id == container_id);
        return app->asked_to_drop_page_state[0].request_id;
    };

    // The UI is asked once the processes of the container have exited, and the data stays until it has answered.
    load_a_page_and_close_it();
    put_data_in(session);
    auto processes_ran_when_asked = false;
    app->on_asked_to_drop_page_state = [&] {
        processes_ran_when_asked = has_web_content_process_of(session) || !WebView::Application::request_server_manager().running_processes_of(session->id()).is_empty();
    };
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        EXPECT(!processes_ran_when_asked);
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT(!clearing.rejected && !clearing.result.has_value());
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        EXPECT(is_pending_clear(*app, container_id));

        // The UI could not drop it.
        app->did_drop_page_state_in_ui(request_id, false);
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        EXPECT(!is_pending_clear(*app, container_id));
    }
    app->on_asked_to_drop_page_state = nullptr;

    // The UI does not answer in time, and what it answers later is an answer to nothing.
    {
        ShortProcessExitTimeLimit time_limit;
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        app->did_drop_page_state_in_ui(request_id, true);
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    }

    // The UI is gone.
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        (void)start_clear(clearing);
        app->ui_is_gone();
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    }

    // A tab opens while the UI is asked.
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        auto view = TRY_OR_FAIL(ViewWithoutPage::create(theme, container_id));
        app->did_drop_page_state_in_ui(request_id, true);
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    }

    // The UI has dropped it.
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        app->did_drop_page_state_in_ui(request_id, true);
        clearing.wait();
        EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
        EXPECT_EQ(data_left_in(session), Vector<StringView> {});
        EXPECT(!is_pending_clear(*app, container_id));
    }

    // A container that keeps nothing here may have tabs in the UI all the same.
    {
        auto unused_container_id = WebView::Application::containers()[1].id;
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        app->asked_to_drop_page_state.clear();
        clearing.watch(app->clear_container_data(unused_container_id));
        VERIFY(app->asked_to_drop_page_state.size() == 1);
        EXPECT(app->asked_to_drop_page_state[0].container_id == unused_container_id);
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT(!clearing.rejected && !clearing.result.has_value());
        app->did_drop_page_state_in_ui(app->asked_to_drop_page_state[0].request_id, true);
        clearing.wait();
        EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
        EXPECT(!FileSystem::exists(WebView::ContainerSessions::container_directory(app->profile().paths().data, unused_container_id)));
    }
}

// What starts for the container while a clear waits is not among what the clear waited for.
TEST_CASE(v15_clear_is_refused_while_a_process_that_started_meanwhile_runs)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplicationWithUI>());
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title>"sv }; } };
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    auto& manager = WebView::Application::request_server_manager();
    put_data_in(session);

    // The clear waits for the UI, with every process of the container gone.
    auto start_clear = [&](ThroughTheUI<WebView::ClearContainerDataResult>& clearing) {
        app->asked_to_drop_page_state.clear();
        clearing.watch(app->clear_container_data(container_id));
        VERIFY(Test::spin_until([&] { return !app->asked_to_drop_page_state.is_empty() || clearing.rejected || clearing.result.has_value(); }));
        VERIFY(app->asked_to_drop_page_state.size() == 1);
        VERIFY(!has_web_content_process_of(session) && !manager.has_running_process_of(session->id()));
        return app->asked_to_drop_page_state[0].request_id;
    };
    auto clear_with_ui = [&] {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        app->did_drop_page_state_in_ui(request_id, true);
        clearing.wait();
        return clearing.result == WebView::ClearContainerDataResult::Cleared;
    };

    // A RequestServer that started and was retired again still runs.
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16));
        auto stopped = make<StoppedProcess>(pid_of(*instance));
        manager.retire_session(session);
        instance = nullptr;
        VERIFY(manager.has_running_process_of(session->id()));

        app->did_drop_page_state_in_ui(request_id, true);
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        EXPECT(!is_pending_clear(*app, container_id));
    }
    EXPECT(clear_with_ui());
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});

    // The process of a tab that opened and closed again still runs.
    put_data_in(session);
    {
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        auto request_id = start_clear(clearing);
        OwnPtr<WebView::HeadlessWebView> view = TRY_OR_FAIL(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, container_id));
        view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
        VERIFY(Test::spin_until([&] { return view->title() == "loaded"sv; }));
        OwnPtr<StoppedProcess> stopped;
        WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
            if (&client.session() == session.ptr())
                stopped = make<StoppedProcess>(WebView::Application::process_manager().find_child(client.child_id())->pid());
            return IterationDecision::Continue;
        });
        VERIFY(stopped);
        view.clear();
        // NB: Its RequestServers are gone, so that only the process of the page is in the way. One that the stopped
        //     process is a client of would wait for it.
        manager.retire_session(session);
        for (auto child_id : manager.running_processes_of(session->id()))
            TRY_OR_FAIL(WebView::Application::process_manager().terminate_child(child_id, Core::Process::TerminationMode::Forceful));
        VERIFY(Test::spin_until([&] { return !manager.has_running_process_of(session->id()); }));
        VERIFY(has_web_content_process_of(session));

        app->did_drop_page_state_in_ui(request_id, true);
        clearing.wait();
        EXPECT(clearing.rejected);
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    }
    EXPECT(Test::spin_until([&] { return !has_web_content_process_of(session); }));
    EXPECT(clear_with_ui());
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});
}

TEST_CASE(v15_clear_that_a_quit_interrupts_is_left_to_the_next_start)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    OwnPtr<StoppedProcess> stopped;
    {
        auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
        auto container_id = WebView::Application::containers()[0].id;
        auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
        stopped = make<StoppedProcess>(pid_of(TRY_OR_FAIL(WebView::Application::request_server_manager().browser_instance(session))));
        clearing.watch(app->clear_container_data(container_id));
        for (size_t i = 0; i < 20; ++i)
            Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT(is_pending_clear(*app, container_id));

        // NB: What the browser still takes in as it quits must not end the clearing.
        Core::EventLoop::current().quit(0);
        WebView::Application::request_server_manager().retire_session(session);
        for (size_t i = 0; i < 20; ++i)
            Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT(is_pending_clear(*app, container_id));
    }
    EXPECT(!clearing.rejected && !clearing.result.has_value());
}

// A browser that quits gives up on closing the tabs, which must not take the clear back.
TEST_CASE(v15_clear_whose_tabs_stay_open_as_the_browser_quits_is_left_to_the_next_start)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    {
        auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
        auto container_id = WebView::Application::containers()[0].id;
        auto view = TRY_OR_FAIL(ViewWithoutPage::create(TRY_OR_FAIL(load_test_theme()), container_id));
        clearing.watch(app->clear_container_data(container_id, clearing.close_tabs()));
        EXPECT(is_pending_clear(*app, container_id));

        Core::EventLoop::current().quit(0);
        clearing.done();
        for (size_t i = 0; i < 20; ++i)
            Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        EXPECT(is_pending_clear(*app, container_id));
    }
    EXPECT(!clearing.rejected && !clearing.result.has_value());
}

TEST_CASE(v15_clear_waits_for_a_request_server_that_was_retired_before)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    auto& manager = WebView::Application::request_server_manager();
    put_data_in(session);

    RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16));
    auto cache_path = instance->cache_path();
    TRY_OR_FAIL(write_file_in(cache_path));
    auto stopped = make<StoppedProcess>(pid_of(*instance));
    manager.retire_session(session);
    instance = nullptr;

    {
        ShortProcessExitTimeLimit time_limit;
        EXPECT(clear_container_data(*app, container_id).is_error());
        EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
        EXPECT(!is_pending_clear(*app, container_id));
    }
    // NB: The process was made to exit, so that trying again does not fail for the same reason.
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!manager.has_running_process_of(session->id()));
    EXPECT(!FileSystem::exists(cache_path));
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});
}

TEST_CASE(v15_clear_that_cannot_delete_a_cache_gives_an_error)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    put_data_in(session);
    auto cache_path = LexicalPath::join(*session->cache_directory, "RequestServer"sv, "Sites"sv, "dormant"sv).string();
    TRY_OR_FAIL(write_file_in(cache_path));

    TRY_OR_FAIL(Core::System::chmod(cache_path, 0500));
    EXPECT(clear_container_data(*app, container_id).is_error());
    EXPECT(!is_pending_clear(*app, container_id));
    TRY_OR_FAIL(Core::System::chmod(cache_path, 0700));
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!FileSystem::exists(cache_path));
}

TEST_CASE(v9_v15_hung_request_server_holds_up_no_clear_or_removal)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto& manager = WebView::Application::request_server_manager();
    ShortProcessExitTimeLimit time_limit;

    for (auto removes : { false, true }) {
        OwnPtr<StoppedProcess> stopped;
        {
            auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
            put_data_in(session);
            stopped = make<StoppedProcess>(pid_of(TRY_OR_FAIL(manager.browser_instance(session))));
        }
        if (removes) {
            ThroughTheUI<WebView::RemoveContainerResult> removal;
            removal.watch(app->remove_container(container_id));
            EXPECT(Test::spin_until([&] { return removal.rejected || removal.result.has_value(); }));
            EXPECT(removal.result == WebView::RemoveContainerResult::Removed);
            EXPECT(!FileSystem::exists(WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id)));
        } else {
            ThroughTheUI<WebView::ClearContainerDataResult> clearing;
            clearing.watch(app->clear_container_data(container_id));
            EXPECT(Test::spin_until([&] { return clearing.rejected || clearing.result.has_value(); }));
            EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
            EXPECT_EQ(data_left_in(TRY_OR_FAIL(WebView::Application::session_for(container_id))), Vector<StringView> {});
        }
    }
}

// A RequestServer that has cleared its cache can store a response until it stops.
TEST_CASE(v15_cache_entry_that_is_stored_after_its_cache_was_cleared_is_deleted)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(WebView::Application::request_server_manager().instance_for_site(session, "https://clear.example.test"_utf16));
    auto cache_path = instance->cache_path();

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id));
    EXPECT(Test::spin_until([&] { return instance->is_retired(); }));
    TRY_OR_FAIL(write_file_in(cache_path));
    instance = nullptr;
    clearing.wait();
    EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!FileSystem::exists(cache_path));
}

namespace {

// A browser that owns its profile, where one RequestServer of a session serves every site and keeps its cache.
class SharedRequestServerTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(SharedRequestServerTestApplication)

public:
    explicit SharedRequestServerTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

private:
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions& request_server_options, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::No;
        request_server_options.maximum_site_request_servers = 0;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }
};

}

TEST_CASE(v15_cache_of_request_server_that_serves_every_site_is_deleted_once_it_has_exited)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<SharedRequestServerTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(WebView::Application::request_server_manager().instance_for_site(session, "https://clear.example.test"_utf16));
    EXPECT(!instance->site().has_value());

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id));
    EXPECT(Test::spin_until([&] { return instance->is_retired(); }));
    // NB: The cache has one of these names, by how it is used.
    Vector<ByteString> cache_paths;
    for (auto name : { "Cache"sv, "TestCache"sv }) {
        cache_paths.append(LexicalPath::join(instance->cache_path(), name).string());
        TRY_OR_FAIL(write_file_in(cache_paths.last()));
    }
    instance = nullptr;
    clearing.wait();
    EXPECT(clearing.result == WebView::ClearContainerDataResult::Cleared);
    for (auto const& cache_path : cache_paths)
        EXPECT(!FileSystem::exists(cache_path));
}

// The new one has the cache open that the old one may still write to.
TEST_CASE(v15_clear_of_container_whose_request_server_started_meanwhile_gives_an_error)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    auto& manager = WebView::Application::request_server_manager();
    put_data_in(session);
    RefPtr<WebView::RequestServerInstance> instance = TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16));

    ThroughTheUI<WebView::ClearContainerDataResult> clearing;
    clearing.watch(app->clear_container_data(container_id));
    EXPECT(Test::spin_until([&] { return instance->is_retired(); }));
    RefPtr<WebView::RequestServerInstance> started_meanwhile = TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16));
    instance = nullptr;
    clearing.wait();
    EXPECT(clearing.rejected);
    // The clear neither waited for it to exit nor ended it.
    EXPECT(!started_meanwhile->is_retired());
    EXPECT_EQ(data_left_in(session).size(), DATA_KIND_COUNT);
    EXPECT(!is_pending_clear(*app, container_id));

    started_meanwhile = nullptr;
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, container_id)) == WebView::ClearContainerDataResult::Cleared);
    EXPECT_EQ(data_left_in(session), Vector<StringView> {});
}

// A clear that is refused takes back its own mark, and leaves the one of a clear that was deferred before.
TEST_CASE(v15_refused_clear_of_shared_profile_takes_back_its_own_mark_alone)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto deferred_id = WebView::Application::containers()[0].id;
    auto other_id = WebView::Application::containers()[1].id;
    EXPECT(TRY_OR_FAIL(clear_container_data(*app, deferred_id)) == WebView::ClearContainerDataResult::Deferred);
    EXPECT(is_pending_clear(*app, deferred_id));

    for (auto const& id : { deferred_id, other_id }) {
        auto view = TRY_OR_FAIL(ViewWithoutPage::create(theme, id));
        ThroughTheUI<WebView::ClearContainerDataResult> clearing;
        clearing.watch(app->clear_container_data(id, clearing.close_tabs()));
        EXPECT(clearing.asked_to_close.has_value());
        EXPECT(is_pending_clear(*app, id));
        clearing.done();
        clearing.wait();
        EXPECT(clearing.rejected);
    }
    EXPECT(is_pending_clear(*app, deferred_id));
    EXPECT(!is_pending_clear(*app, other_id));
}

TEST_CASE(v9_remove_container_ends_a_request_server_that_does_not_exit)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto container_directory = WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id);
    auto& manager = WebView::Application::request_server_manager();
    OwnPtr<StoppedProcess> stopped;
    u64 session_id = 0;
    {
        auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
        session_id = session->id();
        put_data_in(session);
        stopped = make<StoppedProcess>(pid_of(TRY_OR_FAIL(manager.instance_for_site(session, "https://clear.example.test"_utf16))));
        manager.retire_session(session);
    }
    EXPECT(manager.has_running_process_of(session_id));

    ShortProcessExitTimeLimit time_limit;
    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Removed);
    EXPECT(!manager.has_running_process_of(session_id));
    EXPECT(!FileSystem::exists(container_directory));
}

TEST_CASE(v9_remove_container_whose_session_stays_held_is_deferred)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExclusiveTestApplication>());
    auto container_id = WebView::Application::containers()[0].id;
    auto container_directory = WebView::ContainerSessions::container_directory(app->profile().paths().data, container_id);

    // NB: Something that still holds the session could write to the files of the container, so they stay until the
    //     next start, and the container is gone from the list meanwhile.
    auto session = TRY_OR_FAIL(WebView::Application::session_for(container_id));
    put_data_in(session);
    EXPECT(FileSystem::exists(container_directory));

    EXPECT(TRY_OR_FAIL(remove_container(*app, container_id)) == WebView::RemoveContainerResult::Deferred);
    EXPECT(FileSystem::exists(container_directory));
    EXPECT(!lists_container(container_id));
    EXPECT(WebView::ContainerRegistry::load(app->profile().paths().config).pending_delete().contains_slow(container_id));
}

TEST_CASE(app_api_changes_are_listed_and_each_is_told_of)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    size_t changes = 0;
    app->on_containers_changed = [&] { ++changes; };

    auto created = TRY_OR_FAIL(WebView::Application::create_container("Work"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Briefcase, true));
    EXPECT_EQ(changes, 1u);
    EXPECT(WebView::Application::containers().last() == created);

    auto renamed = created;
    renamed.name = "Office"_string;
    TRY_OR_FAIL(WebView::Application::update_container(renamed));
    EXPECT_EQ(changes, 2u);
    EXPECT(WebView::Application::containers().last() == renamed);

    auto url = URL::Parser::basic_parse("https://work.example.test/path"sv).release_value();
    TRY_OR_FAIL(WebView::Application::set_assignment("work.example.test"sv, created.id, true));
    EXPECT_EQ(changes, 3u);
    auto assignment = WebView::Application::assignment_for(url);
    EXPECT(assignment.has_value());
    EXPECT(assignment->container == created.id);
    EXPECT(assignment->never_ask);
    EXPECT_EQ(WebView::Application::site_assignments().size(), 1u);

    // What changed is in the containers file, where another browser on the profile reads it.
    auto registry = WebView::ContainerRegistry::load(app->profile().paths().config);
    EXPECT(registry.find(created.id).has_value());
    EXPECT(*registry.find(created.id) == renamed);
    EXPECT(registry.assignment_for(url).has_value());

    TRY_OR_FAIL(WebView::Application::remove_assignment("work.example.test"sv));
    EXPECT_EQ(changes, 4u);
    EXPECT(!WebView::Application::assignment_for(url).has_value());
    EXPECT(WebView::Application::site_assignments().is_empty());

    // A change that is refused changes nothing, so nobody is told of it.
    EXPECT(WebView::Application::create_container(String {}, WebView::ContainerColor::Blue, WebView::ContainerIcon::Circle, false).is_error());
    EXPECT(WebView::Application::set_assignment("not a host"sv, created.id, false).is_error());
    EXPECT(WebView::Application::set_assignment("other.example.test"sv, WebView::ContainerId::generate(), false).is_error());
    auto unknown = renamed;
    unknown.id = WebView::ContainerId::generate();
    EXPECT(WebView::Application::update_container(unknown).is_error());
    EXPECT_EQ(changes, 4u);
    EXPECT(WebView::Application::containers().last() == renamed);

    app->on_containers_changed = nullptr;
}

TEST_CASE(v9_container_being_removed_is_neither_listed_with_its_sites_nor_changed)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<PersistentTestApplication>());
    auto const& paths = app->profile().paths();
    auto removed = WebView::Application::containers()[0];
    auto kept = WebView::Application::containers()[1];
    auto removed_url = URL::Parser::basic_parse("https://removed.example.test/"sv).release_value();
    auto kept_url = URL::Parser::basic_parse("https://kept.example.test/"sv).release_value();
    TRY_OR_FAIL(WebView::Application::set_assignment("removed.example.test"sv, removed.id, true));
    TRY_OR_FAIL(WebView::Application::set_assignment("kept.example.test"sv, kept.id, true));
    put_data_in(*TRY_OR_FAIL(WebView::Application::session_for(removed.id)));

    size_t changes = 0;
    app->on_containers_changed = [&] { ++changes; };
    EXPECT(TRY_OR_FAIL(remove_container(*app, removed.id)) == WebView::RemoveContainerResult::Deferred);
    EXPECT(changes >= 1u);

    // The containers file keeps the site until a browser that has the profile to itself finishes the removal.
    EXPECT_EQ(WebView::ContainerRegistry::load(paths.config).assignments().size(), 2u);
    EXPECT(!WebView::Application::assignment_for(removed_url).has_value());
    EXPECT(WebView::Application::assignment_for(kept_url).has_value());
    auto assignments = WebView::Application::site_assignments();
    EXPECT_EQ(assignments.size(), 1u);
    EXPECT_EQ(assignments[0].container, kept.id);

    changes = 0;
    auto renamed = removed;
    renamed.name = "Renamed"_string;
    EXPECT(WebView::Application::update_container(renamed).is_error());
    EXPECT(WebView::Application::set_assignment("other.example.test"sv, removed.id, false).is_error());
    EXPECT_EQ(changes, 0u);
    auto in_file = WebView::ContainerRegistry::load(paths.config);
    EXPECT(in_file.find(removed.id).has_value());
    EXPECT_EQ(in_file.find(removed.id)->name, removed.name);

    app->on_containers_changed = nullptr;
}

TEST_CASE(v14_unreadable_containers_file_makes_containers_read_only_and_tells_of_it)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto containers = WebView::Application::containers();
    size_t changes = 0;
    app->on_containers_changed = [&] { ++changes; };
    EXPECT(!WebView::Application::containers_are_read_only());

    auto path = WebView::ContainerRegistry::load(app->profile().paths().config).path();
    {
        auto file = TRY_OR_FAIL(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        TRY_OR_FAIL(file->write_until_depleted("not json"sv.bytes()));
    }

    EXPECT(WebView::Application::create_container("Work"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Briefcase, false).is_error());
    EXPECT(WebView::Application::containers_are_read_only());
    EXPECT_EQ(changes, 1u);
    EXPECT(WebView::Application::containers() == containers);

    // Once read-only, a change is refused before the file is read again.
    EXPECT(WebView::Application::set_assignment("work.example.test"sv, containers[0].id, false).is_error());
    EXPECT_EQ(changes, 1u);

    app->on_containers_changed = nullptr;
}
