/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Optional.h>
#include <LibCore/EventLoop.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/DownloadStore.h>
#include <LibWebView/PersistentSession.h>

static constexpr Array download_store_migrator { WebView::SessionStoreMigrator { &WebView::DownloadStore::migrate_schema } };

static WebView::PersistentSessionPaths paths_in(Test::TemporaryDirectory const& directory)
{
    return {
        .data_directory = directory.path().string(),
        .permissions_file = directory.path().append("Permissions.json"sv).string(),
    };
}

// NB: Laid out as <data>/Containers/<id>/, beside the default database in <data>.
static WebView::PersistentSessionPaths container_paths_in(Test::TemporaryDirectory const& directory, StringView id)
{
    auto container_directory = directory.path().append("Containers"sv).append(id);
    return {
        .data_directory = container_directory.string(),
        .permissions_file = container_directory.append("Permissions.json"sv).string(),
    };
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

static void record_schema_version(ByteString const& data_directory, StringView store, u32 version)
{
    auto database = MUST(Database::Database::create(data_directory, "Ladybird"sv));
    MUST(database->execute_raw("CREATE TABLE IF NOT EXISTS SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);"sv));
    MUST(database->execute_raw(ByteString::formatted("INSERT INTO SchemaVersions (store, version) VALUES ('{}', {});", store, version)));
}

static Optional<u32> schema_version(Database::Database& database, StringView store)
{
    Optional<u32> version;
    auto statement = MUST(database.prepare_statement(ByteString::formatted("SELECT version FROM SchemaVersions WHERE store = '{}';", store)));
    database.execute_statement(statement, [&](auto statement_id) -> ErrorOr<void> {
        version = database.result_column<u32>(statement_id, 0);
        return {};
    });
    return version;
}

TEST_CASE(v13_newer_download_store_schema_vetoes_default_database)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    record_schema_version(directory.path().string(), "Downloads"sv, 99);

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options(), download_store_migrator));

    EXPECT(!result.database_is_writable);
    EXPECT(result.database);
    EXPECT(result.session->cookie_jar);
    EXPECT(result.session->storage_jar);
    EXPECT(result.session->hsts_store);

    // The veto came before any store migrated, so the database is as it was.
    EXPECT(!schema_version(*result.database, "Cookies"sv).has_value());
    EXPECT(!schema_version(*result.database, "WebStorage"sv).has_value());
    EXPECT_EQ(schema_version(*result.database, "Downloads"sv), 99u);
}

TEST_CASE(v13_default_database_migrates_every_store_when_none_is_too_new)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options(), download_store_migrator));

    EXPECT(result.database_is_writable);
    EXPECT(schema_version(*result.database, "Cookies"sv).has_value());
    EXPECT(schema_version(*result.database, "Downloads"sv).has_value());
    EXPECT(result.session->permission_manager);
    EXPECT(result.session->blob_url_store);
    EXPECT(result.session->file_system_store);
}

TEST_CASE(v13_database_without_extra_migrators_ignores_download_store_schema)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    record_schema_version(directory.path().string(), "Downloads"sv, 99);

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options()));

    EXPECT(result.database_is_writable);
    EXPECT(schema_version(*result.database, "Cookies"sv).has_value());
    EXPECT_EQ(schema_version(*result.database, "Downloads"sv), 99u);
}

TEST_CASE(v13_newer_core_store_schema_vetoes_database)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    record_schema_version(directory.path().string(), "Cookies"sv, 99);

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options()));

    EXPECT(!result.database_is_writable);
    EXPECT(!schema_version(*result.database, "Downloads"sv).has_value());
}

TEST_CASE(v13_disabled_sql_database_keeps_every_store_in_memory)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    auto options = test_options();
    options.disable_sql_database = WebView::DisableSQLDatabase::Yes;

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), options, download_store_migrator));

    EXPECT(!result.database);
    EXPECT(!result.database_is_writable);
    EXPECT(result.session->cookie_jar);
    EXPECT(result.session->storage_jar);
    EXPECT(result.session->hsts_store);
    EXPECT(!result.session->indexed_db_store);
}

TEST_CASE(v13_container_veto_is_per_database)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    auto vetoed_paths = container_paths_in(directory, "a"sv);
    record_schema_version(vetoed_paths.data_directory, "Cookies"sv, 99);

    auto vetoed = TRY_OR_FAIL(WebView::create_persistent_session(vetoed_paths, test_options()));
    auto sibling = TRY_OR_FAIL(WebView::create_persistent_session(container_paths_in(directory, "b"sv), test_options()));
    auto default_session = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options(), download_store_migrator));

    EXPECT(!vetoed.database_is_writable);
    EXPECT(!schema_version(*vetoed.database, "WebStorage"sv).has_value());
    EXPECT_EQ(schema_version(*vetoed.database, "Cookies"sv), 99u);

    EXPECT(sibling.database_is_writable);
    EXPECT(default_session.database_is_writable);
}

TEST_CASE(v13_default_download_schema_does_not_veto_container_database)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    record_schema_version(directory.path().string(), "Downloads"sv, 99);

    auto default_session = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options(), download_store_migrator));
    auto container = TRY_OR_FAIL(WebView::create_persistent_session(container_paths_in(directory, "a"sv), test_options()));

    EXPECT(!default_session.database_is_writable);
    EXPECT(container.database_is_writable);
    EXPECT(schema_version(*container.database, "Cookies"sv).has_value());
}

TEST_CASE(v1_container_database_stays_in_container_directory)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    auto paths = container_paths_in(directory, "a"sv);

    auto container = TRY_OR_FAIL(WebView::create_persistent_session(paths, test_options()));

    EXPECT(container.database_is_writable);
    EXPECT(FileSystem::exists(LexicalPath::join(paths.data_directory, "Ladybird.db"sv).string()));
    EXPECT(FileSystem::exists(LexicalPath::join(paths.data_directory, "FileSystem"sv).string()));
    EXPECT(!FileSystem::exists(directory.path().append("Ladybird.db"sv).string()));
    EXPECT(!FileSystem::exists(directory.path().append("FileSystem"sv).string()));
}

TEST_CASE(v23_shared_profile_keeps_container_indexed_db_and_service_workers_in_memory)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };

    auto container = TRY_OR_FAIL(WebView::create_persistent_session(container_paths_in(directory, "a"sv), test_options()));

    EXPECT(container.database_is_writable);
    EXPECT(!container.session->indexed_db_store);
    EXPECT(!container.session->service_worker_store);
    EXPECT(!container.session->service_worker_cache_store);
}

TEST_CASE(v23_exclusive_profile_persists_container_indexed_db_and_service_workers)
{
    // NB: Loading the stored service worker registrations defers work to the event loop the browser always has.
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    auto options = test_options();
    options.might_share_profile = false;

    auto container = TRY_OR_FAIL(WebView::create_persistent_session(container_paths_in(directory, "a"sv), options));

    EXPECT(container.database_is_writable);
    EXPECT(container.session->indexed_db_store);
    EXPECT(container.session->service_worker_store);
    EXPECT(container.session->service_worker_cache_store);
    EXPECT(schema_version(*container.database, "IndexedDB"sv).has_value());
}
