/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibURL/Forward.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SiteAssignment.h>

namespace WebView {

// The containers of a profile, kept in <config>/Containers.json. The order of the containers is the order the UI shows.
class WEBVIEW_API ContainerRegistry {
    AK_MAKE_NONCOPYABLE(ContainerRegistry);
    AK_MAKE_DEFAULT_MOVABLE(ContainerRegistry);

public:
    static constexpr int version = 1;
    static constexpr auto default_lock_timeout = AK::Duration::from_seconds(5);

    enum class LoadResult : u8 {
        // There was no file, so the default containers were written to a new one.
        Created,
        Loaded,
        // There was no file, but containers had data on disk, so they were listed again in a new file.
        Recovered,
        // The file could not be read or parsed. It is left alone, and the registry is read-only.
        Malformed,
    };

    struct State {
        Vector<Container> containers;
        Vector<SiteAssignment> assignments;
        // Containers that are being deleted. They are no longer shown and get no session, and the next browser that has
        // the profile to itself deletes what is left of them.
        Vector<ContainerId> pending_delete;
        // Containers whose data a browser that may share the profile was asked to clear. The next browser that has the
        // profile to itself clears it before it loads any container. A container is in it once for each request.
        Vector<ContainerId> pending_clear;
        // Containers that a start has cleared for an earlier run. What the UI keeps of the pages of their tabs is not in
        // their directories, so it is still to be dropped.
        Vector<ContainerId> pending_page_state;

        bool operator==(State const&) const = default;
    };

    // A profile whose Containers.json is gone, but whose containers left their directories in <data>/Containers/, gets
    // those containers back, with their IDs, rather than new ones whose start would sweep that data away.
    static ContainerRegistry load(ByteString config_directory, Optional<ByteString> data_directory = {}, AK::Duration lock_timeout = default_lock_timeout);

    // Where the containers of a profile keep their data, each in a directory named by its ID.
    static ByteString containers_directory(StringView data_directory);
    // The IDs of the directories in <data>/Containers/, ordered by ID. A name that is not an ID is no container's.
    static Vector<ContainerId> container_ids_on_disk(StringView data_directory);

    static Vector<Container> default_containers();

    LoadResult load_result() const { return m_load_result; }
    bool is_read_only() const { return m_is_read_only; }

    ByteString const& path() const { return m_path; }
    ByteString lock_path() const;

    Vector<Container> const& containers() const { return m_state.containers; }
    Vector<SiteAssignment> const& assignments() const { return m_state.assignments; }
    Vector<ContainerId> const& pending_delete() const { return m_state.pending_delete; }
    Vector<ContainerId> const& pending_clear() const { return m_state.pending_clear; }
    Vector<ContainerId> const& pending_page_state() const { return m_state.pending_page_state; }
    Optional<Container const&> find(ContainerId const&) const;

    // NB: The sites of a container that is being deleted no longer apply.
    Optional<SiteAssignment> assignment_for(URL::URL const&) const;

    // Each change takes the lock, reads the file again, changes what it read, and writes it back, so that another
    // browser that shares the profile does not lose its changes.
    ErrorOr<Container> create_container(String name, ContainerColor, ContainerIcon, bool is_isolated, Optional<HTTP::Proxy> proxy = {});
    // Adds a container that is called "Temporary n", with the lowest n that is free and a color that follows from it.
    ErrorOr<Container> create_temporary_container();
    // NB: Whether a container is temporary never changes, so the flag that is passed here is ignored.
    ErrorOr<void> update_container(Container const&);
    // The last step of a removal: drops the container, its sites, and what is pending for it.
    ErrorOr<void> remove_container(ContainerId const&);
    // The first step of a removal. A container that is being deleted gets no session, and a start that has the profile
    // to itself finishes the removal if this run does not.
    ErrorOr<void> mark_pending_delete(ContainerId const&);
    ErrorOr<void> move_container(ContainerId const&, size_t index);

    // A host key has at most one assignment for each path, and one without a path. Assigning the same again replaces the
    // assignment where it is in the list.
    ErrorOr<void> set_assignment(StringView host_key, ContainerId const&, bool never_ask, Optional<String> const& path = {});
    ErrorOr<void> remove_assignment(StringView host_key, Optional<String> const& path = {}, Optional<ContainerId> expected_container = {});

    // Changes the sites that extensions know, each a host for which there is an association (see SiteAssociation.h). All
    // assignments of the host change at once, and nothing is written if none does.
    ErrorOr<void> set_site_association(StringView site, ContainerId const&, Optional<bool> includes_subdomains);
    ErrorOr<void> remove_site_association(StringView site);

    // Each request to clear a container adds a mark of its own, so that one that fails takes back its own and not that
    // of another browser, which leaves its clear to the next start. A container that is being deleted cannot have its
    // data cleared.
    ErrorOr<void> mark_pending_clear(ContainerId const&);
    enum class PendingClearMarks : u8 {
        One,
        All,
    };
    ErrorOr<void> unmark_pending_clear(ContainerId const&, PendingClearMarks);
    // Calls the function with each container whose data is still to be cleared, under the lock. Each container that it
    // succeeds for is from then on one whose page state is still to be dropped. One that it fails for stays as it is,
    // for the next start to try again, and does not hold up the others.
    ErrorOr<void> finish_pending_clears(Function<ErrorOr<void>(ContainerId const&)> const& clear_data);
    ErrorOr<void> unmark_pending_page_state(ContainerId const&);

    // Calls the function, under the lock, with each container directory that is no container's or whose container is
    // being deleted, then drops the containers that were being deleted. Only a file that is there and parses is swept,
    // so a lost or broken file never costs a container its data. A failure leaves the file as it was.
    ErrorOr<void> sweep(StringView data_directory, Function<ErrorOr<void>(ContainerId const&)> const& delete_data);

    // Reads the file again. A file that has been fixed makes a read-only registry writable again.
    ErrorOr<void> reload();

    Function<void()> on_change;

private:
    ContainerRegistry(ByteString path, Optional<ByteString> data_directory, AK::Duration lock_timeout);

    enum class IfUnchanged : u8 {
        Write,
        DoNothing,
    };
    ErrorOr<void> mutate(Function<ErrorOr<void>(State&)>, IfUnchanged = IfUnchanged::Write);

    ByteString m_path;
    Optional<ByteString> m_data_directory;
    AK::Duration m_lock_timeout;
    State m_state;
    LoadResult m_load_result { LoadResult::Loaded };
    bool m_is_read_only { false };
};

}
