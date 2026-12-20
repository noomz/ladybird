/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/DirIterator.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/ContainerSessions.h>

namespace WebView {

ContainerSessions::ContainerSessions(ContainerRegistry registry, ByteString data_directory, PersistentSessionOptions options)
    : m_registry(move(registry))
    , m_data_directory(move(data_directory))
    , m_options(options)
{
}

ByteString ContainerSessions::container_directory(StringView data_directory, ContainerId const& id)
{
    return LexicalPath::join(data_directory, "Containers"sv, id.to_string()).string();
}

static ByteString cache_directory_in(StringView container_directory)
{
    return LexicalPath::join(container_directory, "Cache"sv).string();
}

Vector<ByteString> ContainerSessions::cache_directories(StringView data_directory)
{
    Vector<ByteString> directories;
    Core::DirIterator iterator(LexicalPath::join(data_directory, "Containers"sv).string(), Core::DirIterator::SkipParentAndBaseDir);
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
    if (m_registry.is_read_only() || m_options.disable_sql_database == DisableSQLDatabase::Yes) {
        session = create_memory_only_session();
    } else {
        auto directory = container_directory(m_data_directory, id);
        auto cache_directory = cache_directory_in(directory);
        auto permissions_file = LexicalPath::join(directory, "Permissions.json"sv).string();

        auto persistent_session = TRY(create_persistent_session({ .data_directory = move(directory), .permissions_file = move(permissions_file) }, m_options));
        if (persistent_session.database && !persistent_session.database_is_writable)
            warnln("Browsing database of container \"{}\" was created by a newer Ladybird version; its cookies, web storage, IndexedDB databases, service worker registrations, caches of the Cache API and HSTS policies will not be persisted this session", container->name);
        session = move(persistent_session.session);
        session->cache_directory = move(cache_directory);
    }

    auto result = session.release_nonnull();
    m_sessions.set(id, result);
    if (on_session_created)
        on_session_created(*result);
    return result;
}

void ContainerSessions::for_each_session(Function<void(BrowsingSession&)> const& callback)
{
    for (auto& entry : m_sessions)
        callback(*entry.value);
}

void ContainerSessions::load_sessions_with_data()
{
    for (auto const& container : m_registry.containers()) {
        if (m_sessions.contains(container.id) || m_registry.pending_delete().contains_slow(container.id))
            continue;
        if (!FileSystem::is_directory(container_directory(m_data_directory, container.id)))
            continue;
        if (auto result = session_for(container.id); result.is_error())
            warnln("Unable to load the data of container \"{}\": {}", container.name, result.error());
    }
}

}
