/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/JsonArray.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>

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
        // The file could not be read or parsed. It is left alone, and the registry is read-only.
        Malformed,
    };

    struct State {
        Vector<Container> containers;
        // NB: Site assignments and pending deletes belong to later work. They are kept as they are on every write.
        JsonArray assignments;
        Vector<ContainerId> pending_delete;
    };

    static ContainerRegistry load(ByteString config_directory, AK::Duration lock_timeout = default_lock_timeout);

    static Vector<Container> default_containers();

    LoadResult load_result() const { return m_load_result; }
    bool is_read_only() const { return m_is_read_only; }

    ByteString const& path() const { return m_path; }
    ByteString lock_path() const;

    Vector<Container> const& containers() const { return m_state.containers; }
    JsonArray const& assignments() const { return m_state.assignments; }
    Vector<ContainerId> const& pending_delete() const { return m_state.pending_delete; }
    Optional<Container const&> find(ContainerId const&) const;

    // Each change takes the lock, reads the file again, changes what it read, and writes it back, so that another
    // browser that shares the profile does not lose its changes.
    ErrorOr<Container> create_container(String name, ContainerColor, ContainerIcon, bool is_isolated);
    ErrorOr<void> update_container(Container const&);
    ErrorOr<void> remove_container(ContainerId const&);
    ErrorOr<void> move_container(ContainerId const&, size_t index);

    // Reads the file again. A file that has been fixed makes a read-only registry writable again.
    ErrorOr<void> reload();

    Function<void()> on_change;

private:
    ContainerRegistry(ByteString path, AK::Duration lock_timeout);

    ErrorOr<void> mutate(Function<ErrorOr<void>(State&)>);

    ByteString m_path;
    AK::Duration m_lock_timeout;
    State m_state;
    LoadResult m_load_result { LoadResult::Loaded };
    bool m_is_read_only { false };
};

}
