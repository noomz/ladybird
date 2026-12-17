/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ContainerRegistry.h>

using WebView::ContainerColor;
using WebView::ContainerIcon;
using WebView::ContainerRegistry;

static constexpr auto short_lock_timeout = AK::Duration::from_milliseconds(50);

static ByteString config_directory(Test::TemporaryDirectory const& directory)
{
    return directory.path().string();
}

static ByteString containers_path(Test::TemporaryDirectory const& directory)
{
    return directory.path().append("Containers.json"sv).string();
}

static ByteBuffer read_file(ByteString const& path)
{
    auto file = MUST(Core::File::open(path, Core::File::OpenMode::Read));
    return MUST(file->read_until_eof());
}

static ByteString read_text(ByteString const& path)
{
    auto contents = read_file(path);
    return ByteString { contents.bytes() };
}

static void write_file(ByteString const& path, StringView contents)
{
    auto file = MUST(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    MUST(file->write_until_depleted(contents.bytes()));
}

static bool file_exists(ByteString const& path)
{
    return !Core::System::stat(path).is_error();
}

static constexpr auto valid_file_with_extra_state = R"({
    "version": 1,
    "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false },
        { "id": "7c9e6679-7425-40de-944b-e07fc1f90ae7", "name": "Bank", "color": "green", "icon": "dollar", "is_isolated": true }
    ],
    "assignments": [
        { "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true },
        { "host_key": "bank.example", "container": "7c9e6679-7425-40de-944b-e07fc1f90ae7", "never_ask": false }
    ],
    "pending_delete": ["16fd2706-8baf-433b-82eb-8c7fada847da"]
})"sv;

TEST_CASE(v14_missing_file_seeds_defaults_and_persists)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));

    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Created);
    EXPECT(!registry.is_read_only());
    EXPECT(file_exists(containers_path(directory)));
    EXPECT(file_exists(registry.lock_path()));

    auto const& containers = registry.containers();
    EXPECT_EQ(containers.size(), 4u);
    EXPECT_EQ(containers[0].name, "Personal"sv);
    EXPECT_EQ(containers[0].color, ContainerColor::Blue);
    EXPECT_EQ(containers[0].icon, ContainerIcon::Fingerprint);
    EXPECT_EQ(containers[1].name, "Work"sv);
    EXPECT_EQ(containers[1].color, ContainerColor::Orange);
    EXPECT_EQ(containers[1].icon, ContainerIcon::Briefcase);
    EXPECT_EQ(containers[2].name, "Banking"sv);
    EXPECT_EQ(containers[2].color, ContainerColor::Green);
    EXPECT_EQ(containers[2].icon, ContainerIcon::Dollar);
    EXPECT_EQ(containers[3].name, "Shopping"sv);
    EXPECT_EQ(containers[3].color, ContainerColor::Pink);
    EXPECT_EQ(containers[3].icon, ContainerIcon::Cart);
    for (auto const& container : containers)
        EXPECT(!container.is_isolated);
}

TEST_CASE(v8_ids_are_stable_across_reload)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto first = ContainerRegistry::load(config_directory(directory));
    auto second = ContainerRegistry::load(config_directory(directory));

    EXPECT_EQ(second.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT_EQ(first.containers(), second.containers());
}

TEST_CASE(v14_crud_round_trips_through_the_file)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));

    size_t changes = 0;
    registry.on_change = [&] { ++changes; };

    auto created = TRY_OR_FAIL(registry.create_container("Travel"_string, ContainerColor::Turquoise, ContainerIcon::Vacation, true));
    EXPECT_EQ(registry.containers().size(), 5u);
    EXPECT_EQ(registry.containers().last(), created);

    auto updated = created;
    updated.name = "Trips"_string;
    updated.color = ContainerColor::Purple;
    updated.icon = ContainerIcon::Tree;
    updated.is_isolated = false;
    TRY_OR_FAIL(registry.update_container(updated));
    EXPECT_EQ(registry.find(created.id).value(), updated);

    auto personal = registry.containers()[0].id;
    TRY_OR_FAIL(registry.remove_container(personal));
    EXPECT(!registry.find(personal).has_value());

    TRY_OR_FAIL(registry.move_container(updated.id, 0));
    EXPECT_EQ(registry.containers()[0].id, updated.id);

    EXPECT_EQ(changes, 4u);

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.containers(), registry.containers());
    EXPECT_EQ(reloaded.containers().size(), 4u);
    EXPECT_EQ(reloaded.containers()[0], updated);
}

TEST_CASE(v14_invalid_changes_are_rejected)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto before = read_file(containers_path(directory));

    EXPECT(registry.create_container(String {}, ContainerColor::Red, ContainerIcon::Circle, false).is_error());

    auto unknown = registry.containers()[0];
    unknown.id = WebView::ContainerId::generate();
    EXPECT(registry.update_container(unknown).is_error());
    EXPECT(registry.remove_container(unknown.id).is_error());
    EXPECT(registry.move_container(unknown.id, 0).is_error());
    EXPECT(registry.move_container(registry.containers()[0].id, 4).is_error());

    auto unnamed = registry.containers()[0];
    unnamed.name = {};
    EXPECT(registry.update_container(unnamed).is_error());

    EXPECT_EQ(read_file(containers_path(directory)), before);
    EXPECT_EQ(registry.containers().size(), 4u);
}

TEST_CASE(v14_two_instances_do_not_lose_updates)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto first = ContainerRegistry::load(config_directory(directory));
    auto second = ContainerRegistry::load(config_directory(directory));

    auto from_first = TRY_OR_FAIL(first.create_container("First"_string, ContainerColor::Red, ContainerIcon::Gift, false));
    // NB: The second instance has not seen the first change, so it must read the file again before it writes.
    auto from_second = TRY_OR_FAIL(second.create_container("Second"_string, ContainerColor::Yellow, ContainerIcon::Food, false));
    EXPECT(second.find(from_first.id).has_value());

    // A container removed by one instance is not brought back by another that still has it.
    auto removed = first.containers()[0];
    TRY_OR_FAIL(first.remove_container(removed.id));
    auto renamed = removed;
    renamed.name = "Renamed"_string;
    EXPECT(second.update_container(renamed).is_error());

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT(reloaded.find(from_first.id).has_value());
    EXPECT(reloaded.find(from_second.id).has_value());
    EXPECT(!reloaded.find(removed.id).has_value());
    EXPECT_EQ(reloaded.containers().size(), 5u);
}

TEST_CASE(v14_assignments_and_pending_delete_survive_a_rewrite)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);

    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Loaded);
    auto assignments = registry.assignments();
    auto pending_delete = registry.pending_delete();
    EXPECT_EQ(assignments.size(), 2u);
    EXPECT_EQ(pending_delete.size(), 1u);

    TRY_OR_FAIL(registry.create_container("Extra"_string, ContainerColor::Toolbar, ContainerIcon::Chill, false));
    TRY_OR_FAIL(registry.move_container(registry.containers()[2].id, 0));

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.assignments().serialized(), assignments.serialized());
    EXPECT_EQ(reloaded.pending_delete(), pending_delete);
}

TEST_CASE(v14_removing_a_container_drops_its_assignments)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);

    auto registry = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(registry.remove_container(registry.containers()[0].id));

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.assignments().size(), 1u);
    EXPECT_EQ(reloaded.assignments()[0].as_object().get_string("host_key"sv), "bank.example"sv);
}

TEST_CASE(v8_created_ids_never_reuse_existing_or_pending_ids)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);

    auto registry = ContainerRegistry::load(config_directory(directory));
    for (size_t i = 0; i < 20; ++i) {
        auto created = TRY_OR_FAIL(registry.create_container("New"_string, ContainerColor::Blue, ContainerIcon::Circle, false));
        EXPECT(!registry.pending_delete().contains_slow(created.id));
    }

    HashTable<WebView::ContainerId> ids;
    for (auto const& container : registry.containers())
        EXPECT_EQ(ids.set(container.id), HashSetResult::InsertedNewEntry);
}

static void expect_malformed_file_is_left_alone(StringView contents)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), contents);

    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Malformed);
    EXPECT(registry.is_read_only());
    EXPECT_EQ(registry.containers().size(), 4u);
    EXPECT_EQ(registry.containers()[0].name, "Personal"sv);

    EXPECT(registry.create_container("Refused"_string, ContainerColor::Red, ContainerIcon::Fence, false).is_error());
    EXPECT(registry.remove_container(registry.containers()[0].id).is_error());
    EXPECT(registry.move_container(registry.containers()[0].id, 1).is_error());

    EXPECT_EQ(read_text(containers_path(directory)), contents);
}

TEST_CASE(v14_malformed_json_is_read_only)
{
    expect_malformed_file_is_left_alone("{ \"version\": 1, \"containers\": ["sv);
}

TEST_CASE(v14_empty_object_is_read_only)
{
    expect_malformed_file_is_left_alone("{}"sv);
}

TEST_CASE(v14_unknown_version_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 2, "containers": [], "assignments": [], "pending_delete": [] })"sv);
}

TEST_CASE(v14_duplicate_id_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "red", "icon": "gift", "is_isolated": false },
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "B", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [], "pending_delete": [] })"sv);
}

TEST_CASE(v14_bad_container_entry_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "mauve", "icon": "gift", "is_isolated": false }
    ], "assignments": [], "pending_delete": [] })"sv);
}

TEST_CASE(v14_bad_pending_delete_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [], "assignments": [], "pending_delete": ["../../etc"] })"sv);
}

TEST_CASE(v14_file_broken_by_another_instance_makes_changes_read_only)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));

    write_file(containers_path(directory), "not json"sv);
    EXPECT(registry.create_container("Refused"_string, ContainerColor::Red, ContainerIcon::Fence, false).is_error());
    EXPECT(registry.is_read_only());
    EXPECT_EQ(read_text(containers_path(directory)), "not json"sv);

    // A fixed file makes the registry writable again.
    write_file(containers_path(directory), valid_file_with_extra_state);
    TRY_OR_FAIL(registry.reload());
    EXPECT(!registry.is_read_only());
    TRY_OR_FAIL(registry.create_container("Allowed"_string, ContainerColor::Red, ContainerIcon::Fence, false));
    EXPECT_EQ(registry.containers().size(), 3u);
}

TEST_CASE(v14_held_lock_blocks_changes)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory), short_lock_timeout);
    auto before = read_file(containers_path(directory));

    {
        auto lock = MUST(Core::File::open(registry.lock_path(), Core::File::OpenMode::ReadWrite));
        EXPECT(MUST(lock->try_lock_until_closed()));

        EXPECT(registry.create_container("Blocked"_string, ContainerColor::Red, ContainerIcon::Pet, false).is_error());
        EXPECT_EQ(registry.containers().size(), 4u);
        EXPECT_EQ(read_file(containers_path(directory)), before);
    }

    TRY_OR_FAIL(registry.create_container("Allowed"_string, ContainerColor::Red, ContainerIcon::Pet, false));
}

TEST_CASE(v14_held_lock_keeps_missing_file_unseeded)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto lock_path = ByteString::formatted("{}.lock", containers_path(directory));
    auto lock = MUST(Core::File::open(lock_path, Core::File::OpenMode::ReadWrite));
    EXPECT(MUST(lock->try_lock_until_closed()));

    auto registry = ContainerRegistry::load(config_directory(directory), short_lock_timeout);
    EXPECT(registry.is_read_only());
    EXPECT(!file_exists(containers_path(directory)));
}

TEST_CASE(v14_save_leaves_no_temporary_file)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(registry.create_container("Extra"_string, ContainerColor::Red, ContainerIcon::Fruit, false));

    EXPECT(!file_exists(ByteString::formatted("{}.tmp", containers_path(directory))));

    auto json = MUST(JsonValue::from_string(read_file(containers_path(directory))));
    EXPECT_EQ(json.as_object().get_integer<i64>("version"sv), 1);
    EXPECT_EQ(json.as_object().get_array("containers"sv)->size(), 5u);
}
