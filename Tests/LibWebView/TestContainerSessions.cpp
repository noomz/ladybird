/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/StorageJar.h>

using WebView::ContainerId;
using WebView::ContainerRegistry;
using WebView::ContainerSessions;

static constexpr auto work_id = "0f8fad5b-d9cb-469f-a165-70867728950e"sv;
static constexpr auto deleted_id = "16fd2706-8baf-433b-82eb-8c7fada847da"sv;
static constexpr auto unknown_id = "7c9e6679-7425-40de-944b-e07fc1f90ae7"sv;
static constexpr auto idle_id = "6ba7b810-9dad-41d1-80b4-00c04fd430c8"sv;

// NB: The deleted container is still listed, as it is between the steps of a removal.
static constexpr auto file_with_pending_delete = R"({
    "version": 1,
    "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false },
        { "id": "16fd2706-8baf-433b-82eb-8c7fada847da", "name": "Old", "color": "red", "icon": "circle", "is_isolated": false }
    ],
    "assignments": [],
    "pending_delete": ["16fd2706-8baf-433b-82eb-8c7fada847da"]
})"sv;

static ContainerId id(StringView value)
{
    return ContainerId::from_string(value).release_value();
}

static ByteString config_directory(Test::TemporaryDirectory const& directory)
{
    return directory.path().string();
}

// NB: The data directory does not exist until something is written to it.
static ByteString data_directory(Test::TemporaryDirectory const& directory)
{
    return directory.path().append("data"sv).string();
}

static void write_containers_file(Test::TemporaryDirectory const& directory, StringView contents)
{
    auto file = MUST(Core::File::open(directory.path().append("Containers.json"sv).string(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    MUST(file->write_until_depleted(contents.bytes()));
}

// NB: A potentially shared profile skips the service worker stores, whose loading needs a running browser.
static WebView::PersistentSessionOptions test_options()
{
    return {
        .disable_sql_database = WebView::DisableSQLDatabase::No,
        .might_share_profile = true,
        .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard,
    };
}

static ContainerSessions sessions_in(Test::TemporaryDirectory const& directory, WebView::PersistentSessionOptions options = test_options())
{
    return ContainerSessions { ContainerRegistry::load(config_directory(directory)), data_directory(directory), options };
}

TEST_CASE(v1_container_state_under_container_dir)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory);
    auto container_id = sessions.registry().containers().first().id;
    auto container_directory = ContainerSessions::container_directory(data_directory(directory), container_id);

    // A container that no one has asked for yet has nothing on disk.
    EXPECT(!FileSystem::exists(container_directory));

    auto session = TRY_OR_FAIL(sessions.session_for(container_id));

    EXPECT_EQ(container_directory, LexicalPath::join(data_directory(directory), "Containers"sv, container_id.to_string()).string());
    EXPECT(FileSystem::exists(LexicalPath::join(container_directory, "Ladybird.db"sv).string()));
    EXPECT(FileSystem::exists(LexicalPath::join(container_directory, "FileSystem"sv).string()));
    EXPECT(!FileSystem::exists(LexicalPath::join(data_directory(directory), "Ladybird.db"sv).string()));
    EXPECT(!FileSystem::exists(LexicalPath::join(data_directory(directory), "FileSystem"sv).string()));
    EXPECT(session->is_private() == WebView::IsPrivate::No);
}

TEST_CASE(v19_permission_lookup_loads_only_the_selected_container_with_data)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto origin = URL::Parser::basic_parse("https://example.com"sv)->origin();
    auto camera = Web::Permissions::PermissionName::Camera;
    {
        auto sessions = sessions_in(directory);
        auto session = TRY_OR_FAIL(sessions.session_for(sessions.registry().containers()[0].id));
        session->permission_manager->set_decision(camera, origin, WebView::PermissionDecision::Block);
    }

    auto sessions = sessions_in(directory);
    auto used = sessions.registry().containers()[0].id;
    auto unused = sessions.registry().containers()[1].id;
    EXPECT(!TRY_OR_FAIL(sessions.session_with_data(unused)));
    EXPECT(!FileSystem::exists(ContainerSessions::container_directory(data_directory(directory), unused)));
    EXPECT(!sessions.loaded_session(used));
    auto session = TRY_OR_FAIL(sessions.session_with_data(used));
    VERIFY(session);
    EXPECT(session->permission_manager->site_permission(camera, origin).decision == WebView::PermissionDecision::Block);
    EXPECT_EQ(TRY_OR_FAIL(sessions.session_with_data(used)).ptr(), session.ptr());
}

TEST_CASE(v1_each_container_has_one_session_of_its_own)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory);
    auto first_id = sessions.registry().containers()[0].id;
    auto second_id = sessions.registry().containers()[1].id;

    size_t created = 0;
    sessions.on_session_created = [&](WebView::ContainerId const&, WebView::BrowsingSession&) { ++created; };

    auto first = TRY_OR_FAIL(sessions.session_for(first_id));
    auto first_again = TRY_OR_FAIL(sessions.session_for(first_id));
    auto second = TRY_OR_FAIL(sessions.session_for(second_id));

    EXPECT_EQ(first.ptr(), first_again.ptr());
    EXPECT_NE(first.ptr(), second.ptr());
    EXPECT_NE(first->id(), second->id());
    EXPECT_NE(first->cookie_jar.ptr(), second->cookie_jar.ptr());
    EXPECT_NE(first->permission_manager.ptr(), second->permission_manager.ptr());
    EXPECT_EQ(created, 2u);
}

TEST_CASE(v26_unknown_container_fails_without_creating_directory)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory);

    EXPECT(sessions.session_for(id(unknown_id)).is_error());
    EXPECT(sessions.session_with_data(id(unknown_id)).is_error());
    EXPECT(!FileSystem::exists(ContainerSessions::container_directory(data_directory(directory), id(unknown_id))));
    EXPECT(!FileSystem::exists(data_directory(directory)));
}

TEST_CASE(v26_pending_delete_container_fails_without_creating_directory)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, file_with_pending_delete);
    auto sessions = sessions_in(directory);
    EXPECT(!sessions.registry().is_read_only());
    EXPECT(sessions.registry().find(id(deleted_id)).has_value());

    EXPECT(sessions.session_for(id(deleted_id)).is_error());
    EXPECT(sessions.session_with_data(id(deleted_id)).is_error());
    EXPECT(!FileSystem::exists(data_directory(directory)));

    // The containers beside it are unaffected.
    EXPECT(!sessions.session_for(id(work_id)).is_error());
    EXPECT(FileSystem::exists(ContainerSessions::container_directory(data_directory(directory), id(work_id))));
    EXPECT(!FileSystem::exists(ContainerSessions::container_directory(data_directory(directory), id(deleted_id))));
}

TEST_CASE(v26_created_session_fails_once_pending_delete)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, file_with_pending_delete);
    auto sessions = sessions_in(directory);
    EXPECT(!sessions.session_for(id(work_id)).is_error());

    // Another browser on the profile starts removing the container after this one created its session.
    write_containers_file(directory, R"({
        "version": 1,
        "containers": [
            { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false }
        ],
        "assignments": [],
        "pending_delete": ["0f8fad5b-d9cb-469f-a165-70867728950e"]
    })"sv);
    TRY_OR_FAIL(sessions.registry().reload());

    EXPECT(sessions.session_for(id(work_id)).is_error());
    EXPECT(sessions.session_with_data(id(work_id)).is_error());
}

TEST_CASE(v19_dormant_containers_with_data_load_for_clearing)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, R"({
        "version": 1,
        "containers": [
            { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false },
            { "id": "16fd2706-8baf-433b-82eb-8c7fada847da", "name": "Old", "color": "red", "icon": "circle", "is_isolated": false },
            { "id": "6ba7b810-9dad-41d1-80b4-00c04fd430c8", "name": "Idle", "color": "blue", "icon": "fence", "is_isolated": false }
        ],
        "assignments": [],
        "pending_delete": ["16fd2706-8baf-433b-82eb-8c7fada847da"]
    })"sv);
    auto storage_key = "https://dormant.example.test"_string;

    // A run of the browser leaves data in one container.
    {
        auto sessions = sessions_in(directory);
        auto session = TRY_OR_FAIL(sessions.session_for(id(work_id)));
        session->storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16, "work"_utf16);
    }
    // NB: The directory of a container that is being deleted can outlive the run that began deleting it.
    MUST(Core::Directory::create(ContainerSessions::container_directory(data_directory(directory), id(deleted_id)), Core::Directory::CreateDirectories::Yes));

    // The next run finds the data without any tab of the container, and loads nothing else.
    auto sessions = sessions_in(directory);
    size_t created = 0;
    sessions.on_session_created = [&](WebView::ContainerId const&, WebView::BrowsingSession&) { ++created; };
    (void)sessions.load_sessions_with_data();
    EXPECT_EQ(created, 1u);

    size_t loaded = 0;
    sessions.for_each_session([&](WebView::BrowsingSession& session) {
        ++loaded;
        EXPECT(session.storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16) == "work"_utf16);
    });
    EXPECT_EQ(loaded, 1u);
    EXPECT(!FileSystem::exists(ContainerSessions::container_directory(data_directory(directory), id(idle_id))));

    // Loading again creates nothing.
    sessions.load_sessions_with_data();
    EXPECT_EQ(created, 1u);
}

// NB: A start takes data that it does not see for data that is gone, so a store that is out of reach must be told.
TEST_CASE(v19_loading_containers_tells_whether_all_of_their_data_is_seen)
{
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto options = test_options();
    options.might_share_profile = false;
    auto container_id = [&] {
        auto sessions = sessions_in(directory, options);
        auto container_id = sessions.registry().containers().first().id;
        (void)MUST(sessions.session_for(container_id));
        EXPECT(sessions.load_sessions_with_data());
        return container_id;
    }();
    EXPECT(sessions_in(directory, options).load_sessions_with_data());

    auto disabled_options = options;
    disabled_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
    EXPECT(!sessions_in(directory, disabled_options).load_sessions_with_data());

    // A profile that may be shared has its IndexedDB and service workers in memory.
    EXPECT(!sessions_in(directory, test_options()).load_sessions_with_data());

    {
        // Another browser has the file system store of the container.
        auto path = LexicalPath::join(ContainerSessions::container_directory(data_directory(directory), container_id), "FileSystem"sv).string();
        auto store = MUST(WebView::FileSystemStore::create(path));
        auto sessions = sessions_in(directory, options);
        EXPECT(!sessions.load_sessions_with_data());
        // It is told again when the session is there already.
        EXPECT(!sessions.load_sessions_with_data());
    }
    EXPECT(sessions_in(directory, options).load_sessions_with_data());
}

TEST_CASE(v14_read_only_registry_sessions_touch_no_disk)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, "{ not json"sv);
    auto sessions = sessions_in(directory);
    EXPECT(sessions.registry().is_read_only());
    auto container_id = sessions.registry().containers().first().id;

    auto session = TRY_OR_FAIL(sessions.session_for(container_id));
    session->storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16, "value"_utf16);
    auto origin = URL::Parser::basic_parse("https://example.com"sv)->origin();
    session->permission_manager->set_decision(Web::Permissions::PermissionName::Geolocation, origin, WebView::PermissionDecision::Block);

    EXPECT_EQ(session->storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16), "value"_utf16);
    EXPECT(session->is_private() == WebView::IsPrivate::No);
    EXPECT(!FileSystem::exists(data_directory(directory)));
    EXPECT(!sessions.load_sessions_with_data());
}

TEST_CASE(v14_disabled_database_keeps_container_sessions_in_memory)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto options = test_options();
    options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
    auto sessions = sessions_in(directory, options);

    auto session = TRY_OR_FAIL(sessions.session_for(sessions.registry().containers().first().id));

    EXPECT(session->cookie_jar);
    EXPECT(!FileSystem::exists(data_directory(directory)));
}

TEST_CASE(session_key_privacy_is_derived)
{
    EXPECT(WebView::is_private(WebView::DefaultSession {}) == WebView::IsPrivate::No);
    EXPECT(WebView::is_private(WebView::PrivateSession {}) == WebView::IsPrivate::Yes);
    EXPECT(WebView::is_private(id(work_id)) == WebView::IsPrivate::No);
    EXPECT(WebView::SessionKey { id(work_id) } == WebView::SessionKey { id(work_id) });
    EXPECT(WebView::SessionKey { id(work_id) } != WebView::SessionKey { WebView::DefaultSession {} });
}

TEST_CASE(v15_containers_file_from_before_pending_clears_stays_writable)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, file_with_pending_delete);
    auto sessions = sessions_in(directory);

    EXPECT(!sessions.registry().is_read_only());
    EXPECT(sessions.registry().pending_clear().is_empty());
}

TEST_CASE(v15_shared_profile_defers_clear_to_next_exclusive_start)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, file_with_pending_delete);
    auto work_directory = ContainerSessions::container_directory(data_directory(directory), id(work_id));
    auto deleted_directory = ContainerSessions::container_directory(data_directory(directory), id(deleted_id));
    auto storage_key = "https://clear.example.test"_string;

    {
        auto shared = sessions_in(directory);
        auto session = TRY_OR_FAIL(shared.session_for(id(work_id)));
        session->storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16, "set"_utf16);
        TRY_OR_FAIL(shared.registry().set_assignment("clear.example.test"sv, id(work_id), true));

        EXPECT(shared.prepare_to_clear_data(id(unknown_id)).is_error());
        EXPECT(shared.prepare_to_clear_data(id(deleted_id)).is_error());

        auto data = TRY_OR_FAIL(shared.prepare_to_clear_data(id(work_id)));
        EXPECT(data.result == WebView::ClearContainerDataResult::Deferred);
        EXPECT(!data.session);
        EXPECT_EQ(shared.registry().pending_clear().size(), 1u);
        EXPECT(shared.registry().pending_clear().contains_slow(id(work_id)));

        // Nothing is wiped while another browser may have the files open.
        EXPECT(session->storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, storage_key, "marker"_utf16).has_value());
    }
    EXPECT(FileSystem::exists(work_directory));

    // The data of a container that is being deleted is left to its removal, which the sweep finishes.
    MUST(Core::Directory::create(deleted_directory, Core::Directory::CreateDirectories::Yes));

    // A clear that is left for later has a mark of its own, which stays if another browser takes back the one it made.
    {
        auto shared = sessions_in(directory);
        auto other_browser = ContainerRegistry::load(config_directory(directory));
        TRY_OR_FAIL(other_browser.mark_pending_clear(id(work_id)));
        EXPECT(TRY_OR_FAIL(shared.prepare_to_clear_data(id(work_id))).result == WebView::ClearContainerDataResult::Deferred);
        for (size_t i = 0; i < 2; ++i)
            TRY_OR_FAIL(other_browser.unmark_pending_clear(id(work_id), ContainerRegistry::PendingClearMarks::One));
        EXPECT_EQ(ContainerRegistry::load(config_directory(directory)).pending_clear(), Vector { id(work_id) });
    }

    // Another browser that may share the profile leaves the clearing for later too.
    {
        auto shared_again = sessions_in(directory);
        EXPECT(FileSystem::exists(work_directory));
        EXPECT_EQ(shared_again.registry().pending_clear().size(), 1u);
        EXPECT(shared_again.registry().pending_page_state().is_empty());
    }

    auto exclusive_options = test_options();
    exclusive_options.might_share_profile = false;
    auto exclusive = sessions_in(directory, exclusive_options);
    EXPECT(!FileSystem::exists(work_directory));
    EXPECT(!FileSystem::exists(deleted_directory));
    EXPECT(!exclusive.registry().find(id(deleted_id)).has_value());
    EXPECT(exclusive.registry().pending_clear().is_empty());
    EXPECT(exclusive.registry().find(id(work_id)).has_value());
    // The UI keeps the page state of closed tabs elsewhere, and has to hear of the clearing to drop it.
    EXPECT_EQ(exclusive.registry().pending_page_state(), Vector { id(work_id) });
    auto assignment = exclusive.registry().assignment_for(URL::Parser::basic_parse("https://clear.example.test/"sv).release_value());
    EXPECT(assignment.has_value() && assignment->container == id(work_id));

    // The clearing is written down as done, and the page state as still to be dropped, until the UI has dropped it. A
    // browser without a UI leaves that to a later start.
    EXPECT(ContainerRegistry::load(config_directory(directory)).pending_clear().is_empty());
    EXPECT_EQ(ContainerRegistry::load(config_directory(directory)).pending_page_state(), Vector { id(work_id) });
    {
        auto later_start = sessions_in(directory, exclusive_options);
        EXPECT_EQ(later_start.registry().pending_page_state(), Vector { id(work_id) });
    }
    TRY_OR_FAIL(exclusive.did_drop_pending_page_state(id(work_id)));
    EXPECT(ContainerRegistry::load(config_directory(directory)).pending_page_state().is_empty());
}

TEST_CASE(v15_clearing_container_without_data_creates_no_directory)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto exclusive_options = test_options();
    exclusive_options.might_share_profile = false;
    auto sessions = sessions_in(directory, exclusive_options);
    auto container_id = sessions.registry().containers().first().id;

    auto data = TRY_OR_FAIL(sessions.prepare_to_clear_data(container_id));
    EXPECT(data.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!data.session);
    EXPECT(!FileSystem::exists(data_directory(directory)));
    EXPECT(sessions.registry().pending_clear().is_empty());
}

TEST_CASE(v15_read_only_registry_clears_in_memory)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, "{"sv);
    auto sessions = sessions_in(directory);
    EXPECT(sessions.registry().is_read_only());
    auto container_id = sessions.registry().containers().first().id;
    auto session = TRY_OR_FAIL(sessions.session_for(container_id));

    auto data = TRY_OR_FAIL(sessions.prepare_to_clear_data(container_id));
    EXPECT(data.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT_EQ(data.session.ptr(), session.ptr());
    EXPECT(!FileSystem::exists(data_directory(directory)));
}

static WebView::PersistentSessionOptions exclusive_test_options()
{
    auto options = test_options();
    options.might_share_profile = false;
    return options;
}

static ByteString make_container_directory(Test::TemporaryDirectory const& directory, StringView container_id)
{
    auto path = ContainerSessions::container_directory(data_directory(directory), id(container_id));
    MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
    return path;
}

// A registry that was read at the start lists the containers of the profile. Once the file cannot be read any more, no
// session loads what such a container has on disk, so a clear would leave it there.
TEST_CASE(v15_clear_gives_an_error_for_data_that_cannot_be_loaded_since_the_registry_became_read_only)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory, exclusive_test_options());
    auto with_data = sessions.registry().containers()[0].id;
    auto without_data = sessions.registry().containers()[1].id;
    auto path = ContainerSessions::container_directory(data_directory(directory), with_data);
    MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));

    write_containers_file(directory, "{"sv);
    EXPECT(sessions.mark_pending_clear(with_data).is_error());
    EXPECT(sessions.registry().is_read_only());

    EXPECT(sessions.prepare_to_clear_data(with_data).is_error());
    EXPECT(!sessions.loaded_session(with_data));
    EXPECT(FileSystem::exists(path));

    // A container that has nothing on disk has nothing to clear there.
    auto data = TRY_OR_FAIL(sessions.prepare_to_clear_data(without_data));
    EXPECT(data.result == WebView::ClearContainerDataResult::Cleared);
    EXPECT(!data.session);

    // A tab that opens now gets a session in memory, which does not reach the data on disk either.
    (void)TRY_OR_FAIL(sessions.session_for(with_data));
    EXPECT(sessions.prepare_to_clear_data(with_data).is_error());
    EXPECT(!sessions.has_sessions_for_all_data_on_disk());
}

TEST_CASE(v15_clear_of_a_loaded_container_works_after_the_registry_became_read_only)
{
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory, exclusive_test_options());
    auto marked = sessions.registry().containers()[0].id;
    auto unmarked = sessions.registry().containers()[1].id;
    for (auto const& container_id : { marked, unmarked })
        (void)TRY_OR_FAIL(sessions.session_for(container_id));
    EXPECT(TRY_OR_FAIL(sessions.mark_pending_clear(marked)));

    write_containers_file(directory, "{"sv);
    EXPECT(sessions.registry().mark_pending_clear(unmarked).is_error());
    EXPECT(sessions.registry().is_read_only());
    EXPECT(sessions.has_sessions_for_all_data_on_disk());
    for (auto const& container_id : { marked, unmarked })
        EXPECT(TRY_OR_FAIL(sessions.prepare_to_clear_data(container_id)).session);

    // The mark is still in the file, so the start that can read it again would clear the container once more.
    EXPECT(sessions.unmark_pending_clear(marked, ContainerRegistry::PendingClearMarks::All).is_error());
    EXPECT(!sessions.unmark_pending_clear(unmarked, ContainerRegistry::PendingClearMarks::All).is_error());
}

TEST_CASE(v19_data_of_a_container_of_another_browser_is_out_of_reach_once_the_registry_is_read_only)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto sessions = sessions_in(directory, exclusive_test_options());
    // Another browser makes a container, and then the file cannot be read any more.
    (void)make_container_directory(directory, unknown_id);
    EXPECT(sessions.has_sessions_for_all_data_on_disk());
    write_containers_file(directory, "{"sv);
    EXPECT(sessions.registry().mark_pending_clear(sessions.registry().containers()[0].id).is_error());
    EXPECT(!sessions.has_sessions_for_all_data_on_disk());
}

// The stores of such a container are in memory, so wiping them leaves everything on disk.
TEST_CASE(v15_clear_gives_an_error_for_a_database_of_a_newer_version)
{
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto container_id = [&] {
        auto sessions = sessions_in(directory, exclusive_test_options());
        auto container_id = sessions.registry().containers()[0].id;
        (void)MUST(sessions.session_for(container_id));
        EXPECT(MUST(sessions.prepare_to_clear_data(container_id)).session);
        EXPECT(sessions.has_sessions_for_all_data_on_disk());
        return container_id;
    }();
    {
        auto database = MUST(Database::Database::create(ContainerSessions::container_directory(data_directory(directory), container_id), "Ladybird"sv));
        database->execute_statement(MUST(database->prepare_statement("UPDATE SchemaVersions SET version = 100000;"sv)), {});
    }
    auto sessions = sessions_in(directory, exclusive_test_options());
    EXPECT(sessions.prepare_to_clear_data(container_id).is_error());
    EXPECT(!sessions.has_sessions_for_all_data_on_disk());
}

TEST_CASE(v19_data_of_containers_is_out_of_reach_if_the_registry_cannot_be_read_at_the_start)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, "{"sv);
    // A file is not the data of a container.
    MUST(Core::Directory::create(ContainerRegistry::containers_directory(data_directory(directory)), Core::Directory::CreateDirectories::Yes));
    (void)MUST(Core::File::open(LexicalPath::join(ContainerRegistry::containers_directory(data_directory(directory)), ".DS_Store"sv).string(), Core::File::OpenMode::Write));
    EXPECT(sessions_in(directory).has_sessions_for_all_data_on_disk());
    (void)make_container_directory(directory, work_id);
    EXPECT(!sessions_in(directory).has_sessions_for_all_data_on_disk());

    // A run without the database keeps nothing on disk, so nothing there is its own to clear.
    auto options = test_options();
    options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
    EXPECT(sessions_in(directory, options).has_sessions_for_all_data_on_disk());
}

TEST_CASE(v9_exclusive_start_finishes_removal_interrupted_at_any_step)
{
    // Interrupted after the container was marked, before its directory was deleted; and a directory no container has,
    // as a container whose removal was written down before its directory went.
    {
        Test::TemporaryDirectory directory { "TestContainerSessions"sv };
        write_containers_file(directory, file_with_pending_delete);
        auto work_directory = make_container_directory(directory, work_id);
        auto deleted_directory = make_container_directory(directory, deleted_id);
        auto orphan_directory = make_container_directory(directory, unknown_id);

        auto sessions = sessions_in(directory, exclusive_test_options());

        EXPECT(FileSystem::exists(work_directory));
        EXPECT(!FileSystem::exists(deleted_directory));
        EXPECT(!FileSystem::exists(orphan_directory));
        EXPECT(!sessions.registry().find(id(deleted_id)).has_value());
        EXPECT(sessions.registry().pending_delete().is_empty());
        EXPECT(ContainerRegistry::load(config_directory(directory)).pending_delete().is_empty());
    }

    // Interrupted after the directory was deleted, before the container was dropped.
    {
        Test::TemporaryDirectory directory { "TestContainerSessions"sv };
        write_containers_file(directory, file_with_pending_delete);

        auto sessions = sessions_in(directory, exclusive_test_options());

        EXPECT(!sessions.registry().find(id(deleted_id)).has_value());
        EXPECT(sessions.registry().find(id(work_id)).has_value());
        EXPECT(ContainerRegistry::load(config_directory(directory)).pending_delete().is_empty());
    }
}

TEST_CASE(v9_malformed_registry_never_sweeps)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, "{"sv);
    auto work_directory = make_container_directory(directory, work_id);

    auto sessions = sessions_in(directory, exclusive_test_options());

    EXPECT(sessions.registry().is_read_only());
    EXPECT(FileSystem::exists(work_directory));
}

TEST_CASE(v9_shared_profile_start_never_sweeps)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, file_with_pending_delete);
    auto deleted_directory = make_container_directory(directory, deleted_id);
    auto orphan_directory = make_container_directory(directory, unknown_id);

    auto sessions = sessions_in(directory);

    EXPECT(FileSystem::exists(deleted_directory));
    EXPECT(FileSystem::exists(orphan_directory));
    EXPECT(sessions.registry().pending_delete().contains_slow(id(deleted_id)));
}

TEST_CASE(v9_shared_profile_removal_is_finished_by_next_exclusive_start)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    auto container_id = ContainerId::generate();
    ByteString container_directory;

    {
        auto shared = sessions_in(directory);
        container_id = shared.registry().containers()[0].id;
        container_directory = ContainerSessions::container_directory(data_directory(directory), container_id);
        auto session = TRY_OR_FAIL(shared.session_for(container_id));
        EXPECT(FileSystem::exists(container_directory));
        auto weak_session = session->make_weak_ptr();

        EXPECT(shared.prepare_to_remove(ContainerId::generate()).is_error());
        auto removal = TRY_OR_FAIL(shared.prepare_to_remove(container_id));
        EXPECT(removal.result == WebView::RemoveContainerResult::Deferred);
        EXPECT_EQ(removal.session.ptr(), session.ptr());
        removal.session = nullptr;

        // The container is being deleted, so it gets no session from now on.
        EXPECT(shared.session_for(container_id).is_error());
        EXPECT(shared.prepare_to_clear_data(container_id).is_error());

        TRY_OR_FAIL(shared.finish_removal(container_id));
        EXPECT(!shared.loaded_session(container_id));
        session = shared.session_for(shared.registry().containers()[1].id).release_value();
        EXPECT(!weak_session.strong_ref());

        // Another browser may have the files open, so they stay, and so does the container until they are gone.
        EXPECT(FileSystem::exists(container_directory));
        EXPECT(shared.registry().find(container_id).has_value());
    }

    auto exclusive = sessions_in(directory, exclusive_test_options());
    EXPECT(!FileSystem::exists(container_directory));
    EXPECT(!exclusive.registry().find(container_id).has_value());
}

TEST_CASE(v9_read_only_registry_removes_nothing)
{
    Test::TemporaryDirectory directory { "TestContainerSessions"sv };
    write_containers_file(directory, "{"sv);
    auto sessions = sessions_in(directory);

    EXPECT(sessions.prepare_to_remove(sessions.registry().containers()[0].id).is_error());
    EXPECT_EQ(sessions.registry().containers().size(), 4u);
}
