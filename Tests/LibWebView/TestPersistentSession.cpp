/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Optional.h>
#include <LibDatabase/Database.h>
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

// NB: A potentially shared profile skips the service worker stores, whose loading needs a running browser.
static WebView::PersistentSessionOptions test_options()
{
    return {
        .disable_sql_database = WebView::DisableSQLDatabase::No,
        .might_share_profile = true,
        .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard,
    };
}

static void record_schema_version(Test::TemporaryDirectory const& directory, StringView store, u32 version)
{
    auto database = MUST(Database::Database::create(directory.path().string(), "Ladybird"sv));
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
    record_schema_version(directory, "Downloads"sv, 99);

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
    record_schema_version(directory, "Downloads"sv, 99);

    auto result = TRY_OR_FAIL(WebView::create_persistent_session(paths_in(directory), test_options()));

    EXPECT(result.database_is_writable);
    EXPECT(schema_version(*result.database, "Cookies"sv).has_value());
    EXPECT_EQ(schema_version(*result.database, "Downloads"sv), 99u);
}

TEST_CASE(v13_newer_core_store_schema_vetoes_database)
{
    Test::TemporaryDirectory directory { "TestPersistentSession"sv };
    record_schema_version(directory, "Cookies"sv, 99);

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
