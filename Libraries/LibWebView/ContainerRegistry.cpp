/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <LibCore/DirIterator.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/ContainerRegistry.h>
#include <LibWebView/SiteAssociation.h>

namespace WebView {

static constexpr auto containers_file_name = "Containers.json"sv;

static ErrorOr<ContainerRegistry::State> parse_state(StringView contents)
{
    auto json = TRY(JsonValue::from_string(contents));
    if (!json.is_object())
        return Error::from_string_literal("Containers file is not a JSON object");
    auto const& object = json.as_object();

    // NB: A file from a newer version is not understood, so it is not written over.
    auto version = object.get_integer<i64>("version"sv);
    if (!version.has_value() || *version != ContainerRegistry::version)
        return Error::from_string_literal("Containers file version is not supported");

    auto containers = object.get_array("containers"sv);
    if (!containers.has_value())
        return Error::from_string_literal("Containers file has no containers");
    auto assignments = object.get_array("assignments"sv);
    if (!assignments.has_value())
        return Error::from_string_literal("Containers file has no assignments");
    auto pending_delete = object.get_array("pending_delete"sv);
    if (!pending_delete.has_value())
        return Error::from_string_literal("Containers file has no pending deletes");

    // NB: Files written before data could be cleared have no pending clears.
    auto pending_clear = object.get_array("pending_clear"sv);
    // NB: Neither do files written before page state was dropped at the next start.
    auto pending_page_state = object.get_array("pending_page_state"sv);

    ContainerRegistry::State state;

    HashTable<ContainerId> seen_ids;
    for (auto const& value : containers->values()) {
        if (!value.is_object())
            return Error::from_string_literal("Container is not a JSON object");
        auto container = TRY(Container::from_json(value.as_object()));

        // NB: Container data lives in a directory named by the ID, so two containers may never share one.
        if (seen_ids.set(container.id) != HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("Container ID is used more than once");
        state.containers.append(move(container));
    }

    HashTable<String> seen_sites;
    for (auto const& value : assignments->values()) {
        if (!value.is_object())
            return Error::from_string_literal("Site assignment is not a JSON object");
        auto assignment = TRY(SiteAssignment::from_json(value.as_object()));

        // NB: A site opens in one container only, so it may be assigned only once.
        if (seen_sites.set(assignment.site()) != HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("Site is assigned more than once");
        if (!seen_ids.contains(assignment.container))
            return Error::from_string_literal("Site assignment container does not exist");
        state.assignments.append(move(assignment));
    }

    for (auto const& value : pending_delete->values()) {
        if (!value.is_string())
            return Error::from_string_literal("Pending delete is not a string");
        auto id = ContainerId::from_string(value.as_string());
        if (!id.has_value())
            return Error::from_string_literal("Pending delete is not a UUID");
        state.pending_delete.append(id.release_value());
    }

    if (pending_clear.has_value()) {
        for (auto const& value : pending_clear->values()) {
            if (!value.is_string())
                return Error::from_string_literal("Pending clear is not a string");
            auto id = ContainerId::from_string(value.as_string());
            if (!id.has_value())
                return Error::from_string_literal("Pending clear is not a UUID");
            state.pending_clear.append(id.release_value());
        }
    }

    if (pending_page_state.has_value()) {
        for (auto const& value : pending_page_state->values()) {
            if (!value.is_string())
                return Error::from_string_literal("Pending page state is not a string");
            auto id = ContainerId::from_string(value.as_string());
            if (!id.has_value())
                return Error::from_string_literal("Pending page state is not a UUID");
            state.pending_page_state.append(id.release_value());
        }
    }

    return state;
}

static String serialize_state(ContainerRegistry::State const& state)
{
    JsonArray containers;
    for (auto const& container : state.containers)
        containers.must_append(container.to_json());

    JsonArray assignments;
    for (auto const& assignment : state.assignments)
        assignments.must_append(assignment.to_json());

    JsonArray pending_delete;
    for (auto const& id : state.pending_delete)
        pending_delete.must_append(id.to_string());

    JsonArray pending_clear;
    for (auto const& id : state.pending_clear)
        pending_clear.must_append(id.to_string());

    JsonArray pending_page_state;
    for (auto const& id : state.pending_page_state)
        pending_page_state.must_append(id.to_string());

    JsonObject object;
    object.set("version"sv, ContainerRegistry::version);
    object.set("containers"sv, move(containers));
    object.set("assignments"sv, move(assignments));
    object.set("pending_delete"sv, move(pending_delete));
    object.set("pending_clear"sv, move(pending_clear));
    object.set("pending_page_state"sv, move(pending_page_state));
    return object.serialized();
}

// An empty result means there is no file.
static ErrorOr<Optional<ContainerRegistry::State>> read_state(ByteString const& path)
{
    auto file = Core::File::open(path, Core::File::OpenMode::Read);
    if (file.is_error()) {
        if (file.error().is_errno() && file.error().code() == ENOENT)
            return OptionalNone {};
        return file.release_error();
    }

    auto contents = TRY(file.value()->read_until_eof());
    return TRY(parse_state(contents));
}

static ErrorOr<void> write_state(ByteString const& path, ContainerRegistry::State const& state)
{
    // NB: The file is replaced by a rename, so a reader never sees a file that is half written.
    auto temporary_path = ByteString::formatted("{}.tmp", path);

    auto result = [&]() -> ErrorOr<void> {
        auto file = TRY(Core::File::open(temporary_path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        auto contents = serialize_state(state);
        TRY(file->write_until_depleted(contents.bytes()));
        return {};
    }();
    if (!result.is_error())
        result = Core::System::rename(temporary_path, path);

    if (result.is_error())
        (void)Core::System::unlink(temporary_path);
    return result;
}

// Holding the returned file holds the lock. The lock is on a file of its own, since a rename replaces Containers.json.
static ErrorOr<NonnullOwnPtr<Core::File>> take_lock(ByteString const& lock_path, AK::Duration timeout)
{
    auto lock_file = TRY(Core::File::open(lock_path, Core::File::OpenMode::ReadWrite));
    auto deadline = MonotonicTime::now() + timeout;

    for (;;) {
        if (TRY(lock_file->try_lock_until_closed()))
            return lock_file;
        if (MonotonicTime::now() >= deadline)
            return Error::from_string_literal("Timed out waiting for the containers lock");
        TRY(Core::System::sleep_ms(10));
    }
}

Vector<Container> ContainerRegistry::default_containers()
{
    auto container = [](StringView name, ContainerColor color, ContainerIcon icon) {
        return Container {
            .id = ContainerId::generate(),
            .name = MUST(String::from_utf8(name)),
            .color = color,
            .icon = icon,
            .is_isolated = false,
        };
    };

    return {
        container("Personal"sv, ContainerColor::Blue, ContainerIcon::Fingerprint),
        container("Work"sv, ContainerColor::Orange, ContainerIcon::Briefcase),
        container("Banking"sv, ContainerColor::Green, ContainerIcon::Dollar),
        container("Shopping"sv, ContainerColor::Pink, ContainerIcon::Cart),
    };
}

ContainerRegistry ContainerRegistry::load(ByteString config_directory, Optional<ByteString> data_directory, AK::Duration lock_timeout)
{
    ContainerRegistry registry { LexicalPath::join(config_directory, containers_file_name).string(), move(data_directory), lock_timeout };
    (void)registry.reload();
    return registry;
}

ContainerRegistry::ContainerRegistry(ByteString path, Optional<ByteString> data_directory, AK::Duration lock_timeout)
    : m_path(move(path))
    , m_data_directory(move(data_directory))
    , m_lock_timeout(lock_timeout)
{
}

ByteString ContainerRegistry::containers_directory(StringView data_directory)
{
    return LexicalPath::join(data_directory, "Containers"sv).string();
}

Vector<ContainerId> ContainerRegistry::container_ids_on_disk(StringView data_directory)
{
    Vector<ContainerId> ids;
    Core::DirIterator iterator(containers_directory(data_directory), Core::DirIterator::SkipParentAndBaseDir);
    while (iterator.has_next()) {
        auto path = iterator.next_full_path();
        auto id = ContainerId::from_string(LexicalPath::basename(path));
        if (id.has_value() && FileSystem::is_directory(path))
            ids.append(id.release_value());
    }
    quick_sort(ids, [](auto const& a, auto const& b) { return a.to_string() < b.to_string(); });
    return ids;
}

static Vector<Container> recovered_containers(Vector<ContainerId> ids)
{
    Vector<Container> containers;
    for (auto& id : ids) {
        containers.append({
            .id = move(id),
            .name = MUST(String::formatted("Recovered {}", containers.size() + 1)),
            .color = ContainerColor::Toolbar,
            .icon = ContainerIcon::Circle,
            .is_isolated = false,
        });
    }
    return containers;
}

ByteString ContainerRegistry::lock_path() const
{
    return ByteString::formatted("{}.lock", m_path);
}

Optional<Container const&> ContainerRegistry::find(ContainerId const& id) const
{
    return m_state.containers.first_matching([&](auto const& container) { return container.id == id; });
}

Optional<SiteAssignment> ContainerRegistry::assignment_for(URL::URL const& url) const
{
    // NB: These are left out before matching, so that they do not hide a wildcard that still applies.
    auto assignments = m_state.assignments;
    assignments.remove_all_matching([&](auto const& assignment) { return m_state.pending_delete.contains_slow(assignment.container); });
    return assignment_for_url(assignments, url);
}

ErrorOr<void> ContainerRegistry::reload()
{
    auto result = [&]() -> ErrorOr<LoadResult> {
        TRY(Core::Directory::create(LexicalPath { m_path }.parent(), Core::Directory::CreateDirectories::Yes));
        auto lock = TRY(take_lock(lock_path(), m_lock_timeout));

        if (auto state = TRY(read_state(m_path)); state.has_value()) {
            m_state = state.release_value();
            return LoadResult::Loaded;
        }

        // NB: The file is looked for again under the lock, so two browsers that start together do not both seed it. Nor
        //     is it seeded while containers have data on disk, as new IDs would make the next start sweep that data.
        auto ids_on_disk = m_data_directory.has_value() ? container_ids_on_disk(*m_data_directory) : Vector<ContainerId> {};
        auto is_recovered = !ids_on_disk.is_empty();
        auto containers = is_recovered ? recovered_containers(move(ids_on_disk)) : default_containers();

        State state { .containers = move(containers), .assignments = {}, .pending_delete = {}, .pending_clear = {}, .pending_page_state = {} };
        TRY(write_state(m_path, state));
        m_state = move(state);
        return is_recovered ? LoadResult::Recovered : LoadResult::Created;
    }();

    if (result.is_error()) {
        warnln("Unable to load {}, so containers cannot be changed until it is fixed: {}", m_path, result.error());

        // NB: The containers are still usable for this run, but nothing is written, so the file stays as it was.
        m_state = State { .containers = default_containers(), .assignments = {}, .pending_delete = {}, .pending_clear = {}, .pending_page_state = {} };
        m_load_result = LoadResult::Malformed;
        m_is_read_only = true;
    } else {
        m_load_result = result.value();
        m_is_read_only = false;
    }

    if (on_change)
        on_change();

    if (result.is_error())
        return result.release_error();
    return {};
}

ErrorOr<void> ContainerRegistry::mutate(Function<ErrorOr<void>(State&)> change, IfUnchanged if_unchanged)
{
    if (m_is_read_only)
        return Error::from_string_literal("Containers are read-only until the containers file is fixed");

    auto lock = TRY(take_lock(lock_path(), m_lock_timeout));

    auto read_result = read_state(m_path);
    if (read_result.is_error()) {
        warnln("Unable to read {}, so containers cannot be changed until it is fixed: {}", m_path, read_result.error());
        m_load_result = LoadResult::Malformed;
        m_is_read_only = true;
        // NB: Whoever shows the containers learns that they cannot be changed any more.
        if (on_change)
            on_change();
        return read_result.release_error();
    }

    // NB: Another browser may have changed the file since it was last read, so the change is made to what is there now.
    // NB: If the file is gone, there is always something to write, or it would stay gone.
    auto has_file = read_result.value().has_value();
    auto state = read_result.value().value_or(m_state);
    auto state_before = if_unchanged == IfUnchanged::DoNothing && has_file ? Optional<State> { state } : OptionalNone {};
    TRY(change(state));
    if (state_before == state) {
        // NB: What another browser changed is news here all the same.
        if (state == m_state)
            return {};
    } else {
        TRY(write_state(m_path, state));
    }

    m_state = move(state);
    if (on_change)
        on_change();
    return {};
}

static Optional<size_t> index_of(ContainerRegistry::State const& state, ContainerId const& id)
{
    return state.containers.find_first_index_if([&](auto const& container) { return container.id == id; });
}

static ContainerId generate_unused_id(ContainerRegistry::State const& state)
{
    auto id = ContainerId::generate();

    // NB: An ID is never used twice, not even the ID of a container that is being deleted.
    while (index_of(state, id).has_value() || state.pending_delete.contains_slow(id))
        id = ContainerId::generate();
    return id;
}

ErrorOr<Container> ContainerRegistry::create_container(String name, ContainerColor color, ContainerIcon icon, bool is_isolated, Optional<HTTP::Proxy> proxy)
{
    if (name.is_empty())
        return Error::from_string_literal("Container has no name");

    Optional<Container> created;

    TRY(mutate([&](State& state) -> ErrorOr<void> {
        created = Container { .id = generate_unused_id(state), .name = name, .color = color, .icon = icon, .is_isolated = is_isolated, .proxy = proxy };
        state.containers.append(*created);
        return {};
    }));

    return created.release_value();
}

ErrorOr<Container> ContainerRegistry::create_temporary_container()
{
    // NB: The last color is that of the toolbar, which does not make the tabs of a container stand out.
    static constexpr auto color_count = to_underlying(ContainerColor::Toolbar);

    Optional<Container> created;

    TRY(mutate([&](State& state) -> ErrorOr<void> {
        // NB: A container that is being deleted is no longer listed, so its name is free.
        auto is_taken = [&](String const& name) {
            return any_of(state.containers, [&](auto const& container) {
                return container.name == name && !state.pending_delete.contains_slow(container.id);
            });
        };
        size_t number = 1;
        auto name = MUST(String::formatted("Temporary {}", number));
        while (is_taken(name))
            name = MUST(String::formatted("Temporary {}", ++number));

        created = Container {
            .id = generate_unused_id(state),
            .name = move(name),
            .color = static_cast<ContainerColor>((number - 1) % color_count),
            .icon = ContainerIcon::Circle,
            .is_temporary = true,
        };
        state.containers.append(*created);
        return {};
    }));

    return created.release_value();
}

ErrorOr<void> ContainerRegistry::update_container(Container const& container)
{
    if (container.name.is_empty())
        return Error::from_string_literal("Container has no name");

    return mutate([&](State& state) -> ErrorOr<void> {
        // NB: A container that is being deleted is no longer listed, so it is not there to change.
        auto index = index_of(state, container.id);
        if (!index.has_value() || state.pending_delete.contains_slow(container.id))
            return Error::from_string_literal("Container does not exist");

        // NB: An editor may not know of the flag, and dropping it would keep the container for good.
        auto& stored = state.containers[*index];
        auto is_temporary = stored.is_temporary;
        stored = container;
        stored.is_temporary = is_temporary;
        return {};
    });
}

ErrorOr<void> ContainerRegistry::remove_container(ContainerId const& id)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        auto index = index_of(state, id);
        if (!index.has_value())
            return Error::from_string_literal("Container does not exist");

        state.containers.remove(*index);
        state.pending_delete.remove_all_matching([&](auto const& pending_id) { return pending_id == id; });
        state.pending_clear.remove_all_matching([&](auto const& pending_id) { return pending_id == id; });
        state.pending_page_state.remove_all_matching([&](auto const& pending_id) { return pending_id == id; });
        state.assignments.remove_all_matching([&](auto const& assignment) { return assignment.container == id; });
        return {};
    });
}

ErrorOr<void> ContainerRegistry::move_container(ContainerId const& id, size_t new_index)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        auto index = index_of(state, id);
        if (!index.has_value() || state.pending_delete.contains_slow(id))
            return Error::from_string_literal("Container does not exist");

        // NB: The UI counts only visible containers. Resolve the destination after re-reading the file under the lock.
        size_t visible_index = 0;
        auto destination = state.containers.find_first_index_if([&](auto const& container) {
            return !state.pending_delete.contains_slow(container.id) && visible_index++ == new_index;
        });
        if (!destination.has_value())
            return Error::from_string_literal("Container index is out of range");

        auto container = state.containers.take(*index);
        state.containers.insert(*destination, move(container));
        return {};
    });
}

static ErrorOr<Optional<String>> canonical_path(Optional<String> const& path)
{
    if (!path.has_value())
        return Optional<String> {};
    return parse_assignment_path(*path);
}

ErrorOr<void> ContainerRegistry::set_assignment(StringView host_key, ContainerId const& container, bool never_ask, Optional<String> const& path)
{
    auto canonical_host_key = parse_host_key(host_key);
    if (!canonical_host_key.has_value())
        return Error::from_string_literal("Site assignment host key is not valid");
    if (is_wildcard_of_public_suffix(*canonical_host_key))
        return Error::from_string_literal("Site assignment wildcard covers a public suffix");
    SiteAssignment assignment { .host_key = canonical_host_key.release_value(), .container = container, .never_ask = never_ask, .path = TRY(canonical_path(path)) };

    return mutate([&](State& state) -> ErrorOr<void> {
        // NB: A container that is being deleted must not gain sites, or they would outlive it.
        if (!index_of(state, container).has_value() || state.pending_delete.contains_slow(container))
            return Error::from_string_literal("Container does not exist");

        auto index = state.assignments.find_first_index_if([&](auto const& existing) { return existing.host_key == assignment.host_key && existing.path == assignment.path; });
        if (index.has_value())
            state.assignments[*index] = move(assignment);
        else
            state.assignments.append(move(assignment));
        return {};
    });
}

ErrorOr<void> ContainerRegistry::remove_assignment(StringView host_key, Optional<String> const& path, Optional<ContainerId> expected_container)
{
    auto canonical_host_key = parse_host_key(host_key);
    if (!canonical_host_key.has_value())
        return Error::from_string_literal("Site assignment host key is not valid");
    auto path_to_remove = TRY(canonical_path(path));

    return mutate([&](State& state) -> ErrorOr<void> {
        auto index = state.assignments.find_first_index_if([&](auto const& assignment) { return assignment.host_key == *canonical_host_key && assignment.path == path_to_remove; });
        if (!index.has_value())
            return Error::from_string_literal("Site assignment does not exist");

        // NB: The site may have moved while the container's site list was open.
        auto const& container = state.assignments[*index].container;
        if (expected_container.has_value() && (container != *expected_container || state.pending_delete.contains_slow(container)))
            return Error::from_string_literal("Site is no longer assigned to this container");

        state.assignments.remove(*index);
        return {};
    });
}

ErrorOr<void> ContainerRegistry::set_site_association(StringView site, ContainerId const& container, Optional<bool> includes_subdomains)
{
    auto host = parse_site(site);
    if (!host.has_value())
        return Error::from_string_literal("Site is not valid");
    if (includes_subdomains == true && !site_can_include_subdomains(*host))
        return Error::from_string_literal("Site cannot include subdomains");

    return mutate([&](State& state) -> ErrorOr<void> {
        if (!index_of(state, container).has_value() || state.pending_delete.contains_slow(container))
            return Error::from_string_literal("Container does not exist");

        // NB: The sites of a container that is being deleted no longer apply, so they do not count as associations.
        state.assignments.remove_all_matching([&](auto const& assignment) { return is_assignment_of_site(assignment, *host) && state.pending_delete.contains_slow(assignment.container); });
        apply_site_association(state.assignments, *host, container, includes_subdomains);
        return {};
    },
        IfUnchanged::DoNothing);
}

ErrorOr<void> ContainerRegistry::remove_site_association(StringView site)
{
    auto host = parse_site(site);
    if (!host.has_value())
        return Error::from_string_literal("Site is not valid");

    return mutate([&](State& state) -> ErrorOr<void> {
        state.assignments.remove_all_matching([&](auto const& assignment) { return is_assignment_of_site(assignment, *host); });
        return {};
    },
        IfUnchanged::DoNothing);
}

ErrorOr<void> ContainerRegistry::mark_pending_delete(ContainerId const& id)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        if (!index_of(state, id).has_value())
            return Error::from_string_literal("Container does not exist");
        if (!state.pending_delete.contains_slow(id))
            state.pending_delete.append(id);
        return {};
    });
}

ErrorOr<void> ContainerRegistry::sweep(StringView data_directory, Function<ErrorOr<void>(ContainerId const&)> const& delete_data)
{
    if (m_is_read_only)
        return Error::from_string_literal("Containers are read-only until the containers file is fixed");

    auto lock = TRY(take_lock(lock_path(), m_lock_timeout));

    // NB: Unlike a change, the sweep never falls back to what was read before: it deletes what the file does not list.
    auto read_result = read_state(m_path);
    if (read_result.is_error()) {
        warnln("Unable to read {}, so containers cannot be changed until it is fixed: {}", m_path, read_result.error());
        m_load_result = LoadResult::Malformed;
        m_is_read_only = true;
        return read_result.release_error();
    }
    if (!read_result.value().has_value())
        return Error::from_string_literal("Containers file is gone, so nothing is swept");
    auto state = read_result.release_value().release_value();

    for (auto const& id : container_ids_on_disk(data_directory)) {
        if (!index_of(state, id).has_value() || state.pending_delete.contains_slow(id))
            TRY(delete_data(id));
    }

    if (!state.pending_delete.is_empty()) {
        auto is_deleted = [&](ContainerId const& id) { return state.pending_delete.contains_slow(id); };
        state.containers.remove_all_matching([&](auto const& container) { return is_deleted(container.id); });
        state.assignments.remove_all_matching([&](auto const& assignment) { return is_deleted(assignment.container); });
        state.pending_clear.remove_all_matching(is_deleted);
        state.pending_page_state.remove_all_matching(is_deleted);
        state.pending_delete.clear();
        TRY(write_state(m_path, state));
    }

    m_state = move(state);
    if (on_change)
        on_change();
    return {};
}

ErrorOr<bool> ContainerRegistry::mark_pending_clear(ContainerId const& id)
{
    auto was_marked = false;
    TRY(mutate([&](State& state) -> ErrorOr<void> {
        if (!index_of(state, id).has_value() || state.pending_delete.contains_slow(id))
            return Error::from_string_literal("Container does not exist");
        was_marked = state.pending_clear.contains_slow(id);
        if (!was_marked)
            state.pending_clear.append(id);
        return {};
    },
        IfUnchanged::DoNothing));
    return !was_marked;
}

ErrorOr<void> ContainerRegistry::unmark_pending_clear(ContainerId const& id)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        state.pending_clear.remove_all_matching([&](auto const& pending_id) { return pending_id == id; });
        return {};
    },
        IfUnchanged::DoNothing);
}

ErrorOr<void> ContainerRegistry::finish_pending_clears(Function<ErrorOr<void>(ContainerId const&)> const& clear_data)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        Vector<ContainerId> still_pending;
        for (auto const& id : state.pending_clear) {
            // NB: The data of a container that is gone or being deleted is left to its removal.
            if (!index_of(state, id).has_value() || state.pending_delete.contains_slow(id))
                continue;
            if (clear_data(id).is_error()) {
                still_pending.append(id);
                continue;
            }
            if (!state.pending_page_state.contains_slow(id))
                state.pending_page_state.append(id);
        }
        state.pending_clear = move(still_pending);
        return {};
    });
}

ErrorOr<void> ContainerRegistry::unmark_pending_page_state(ContainerId const& id)
{
    return mutate([&](State& state) -> ErrorOr<void> {
        state.pending_page_state.remove_all_matching([&](auto const& pending_id) { return pending_id == id; });
        return {};
    },
        IfUnchanged::DoNothing);
}

}
