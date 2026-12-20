/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/LexicalPath.h>
#include <LibCore/File.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/RequestServerManager.h>

static constexpr auto work_id = "0f8fad5b-d9cb-469f-a165-70867728950e"sv;
static constexpr auto home_id = "16fd2706-8baf-433b-82eb-8c7fada847da"sv;

static constexpr auto two_containers = R"({
    "version": 1,
    "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false },
        { "id": "16fd2706-8baf-433b-82eb-8c7fada847da", "name": "Home", "color": "blue", "icon": "circle", "is_isolated": false }
    ],
    "assignments": [],
    "pending_delete": []
})"sv;

static WebView::ContainerId container_id(StringView value)
{
    return WebView::ContainerId::from_string(value).release_value();
}

static ByteString data_directory()
{
    return WebView::Application::profile().paths().data;
}

// NB: A headless run disables the database, which leaves the container sessions of the application in memory, so these
//     are made with the profile's data directory and a registry of their own.
static WebView::ContainerSessions container_sessions_in(Test::TemporaryDirectory const& config_directory, WebView::DisableSQLDatabase disable_sql_database = WebView::DisableSQLDatabase::No)
{
    auto file = MUST(Core::File::open(config_directory.path().append("Containers.json"sv).string(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    MUST(file->write_until_depleted(two_containers.bytes()));

    // NB: A potentially shared profile skips the service worker stores, whose loading needs a running browser.
    return WebView::ContainerSessions {
        WebView::ContainerRegistry::load(config_directory.path().string()),
        data_directory(),
        {
            .disable_sql_database = disable_sql_database,
            .might_share_profile = true,
            .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard,
        },
    };
}

static bool is_under(ByteString const& path, ByteString const& directory)
{
    return path.starts_with(ByteString::formatted("{}/", directory));
}

// A RequestServer is sandboxed to the disk cache it opens, so only the one of a site in a normal session may have one.
TEST_CASE(only_sites_of_normal_sessions_have_disk_caches)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerDiskCaches"sv };
    auto app = TRY_OR_FAIL(environment.create_application());

    auto& manager = WebView::Application::request_server_manager();
    auto& normal_session = WebView::Application::default_session();
    auto private_session = MUST(WebView::Application::session_for(WebView::PrivateSession {}));

    auto site_server = TRY_OR_FAIL(manager.instance_for_site(normal_session, "https://normal.example"_utf16));
    EXPECT(FileSystem::is_directory(LexicalPath::join(site_server->cache_path(), "Cache"sv).string()));

    // A directory named after the site would reveal that the site was visited in a private session.
    auto private_site_server = TRY_OR_FAIL(manager.instance_for_site(*private_session, "https://private.example"_utf16));
    EXPECT(!FileSystem::exists(private_site_server->cache_path()));

    auto browser_server = TRY_OR_FAIL(manager.browser_instance(normal_session));
    auto shared_cache = LexicalPath::join(browser_server->cache_path(), "Cache"sv).string();
    EXPECT(!FileSystem::exists(shared_cache));
}

// A RequestServer can ask whether any path exists, so it must not be able to work out where other sites' caches are.
TEST_CASE(site_cache_directories_cannot_be_named_without_the_key)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerDiskCaches"sv };
    auto app = TRY_OR_FAIL(environment.create_application());

    auto& manager = WebView::Application::request_server_manager();
    auto& normal_session = WebView::Application::default_session();
    auto private_session = MUST(WebView::Application::session_for(WebView::PrivateSession {}));
    auto site = "https://normal.example"_utf16;

    auto site_server = TRY_OR_FAIL(manager.instance_for_site(normal_session, site));
    auto cache_path = LexicalPath { site_server->cache_path() };
    EXPECT(!cache_path.basename().contains("normal"sv));

    auto other_site_server = TRY_OR_FAIL(manager.instance_for_site(normal_session, "https://other.example"_utf16));
    EXPECT_NE(other_site_server->cache_path(), cache_path.string());

    // A site finds its cache again after a restart. A private session's RequestServer keeps this one from opening it.
    {
        WebView::RequestServerManager restarted_manager;
        auto restarted_server = TRY_OR_FAIL(restarted_manager.instance_for_site(*private_session, site));
        EXPECT_EQ(restarted_server->cache_path(), cache_path.string());
    }

    // Nothing can find the existing caches again once the key is gone.
    auto sites_directory = cache_path.parent();
    TRY_OR_FAIL(FileSystem::remove(sites_directory.parent().append("SiteCacheKey"sv).string(), FileSystem::RecursionMode::Disallowed));

    WebView::RequestServerManager new_manager;
    EXPECT(!FileSystem::exists(cache_path.string()));
    EXPECT(FileSystem::exists(sites_directory.parent().append("SiteCacheKey"sv).string()));
}

// A container keeps its disk caches in its own directory, apart from those of other sessions.
TEST_CASE(v3_container_caches_live_in_their_container_directory)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerDiskCaches"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Test::TemporaryDirectory config_directory { "TestRequestServerDiskCachesConfig"sv };
    auto sessions = container_sessions_in(config_directory);

    auto& manager = WebView::Application::request_server_manager();
    auto& default_session = WebView::Application::default_session();
    auto work_session = TRY_OR_FAIL(sessions.session_for(container_id(work_id)));
    auto home_session = TRY_OR_FAIL(sessions.session_for(container_id(home_id)));
    auto work_directory = WebView::ContainerSessions::container_directory(data_directory(), container_id(work_id));
    auto site = "https://shared.example"_utf16;

    auto default_site_server = TRY_OR_FAIL(manager.instance_for_site(default_session, site));
    auto work_site_server = TRY_OR_FAIL(manager.instance_for_site(*work_session, site));
    auto home_site_server = TRY_OR_FAIL(manager.instance_for_site(*home_session, site));

    EXPECT(is_under(work_site_server->cache_path(), LexicalPath::join(work_directory, "Cache"sv).string()));
    EXPECT(FileSystem::is_directory(LexicalPath::join(work_site_server->cache_path(), "Cache"sv).string()));
    EXPECT(!is_under(default_site_server->cache_path(), work_directory));

    // A RequestServer that knows the name of its own cache must not find the same site's cache of another session.
    auto basename = [](auto const& server) -> ByteString { return LexicalPath { server->cache_path() }.basename(); };
    EXPECT_NE(basename(work_site_server), basename(default_site_server));
    EXPECT_NE(basename(work_site_server), basename(home_site_server));

    auto default_browser_server = TRY_OR_FAIL(manager.browser_instance(default_session));
    auto work_browser_server = TRY_OR_FAIL(manager.browser_instance(*work_session));
    auto home_browser_server = TRY_OR_FAIL(manager.browser_instance(*home_session));
    EXPECT_EQ(work_browser_server->cache_path(), LexicalPath::join(work_directory, "Cache"sv).string());
    EXPECT_NE(work_browser_server->cache_path(), default_browser_server->cache_path());
    EXPECT_NE(work_browser_server->cache_path(), home_browser_server->cache_path());
}

// A container session that keeps its data in memory keeps its cache there too, and writes nothing for the container.
TEST_CASE(v3_memory_only_container_keeps_no_disk_cache)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerDiskCaches"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Test::TemporaryDirectory config_directory { "TestRequestServerDiskCachesConfig"sv };
    auto sessions = container_sessions_in(config_directory, WebView::DisableSQLDatabase::Yes);

    auto& manager = WebView::Application::request_server_manager();
    auto work_session = TRY_OR_FAIL(sessions.session_for(container_id(work_id)));
    EXPECT(!work_session->cache_directory.has_value());

    // A RequestServer can ask whether a path exists, so the path must not be that of the default session's cache.
    auto site = "https://visited-by-default.example"_utf16;
    auto default_site_server = TRY_OR_FAIL(manager.instance_for_site(WebView::Application::default_session(), site));
    auto site_server = TRY_OR_FAIL(manager.instance_for_site(*work_session, site));
    EXPECT(!FileSystem::exists(site_server->cache_path()));
    EXPECT_NE(site_server->cache_path(), default_site_server->cache_path());
    EXPECT_NE(LexicalPath { site_server->cache_path() }.basename(), LexicalPath { default_site_server->cache_path() }.basename());
    (void)TRY_OR_FAIL(manager.browser_instance(*work_session));
    EXPECT(!FileSystem::exists(WebView::ContainerSessions::container_directory(data_directory(), container_id(work_id))));
}

// The cache of a container's site that no RequestServer has open still counts as cached data, and is cleared with it.
TEST_CASE(v3_dormant_container_caches_are_cleared)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerDiskCaches"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Test::TemporaryDirectory config_directory { "TestRequestServerDiskCachesConfig"sv };
    auto sessions = container_sessions_in(config_directory);

    auto work_session = TRY_OR_FAIL(sessions.session_for(container_id(work_id)));
    auto site_server = TRY_OR_FAIL(WebView::Application::request_server_manager().instance_for_site(*work_session, "https://dormant.example"_utf16));
    EXPECT(FileSystem::is_directory(site_server->cache_path()));

    // NB: A manager that launched no RequestServer finds every site's cache dormant.
    WebView::RequestServerManager manager;
    (void)manager.clear_cache(UnixDateTime::earliest());
    EXPECT(!FileSystem::exists(site_server->cache_path()));
}
