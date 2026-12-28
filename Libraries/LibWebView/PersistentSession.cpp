/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/Vector.h>
#include <LibDatabase/Database.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/PersistentSession.h>
#include <LibWebView/ServiceWorkerCacheStore.h>
#include <LibWebView/ServiceWorkerRegistry.h>
#include <LibWebView/ServiceWorkerStore.h>
#include <LibWebView/StorageJar.h>

namespace WebView {

static constexpr i32 browsing_database_busy_timeout_ms = 250;

static ErrorOr<bool> migrate_all_or_none(Database::Database& database, ReadonlySpan<SessionStoreMigrator> migrators)
{
    // The check-only preflight never writes, so the file is untouched if any store then has to veto.
    auto all_succeeded = true;
    for (auto migrate : migrators) {
        if (TRY(migrate(database, Database::MigrationMode::CheckOnly)) != Database::MigrationOutcome::Success)
            all_succeeded = false;
    }
    if (!all_succeeded)
        return false;

    // Apply in order, stopping at the first store that finds the database too new (a concurrent process may have
    // migrated it since the preflight). An earlier store may already have migrated, but none of them may write then,
    // as we would otherwise keep writing to a vetoed database.
    for (auto migrate : migrators) {
        if (TRY(migrate(database, Database::MigrationMode::Apply)) != Database::MigrationOutcome::Success)
            return false;
    }
    return true;
}

ErrorOr<PersistentSession> create_persistent_session(PersistentSessionPaths const& paths, PersistentSessionOptions const& options, ReadonlySpan<SessionStoreMigrator> extra_migrators)
{
    auto session = BrowsingSession::create(IsPrivate::No);
    session->permission_manager = PermissionManager::create_for_ordinary_session(paths.permissions_file);

    PersistentSession result { .session = session, .database = {}, .database_is_writable = false };

    if (options.disable_sql_database == DisableSQLDatabase::No) {
        auto database = TRY(Database::Database::create(paths.data_directory, "Ladybird"sv));
        TRY(database->set_busy_timeout(browsing_database_busy_timeout_ms));

        Vector<SessionStoreMigrator> migrators {
            &CookieJar::migrate_schema,
            &HSTSStore::migrate_schema,
            &StorageJar::migrate_schema,
            &IndexedDBStore::migrate_schema,
            &ServiceWorkerStore::migrate_schema,
        };
        migrators.append(extra_migrators.data(), extra_migrators.size());

        auto is_writable = TRY(migrate_all_or_none(*database, migrators));

        if (is_writable) {
            session->cookie_jar = TRY(CookieJar::create(database, options.previous_session_cookies));
            session->hsts_store = TRY(HSTSStore::create(database));
            session->storage_jar = TRY(StorageJar::create(database));
        } else {
            session->cookie_jar = CookieJar::create();
            session->hsts_store = HSTSStore::create();
            session->storage_jar = StorageJar::create();
        }

        // Backends sharing a profile would overwrite each other's records; potentially shared profiles use memory only.
        if (is_writable && !options.might_share_profile) {
            session->indexed_db_store = TRY(IndexedDBStore::create(database));

            auto service_worker_directory = LexicalPath::join(paths.data_directory, "ServiceWorkers"sv).string();
            session->service_worker_store = TRY(ServiceWorkerStore::create(database, service_worker_directory));
            session->service_worker_cache_store = TRY(ServiceWorkerCacheStore::create(database, service_worker_directory));
            session->service_worker_registry->load_stored_registrations();
            session->service_worker_registry->load_stored_caches();
        }

        result.database = move(database);
        result.database_is_writable = is_writable;
    } else {
        session->cookie_jar = CookieJar::create();
        session->hsts_store = HSTSStore::create();
        session->storage_jar = StorageJar::create();
    }

    session->blob_url_store = make<BlobURLStore>();

    // NB: The entries of the origin private file systems are kept with the profile, unless nothing of it is.
    auto file_system_store = options.disable_sql_database == DisableSQLDatabase::No
        ? FileSystemStore::create(LexicalPath::join(paths.data_directory, "FileSystem"sv).string())
        : FileSystemStore::create_temporary();
    // NB: A browser that is already running on the profile has its store, as a headless run finds, for one.
    result.has_every_store_on_disk = !file_system_store.is_error() && session->indexed_db_store && session->service_worker_store;
    if (file_system_store.is_error() && options.disable_sql_database == DisableSQLDatabase::No)
        file_system_store = FileSystemStore::create_temporary();
    if (file_system_store.is_error())
        warnln("Unable to create the file system store, so pages get no origin private file system: {}", file_system_store.error());
    else
        session->file_system_store = file_system_store.release_value();

    return result;
}

NonnullRefPtr<BrowsingSession> create_memory_only_session()
{
    auto session = BrowsingSession::create(IsPrivate::No);
    session->permission_manager = PermissionManager::create_for_memory_only_session();
    session->cookie_jar = CookieJar::create();
    session->hsts_store = HSTSStore::create();
    session->storage_jar = StorageJar::create();
    session->blob_url_store = make<BlobURLStore>();

    if (auto store = FileSystemStore::create_temporary(); store.is_error())
        warnln("Unable to create the file system store, so pages get no origin private file system: {}", store.error());
    else
        session->file_system_store = store.release_value();

    return session;
}

}
