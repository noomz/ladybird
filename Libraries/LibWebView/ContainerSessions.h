/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/NonnullRefPtr.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerRegistry.h>
#include <LibWebView/Export.h>
#include <LibWebView/PersistentSession.h>

namespace WebView {

// The browsing sessions of the containers of a profile. A container keeps its data in <data>/Containers/<id>/, and its
// session is created the first time it is asked for.
class WEBVIEW_API ContainerSessions {
    AK_MAKE_NONCOPYABLE(ContainerSessions);
    AK_MAKE_NONMOVABLE(ContainerSessions);

public:
    AK_ALLOC_WITH_KMALLOC;

    // A profile that no other browser may be using is first swept of the data of containers that are gone or being
    // deleted, then has the data of each container cleared whose clearing was deferred.
    ContainerSessions(ContainerRegistry, ByteString data_directory, PersistentSessionOptions);

    static ByteString container_directory(StringView data_directory, ContainerId const&);

    // The directories that containers keep their disk caches in, including those of containers that are gone but whose
    // directories are still on disk.
    static Vector<ByteString> cache_directories(StringView data_directory);

    ContainerRegistry& registry() { return m_registry; }
    ContainerRegistry const& registry() const { return m_registry; }

    // A container that does not exist, or that is being deleted, is an error, and nothing is written to disk for it.
    ErrorOr<NonnullRefPtr<BrowsingSession>> session_for(ContainerId const&);

    // The session of the container if it was created, without creating it.
    RefPtr<BrowsingSession> loaded_session(ContainerId const&);

    // Load a dormant container's data without creating a directory for an unused container.
    ErrorOr<RefPtr<BrowsingSession>> session_with_data(ContainerId const&);

    // What clearing the data of a container needs: the session whose stores are to be wiped, which is created for a
    // container that has data on disk, or none if there is nothing to clear now. Clearing a profile that may be in use
    // by another browser is deferred.
    struct DataToClear {
        ClearContainerDataResult result;
        RefPtr<BrowsingSession> session;
    };
    ErrorOr<DataToClear> prepare_to_clear_data(ContainerId const&);
    // Marks the container as one whose data is still to be cleared, so that the next start that has the profile to
    // itself clears what this run does not, and tells whether this added the mark. A container that keeps nothing on
    // disk is not marked.
    ErrorOr<bool> mark_pending_clear(ContainerId const&);
    ErrorOr<void> unmark_pending_clear(ContainerId const&, ContainerRegistry::PendingClearMarks);
    // The UI has dropped what it keeps of the pages of the tabs of a container that a start cleared for an earlier run
    // (see ContainerRegistry::State::pending_page_state), so the container is no longer one that waits for it.
    ErrorOr<void> did_drop_pending_page_state(ContainerId const&);

    // What removing a container needs: the session to stop, if it was created. The container is marked as being deleted
    // first, so that it gets no session from now on, and a later start finishes what this run does not.
    struct Removal {
        RemoveContainerResult result;
        RefPtr<BrowsingSession> session;
    };
    ErrorOr<Removal> prepare_to_remove(ContainerId const&);
    // Drops the session of the container, then, unless another browser may be using the profile, deletes its directory
    // and the container. What uses the session must be stopped first, as nothing may hold it once it is dropped.
    // NB: Data that is still in use, or that another browser may be using, is deleted on the next start that has the
    //     profile to itself, so the removal is deferred.
    ErrorOr<RemoveContainerResult> finish_removal(ContainerId const&);

    // Whether another browser may be using the profile, so that nothing of it is deleted now.
    bool defers_deleting_data() const;

    // Wipes what each store of the session keeps, in memory and on disk. The disk cache is left to its RequestServers.
    static void wipe_stores(BrowsingSession&);

    // The sessions created so far.
    void for_each_session(Function<void(BrowsingSession&)> const&);

    // Creates the session of each container that has a directory, so that clearing data also reaches containers no
    // tab has used this run. A container without a directory has nothing to clear and does not get one. Returns whether
    // the sessions show all that the containers of the profile have on disk, with no store that is in memory instead.
    bool load_sessions_with_data();

    // Whether a session on disk was created for each container of the profile that has data there. A container whose
    // session keeps its data in memory has data that no clearing of this run reaches.
    bool has_sessions_for_all_data_on_disk() const;

    // Gives each session created so far the proxy that its container has now, and returns those whose proxy changed.
    Vector<NonnullRefPtr<BrowsingSession>> update_proxies();

    Function<void(ContainerId const&, BrowsingSession&)> on_session_created;

private:
    bool keeps_data_in_memory_only() const;
    bool has_data_out_of_reach(ContainerId const&) const;
    bool lacks_a_store_on_disk(ContainerId const&) const;
    void sweep();
    void finish_pending_clears();

    ContainerRegistry m_registry;
    // Whether the containers are those of the profile, and not the stand-ins of a file that could not be read.
    bool m_registry_was_readable_at_start { false };
    ByteString m_data_directory;
    PersistentSessionOptions m_options;
    HashMap<ContainerId, NonnullRefPtr<BrowsingSession>> m_sessions;
    // The containers whose session lacks a store that is on disk, as when another browser holds it.
    HashTable<ContainerId> m_containers_with_stores_out_of_reach;
    // The containers that got a session in memory, because the containers file could not be read.
    HashTable<ContainerId> m_containers_with_session_in_memory;
};

}
