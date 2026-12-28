/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/LexicalPath.h>
#include <LibCore/DirIterator.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/IndexedDBRegistry.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/ServiceWorkerRegistry.h>
#include <LibWebView/StorageJar.h>

namespace WebView {

ContainerSessions::ContainerSessions(ContainerRegistry registry, ByteString data_directory, PersistentSessionOptions options)
    : m_registry(move(registry))
    , m_registry_was_readable_at_start(!m_registry.is_read_only())
    , m_data_directory(move(data_directory))
    , m_options(options)
{
    // NB: No session exists yet, so nothing has the files of a container open.
    if (!defers_deleting_data() && !keeps_data_in_memory_only()) {
        sweep();
        if (!m_registry.pending_clear().is_empty())
            finish_pending_clears();
    }
}

bool ContainerSessions::keeps_data_in_memory_only() const
{
    return m_registry.is_read_only() || m_options.disable_sql_database == DisableSQLDatabase::Yes;
}

// NB: Another browser may have the files of a container open, so they are left for one that has the profile to itself.
//     A session that keeps nothing on disk has nothing to leave.
bool ContainerSessions::defers_deleting_data() const
{
    return m_options.might_share_profile && !keeps_data_in_memory_only();
}

void ContainerSessions::sweep()
{
    auto result = m_registry.sweep(m_data_directory, [&](ContainerId const& id) {
        return FileSystem::remove(container_directory(m_data_directory, id), FileSystem::RecursionMode::Allowed);
    });
    if (result.is_error())
        warnln("Unable to delete the data of containers that are gone: {}", result.error());
}

void ContainerSessions::finish_pending_clears()
{
    auto result = m_registry.finish_pending_clears([&](ContainerId const& id) -> ErrorOr<void> {
        auto directory = container_directory(m_data_directory, id);
        if (!FileSystem::exists(directory))
            return {};
        auto removed = FileSystem::remove(directory, FileSystem::RecursionMode::Allowed);
        if (removed.is_error())
            warnln("Unable to clear the data of container {}, whose clearing was deferred: {}", id, removed.error());
        return removed;
    });
    if (result.is_error())
        warnln("Unable to clear the data of containers whose clearing was deferred: {}", result.error());
}

ByteString ContainerSessions::container_directory(StringView data_directory, ContainerId const& id)
{
    return LexicalPath::join(ContainerRegistry::containers_directory(data_directory), id.to_string()).string();
}

static ByteString cache_directory_in(StringView container_directory)
{
    return LexicalPath::join(container_directory, "Cache"sv).string();
}

Vector<ByteString> ContainerSessions::cache_directories(StringView data_directory)
{
    Vector<ByteString> directories;
    Core::DirIterator iterator(ContainerRegistry::containers_directory(data_directory), Core::DirIterator::SkipParentAndBaseDir);
    while (iterator.has_next())
        directories.append(cache_directory_in(iterator.next_full_path()));
    return directories;
}

ErrorOr<NonnullRefPtr<BrowsingSession>> ContainerSessions::session_for(ContainerId const& id)
{
    // NB: Creating a persistent session creates its directories, so the ID is checked before anything else, and before
    //     a session created earlier is handed out again.
    auto container = m_registry.find(id);
    if (!container.has_value())
        return Error::from_string_literal("Container does not exist");
    if (m_registry.pending_delete().contains_slow(id))
        return Error::from_string_literal("Container is being deleted");

    if (auto session = m_sessions.get(id); session.has_value())
        return NonnullRefPtr { **session };

    RefPtr<BrowsingSession> session;

    // NB: The containers of a read-only registry get new IDs on each run, so their data would only be swept by the next
    //     good start. Nothing of a profile whose database is disabled is kept either.
    if (keeps_data_in_memory_only()) {
        session = create_memory_only_session();
        m_containers_with_session_in_memory.set(id);
    } else {
        auto directory = container_directory(m_data_directory, id);
        auto cache_directory = cache_directory_in(directory);
        auto permissions_file = LexicalPath::join(directory, "Permissions.json"sv).string();

        auto persistent_session = TRY(create_persistent_session({ .data_directory = move(directory), .permissions_file = move(permissions_file) }, m_options));
        if (persistent_session.database && !persistent_session.database_is_writable)
            warnln("Browsing database of container \"{}\" was created by a newer Ladybird version; its cookies, web storage, IndexedDB databases, service worker registrations, caches of the Cache API and HSTS policies will not be persisted this session", container->name);
        if (!persistent_session.has_every_store_on_disk)
            m_containers_with_stores_out_of_reach.set(id);
        session = move(persistent_session.session);
        session->cache_directory = move(cache_directory);
    }

    auto result = session.release_nonnull();
    result->container_id = id;
    result->proxy = container->proxy;
    m_sessions.set(id, result);
    if (on_session_created)
        on_session_created(id, *result);
    return result;
}

RefPtr<BrowsingSession> ContainerSessions::loaded_session(ContainerId const& id)
{
    if (auto session = m_sessions.get(id); session.has_value())
        return *session;
    return nullptr;
}

// NB: Once the containers file cannot be read any more, a session that is created keeps nothing on disk, like that of a
//     stand-in. The container is one of the profile, though, and no session reaches what it has there.
bool ContainerSessions::has_data_out_of_reach(ContainerId const& id) const
{
    if (!m_registry_was_readable_at_start || !m_registry.is_read_only() || m_options.disable_sql_database == DisableSQLDatabase::Yes)
        return false;
    if (m_sessions.contains(id) && !m_containers_with_session_in_memory.contains(id))
        return false;
    return FileSystem::is_directory(container_directory(m_data_directory, id));
}

bool ContainerSessions::has_sessions_for_all_data_on_disk() const
{
    if (m_options.disable_sql_database == DisableSQLDatabase::Yes)
        return true;
    // NB: The directories tell what containers there are, as the registry does not if its file cannot be read: it has
    //     stand-ins, or lacks a container that another browser has made since.
    return all_of(ContainerRegistry::container_ids_on_disk(m_data_directory), [&](auto const& id) {
        // NB: What is left of a container that is gone or being deleted goes with its removal.
        if (m_registry.pending_delete().contains_slow(id) || (!m_registry.is_read_only() && !m_registry.find(id).has_value()))
            return true;
        return m_sessions.contains(id) && !m_containers_with_session_in_memory.contains(id) && !lacks_a_store_on_disk(id);
    });
}

// NB: A browser that may share the profile never opens some of the stores, in the default session too, and says nothing
//     of it there. In one that has the profile to itself, the data is there and cannot be opened, as that of a newer
//     version.
bool ContainerSessions::lacks_a_store_on_disk(ContainerId const& id) const
{
    return !m_options.might_share_profile && m_containers_with_stores_out_of_reach.contains(id);
}

ErrorOr<RefPtr<BrowsingSession>> ContainerSessions::session_with_data(ContainerId const& id)
{
    if (!m_registry.find(id).has_value())
        return Error::from_string_literal("Container does not exist");
    if (m_registry.pending_delete().contains_slow(id))
        return Error::from_string_literal("Container is being deleted");

    if (has_data_out_of_reach(id))
        return Error::from_string_literal("The data of the container cannot be loaded until the containers file is fixed");
    if (auto session = loaded_session(id))
        return session;
    if (keeps_data_in_memory_only() || !FileSystem::is_directory(container_directory(m_data_directory, id)))
        return RefPtr<BrowsingSession> {};

    return RefPtr<BrowsingSession> { TRY(session_for(id)) };
}

ErrorOr<ContainerSessions::DataToClear> ContainerSessions::prepare_to_clear_data(ContainerId const& id)
{
    if (defers_deleting_data()) {
        // NB: The mark from the start of the clear can be gone, as another browser that started since then has finished
        //     it. One that is there now can be of a clear of that browser, which takes it back if it fails.
        TRY(m_registry.mark_pending_clear(id));
        return DataToClear { .result = ClearContainerDataResult::Deferred, .session = nullptr };
    }

    auto session = TRY(session_with_data(id));
    if (lacks_a_store_on_disk(id))
        return Error::from_string_literal("The container has data that cannot be opened in this run");
    return DataToClear { .result = ClearContainerDataResult::Cleared, .session = move(session) };
}

ErrorOr<bool> ContainerSessions::mark_pending_clear(ContainerId const& id)
{
    if (keeps_data_in_memory_only())
        return false;
    TRY(m_registry.mark_pending_clear(id));
    return true;
}

ErrorOr<void> ContainerSessions::unmark_pending_clear(ContainerId const& id, ContainerRegistry::PendingClearMarks marks)
{
    // NB: A mark that was made before the containers file became unreadable is still in it, so not taking it back is an
    //     error. Otherwise, a container that keeps nothing on disk was not cleared there, and a mark that an earlier run
    //     left stays.
    if (keeps_data_in_memory_only() && !(m_registry_was_readable_at_start && m_registry.pending_clear().contains_slow(id)))
        return {};
    return m_registry.unmark_pending_clear(id, marks);
}

ErrorOr<void> ContainerSessions::did_drop_pending_page_state(ContainerId const& id)
{
    return m_registry.unmark_pending_page_state(id);
}

ErrorOr<ContainerSessions::Removal> ContainerSessions::prepare_to_remove(ContainerId const& id)
{
    if (!m_registry.find(id).has_value())
        return Error::from_string_literal("Container does not exist");

    TRY(m_registry.mark_pending_delete(id));
    auto result = defers_deleting_data() ? RemoveContainerResult::Deferred : RemoveContainerResult::Removed;
    return Removal { .result = result, .session = loaded_session(id) };
}

ErrorOr<RemoveContainerResult> ContainerSessions::finish_removal(ContainerId const& id)
{
    auto session = m_sessions.take(id);
    if (session.has_value())
        IndexedDBRegistry::the().remove_session((*session)->id());

    if (defers_deleting_data())
        return RemoveContainerResult::Deferred;

    // NB: A session that is still held could go on writing to the files of the container, or create them again. The
    //     container stays marked as being deleted, so the next start that has the profile to itself deletes them.
    if (!keeps_data_in_memory_only() && session.has_value() && (*session)->ref_count() > 1)
        return RemoveContainerResult::Deferred;

    auto directory = container_directory(m_data_directory, id);
    if (!keeps_data_in_memory_only() && FileSystem::exists(directory))
        TRY(FileSystem::remove(directory, FileSystem::RecursionMode::Allowed));
    TRY(m_registry.remove_container(id));
    return RemoveContainerResult::Removed;
}

void ContainerSessions::wipe_stores(BrowsingSession& session)
{
    auto since = UnixDateTime::earliest();
    session.cookie_jar->expire_cookies_accessed_since(since);
    session.storage_jar->remove_items_accessed_since(since);
    session.hsts_store->remove_policies_observed_since(since);
    session.authentication_store.remove_entries_created_since(since);
    if (auto& store = session.file_system_store)
        store->remove_storage_keys_modified_since(since);
    IndexedDBRegistry::the().clear_site_data_since(session, since);
    session.service_worker_registry->clear_site_data_since(since);
    session.permission_manager->reset_all_origins();
    session.trusted_certificates.clear();
    session.rejected_certificates.clear();
}

void ContainerSessions::for_each_session(Function<void(BrowsingSession&)> const& callback)
{
    for (auto& entry : m_sessions)
        callback(*entry.value);
}

Vector<NonnullRefPtr<BrowsingSession>> ContainerSessions::update_proxies()
{
    Vector<NonnullRefPtr<BrowsingSession>> changed;
    for (auto& [id, session] : m_sessions) {
        // NB: The session of a container that is gone keeps its proxy, so that what still runs never connects directly.
        auto container = m_registry.find(id);
        if (!container.has_value() || container->proxy == session->proxy)
            continue;
        session->proxy = container->proxy;
        changed.append(session);
    }
    return changed;
}

bool ContainerSessions::load_sessions_with_data()
{
    // NB: Without the containers file, the containers are stand-ins that do not have the data of the profile's own.
    //     Nor does a session show what is on disk if the database is disabled.
    auto shows_all_data = !keeps_data_in_memory_only();
    for (auto const& container : m_registry.containers()) {
        if (m_registry.pending_delete().contains_slow(container.id))
            continue;
        if (!FileSystem::is_directory(container_directory(m_data_directory, container.id)))
            continue;
        if (auto result = session_for(container.id); result.is_error()) {
            warnln("Unable to load the data of container \"{}\": {}", container.name, result.error());
            shows_all_data = false;
        }
        if (m_containers_with_stores_out_of_reach.contains(container.id))
            shows_all_data = false;
    }
    return shows_all_data;
}

}
