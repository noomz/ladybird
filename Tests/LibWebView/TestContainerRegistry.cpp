/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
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

// NB: The data directory does not exist until something is written to it.
static ByteString data_directory(Test::TemporaryDirectory const& directory)
{
    return directory.path().append("data"sv).string();
}

static ByteString make_data_directory(Test::TemporaryDirectory const& directory, StringView name)
{
    auto path = LexicalPath::join(ContainerRegistry::containers_directory(data_directory(directory)), name).string();
    MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
    return path;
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

TEST_CASE(v34_temporary_containers_take_the_lowest_free_number)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));

    Vector<WebView::Container> created;
    for (size_t i = 0; i < 9; ++i)
        created.append(TRY_OR_FAIL(registry.create_temporary_container()));
    EXPECT_EQ(created[0].name, "Temporary 1"sv);
    EXPECT_EQ(created[1].name, "Temporary 2"sv);
    EXPECT_EQ(created[8].name, "Temporary 9"sv);
    for (auto const& container : created) {
        EXPECT(container.is_temporary);
        EXPECT_EQ(container.icon, ContainerIcon::Circle);
        EXPECT(container.color != ContainerColor::Toolbar);
    }
    EXPECT(created[0].color != created[1].color);
    EXPECT_EQ(created[0].color, created[8].color);
    EXPECT_EQ(registry.containers().last(), created[8]);

    // The name of a container that is gone or being deleted is free again, with its color.
    TRY_OR_FAIL(registry.remove_container(created[2].id));
    TRY_OR_FAIL(registry.mark_pending_delete(created[1].id));
    auto second = TRY_OR_FAIL(registry.create_temporary_container());
    EXPECT_EQ(second.name, "Temporary 2"sv);
    EXPECT_EQ(second.color, created[1].color);
    EXPECT(second.id != created[1].id);
    EXPECT_EQ(TRY_OR_FAIL(registry.create_temporary_container()).name, "Temporary 3"sv);
    EXPECT_EQ(TRY_OR_FAIL(registry.create_temporary_container()).name, "Temporary 10"sv);
}

TEST_CASE(v34_temporary_flag_survives_a_reload_and_an_edit)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    // Files written before containers could be temporary have no flag, and those of other containers stay that way.
    auto seeded_file = read_file(containers_path(directory));
    EXPECT(!StringView { seeded_file.bytes() }.contains("is_temporary"sv));

    auto created = TRY_OR_FAIL(registry.create_temporary_container());
    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT_EQ(reloaded.find(created.id).value(), created);
    EXPECT(!reloaded.containers()[0].is_temporary);

    // The editor of about:containers sends what its form holds, which has no flag.
    auto edited = created;
    edited.name = "Shopping trip"_string;
    edited.is_temporary = false;
    TRY_OR_FAIL(reloaded.update_container(edited));
    EXPECT_EQ(reloaded.find(created.id)->name, "Shopping trip"sv);
    EXPECT(reloaded.find(created.id)->is_temporary);

    // Nor does an edit make a container temporary.
    auto ordinary = reloaded.containers()[0];
    ordinary.is_temporary = true;
    TRY_OR_FAIL(reloaded.update_container(ordinary));
    EXPECT(!reloaded.find(ordinary.id)->is_temporary);

    auto json = created.to_json();
    json.set("is_temporary"sv, "true"sv);
    EXPECT(WebView::Container::from_json(json).is_error());
}

TEST_CASE(v34_read_only_registry_creates_no_temporary_container)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), "broken"sv);
    auto broken_file = read_file(containers_path(directory));
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT(registry.is_read_only());
    auto count = registry.containers().size();

    EXPECT(registry.create_temporary_container().is_error());
    EXPECT_EQ(registry.containers().size(), count);
    EXPECT_EQ(read_file(containers_path(directory)), broken_file);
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

TEST_CASE(v9_move_container_counts_only_visible_containers)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto original = registry.containers();
    auto other = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(other.mark_pending_delete(original[1].id));

    EXPECT(registry.move_container(original[1].id, 0).is_error());
    EXPECT(registry.move_container(original[0].id, 3).is_error());
    TRY_OR_FAIL(registry.move_container(original[0].id, 1));
    EXPECT_EQ(registry.containers(), (Vector { original[1], original[2], original[0], original[3] }));
    TRY_OR_FAIL(registry.move_container(original[3].id, 1));
    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.containers(), (Vector { original[1], original[2], original[3], original[0] }));
    EXPECT_EQ(reloaded.pending_delete(), Vector { original[1].id });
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
    EXPECT_EQ(reloaded.assignments(), assignments);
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
    EXPECT_EQ(reloaded.assignments()[0].host_key, "bank.example"sv);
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
    auto registry = ContainerRegistry::load(config_directory(directory), {}, short_lock_timeout);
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

    auto registry = ContainerRegistry::load(config_directory(directory), {}, short_lock_timeout);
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

static constexpr auto work_id = "0f8fad5b-d9cb-469f-a165-70867728950e"sv;
static constexpr auto bank_id = "7c9e6679-7425-40de-944b-e07fc1f90ae7"sv;

static WebView::ContainerId id(StringView value)
{
    return *WebView::ContainerId::from_string(value);
}

static URL::URL url(StringView value)
{
    return *URL::Parser::basic_parse(value);
}

TEST_CASE(v12_assignment_lookup_is_exact)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));

    auto assignment = registry.assignment_for(url("https://EXAMPLE.com/login"sv));
    EXPECT(assignment.has_value());
    EXPECT_EQ(assignment->container, id(work_id));
    EXPECT(assignment->never_ask);

    // NB: http and https share a host key, as long as neither has a port that is not the default.
    EXPECT(registry.assignment_for(url("http://example.com/"sv)).has_value());
    EXPECT(registry.assignment_for(url("https://example.com:443/"sv)).has_value());

    EXPECT(!registry.assignment_for(url("https://www.example.com/"sv)).has_value());
    EXPECT(!registry.assignment_for(url("https://example.com:8443/"sv)).has_value());
    EXPECT(!registry.assignment_for(url("http://example.com:443/"sv)).has_value());
    EXPECT(!registry.assignment_for(url("https://com/"sv)).has_value());
    EXPECT(!registry.assignment_for(url("ws://example.com/"sv)).has_value());
}

TEST_CASE(v12_set_assignment_canonicalizes_and_persists)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));

    TRY_OR_FAIL(registry.set_assignment("Mail.EXAMPLE:8080"sv, id(bank_id), false));
    EXPECT_EQ(registry.assignments().size(), 3u);
    EXPECT_EQ(registry.assignments()[2].host_key, "mail.example:8080"sv);

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.assignments(), registry.assignments());
    EXPECT(reloaded.assignment_for(url("http://mail.example:8080/inbox"sv)).has_value());
}

TEST_CASE(v12_assigning_a_host_again_replaces_it_in_place)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));

    TRY_OR_FAIL(registry.set_assignment("EXAMPLE.COM"sv, id(bank_id), false));

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.assignments().size(), 2u);
    EXPECT_EQ(reloaded.assignments()[0].host_key, "example.com"sv);
    EXPECT_EQ(reloaded.assignments()[0].container, id(bank_id));
    EXPECT(!reloaded.assignments()[0].never_ask);
    EXPECT_EQ(reloaded.assignments()[1].host_key, "bank.example"sv);
}

TEST_CASE(v12_remove_assignment)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));

    TRY_OR_FAIL(registry.remove_assignment("Example.com"sv));
    EXPECT(registry.remove_assignment("example.com"sv).is_error());
    EXPECT(registry.remove_assignment("not a host"sv).is_error());

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.assignments().size(), 1u);
    EXPECT_EQ(reloaded.assignments()[0].host_key, "bank.example"sv);
    EXPECT(!reloaded.assignment_for(url("https://example.com/"sv)).has_value());
}

TEST_CASE(v14_removing_a_site_checks_its_container_after_rereading)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto first = ContainerRegistry::load(config_directory(directory));
    auto work = first.containers()[0].id;
    auto other = first.containers()[1].id;
    TRY_OR_FAIL(first.set_assignment("example.com"sv, work, false));

    auto second = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(second.set_assignment("example.com"sv, other, true));
    EXPECT(first.remove_assignment("example.com"sv, {}, work).is_error());
    TRY_OR_FAIL(first.reload());
    EXPECT_EQ(first.assignments(), second.assignments());
    TRY_OR_FAIL(first.remove_assignment("Example.com"sv, {}, other));
    EXPECT(first.assignments().is_empty());

    TRY_OR_FAIL(first.set_assignment("example.com"sv, work, false));
    TRY_OR_FAIL(second.mark_pending_delete(work));
    EXPECT(first.remove_assignment("example.com"sv, {}, work).is_error());
}

TEST_CASE(v12_set_assignment_rejects_bad_hosts)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto before = read_text(containers_path(directory));

    EXPECT(registry.set_assignment(""sv, id(work_id), true).is_error());
    EXPECT(registry.set_assignment("example.com:99999"sv, id(work_id), true).is_error());
    EXPECT(registry.set_assignment("https://example.com/"sv, id(work_id), true).is_error());
    for (auto host_key : { "*.com"sv, "*.co.uk"sv, "*.github.io"sv, "*.127.0.0.1"sv, "a.*.example.com"sv })
        EXPECT(registry.set_assignment(host_key, id(work_id), true).is_error());
    EXPECT_EQ(read_text(containers_path(directory)), before);
}

TEST_CASE(v12_wildcard_assignment_persists_next_to_an_exact_one)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));

    TRY_OR_FAIL(registry.set_assignment("*.Example.com"sv, id(bank_id), false));
    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT_EQ(reloaded.assignments().size(), 3u);
    EXPECT_EQ(reloaded.assignment_for(url("https://example.com/"sv))->container, id(work_id));
    EXPECT_EQ(reloaded.assignment_for(url("https://www.example.com/"sv))->container, id(bank_id));

    TRY_OR_FAIL(reloaded.remove_assignment("example.com"sv));
    EXPECT_EQ(reloaded.assignment_for(url("https://example.com/"sv))->container, id(bank_id));
}

TEST_CASE(v12_paths_of_a_host_are_assigned_and_removed_on_their_own)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto container_for = [&](StringView address) { return registry.assignment_for(url(address))->container; };

    TRY_OR_FAIL(registry.set_assignment("Example.com"sv, id(bank_id), false, "/bank//"_string));
    TRY_OR_FAIL(registry.set_assignment("example.com"sv, id(bank_id), false, "/caf\xc3\xa9/x y/"_string));
    EXPECT_EQ(registry.assignments().size(), 4u);
    EXPECT_EQ(container_for("https://example.com/bank/login"sv), id(bank_id));
    EXPECT_EQ(container_for("https://example.com/login"sv), id(work_id));

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT_EQ(reloaded.assignments(), registry.assignments());

    // The same path again replaces its assignment, and "/" stands for the whole host.
    TRY_OR_FAIL(registry.set_assignment("example.com"sv, id(work_id), true, "/bank"_string));
    TRY_OR_FAIL(registry.set_assignment("example.com"sv, id(bank_id), true, "/"_string));
    EXPECT_EQ(registry.assignments().size(), 4u);
    EXPECT_EQ(container_for("https://example.com/bank"sv), id(work_id));
    EXPECT_EQ(container_for("https://example.com/"sv), id(bank_id));

    EXPECT(registry.set_assignment("example.com"sv, id(work_id), true, "/a/*"_string).is_error());
    EXPECT(registry.set_assignment("example.com"sv, id(work_id), true, "bank"_string).is_error());
    EXPECT(registry.remove_assignment("example.com"sv, "/other"_string).is_error());
    EXPECT(registry.remove_assignment("example.com"sv, "/bank"_string, id(bank_id)).is_error());
    EXPECT_EQ(registry.assignments().size(), 4u);

    TRY_OR_FAIL(registry.remove_assignment("example.com"sv, "/bank/"_string, id(work_id)));
    EXPECT_EQ(registry.assignments().size(), 3u);
    EXPECT_EQ(container_for("https://example.com/bank"sv), id(bank_id));
    TRY_OR_FAIL(registry.remove_assignment("example.com"sv));
    EXPECT(!registry.assignment_for(url("https://example.com/bank"sv)).has_value());
    EXPECT(registry.assignment_for(url("https://example.com/caf%C3%A9/x%20y"sv)).has_value());
}

TEST_CASE(v12_v14_stored_wildcard_of_a_public_suffix_matches_nothing_and_can_be_removed)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), R"({
        "version": 1,
        "containers": [
            { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false }
        ],
        "assignments": [
            { "host_key": "*.github.io", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true }
        ],
        "pending_delete": []
    })"sv);
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT(!registry.is_read_only());
    EXPECT(!registry.assignment_for(url("https://github.io/"sv)).has_value());
    EXPECT(!registry.assignment_for(url("https://someone.github.io/"sv)).has_value());

    TRY_OR_FAIL(registry.remove_assignment("*.github.io"sv));
    EXPECT(registry.assignments().is_empty());
}

TEST_CASE(v9_v12_site_of_a_container_being_deleted_does_not_hide_a_wildcard)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(registry.set_assignment("*.example.com"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.mark_pending_delete(id(work_id)));

    EXPECT_EQ(registry.assignment_for(url("https://example.com/"sv))->container, id(bank_id));
    TRY_OR_FAIL(registry.mark_pending_delete(id(bank_id)));
    EXPECT(!registry.assignment_for(url("https://example.com/"sv)).has_value());
}

TEST_CASE(v26_set_assignment_rejects_unknown_and_pending_delete_containers)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), R"({
        "version": 1,
        "containers": [
            { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false }
        ],
        "assignments": [],
        "pending_delete": ["0f8fad5b-d9cb-469f-a165-70867728950e"]
    })"sv);
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Loaded);
    auto before = read_text(containers_path(directory));

    EXPECT(registry.set_assignment("example.com"sv, id(work_id), true).is_error());
    EXPECT(registry.set_assignment("example.com"sv, id(bank_id), true).is_error());
    EXPECT(registry.assignments().is_empty());
    EXPECT_EQ(read_text(containers_path(directory)), before);
}

TEST_CASE(v14_read_only_registry_refuses_assignments)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), "not json"sv);
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT(registry.is_read_only());

    EXPECT(registry.set_assignment("example.com"sv, registry.containers()[0].id, true).is_error());
    EXPECT_EQ(read_text(containers_path(directory)), "not json"sv);
}

// The rules of a registry, each as "<site> <container> <asks or opens>".
static Vector<String> rules_of(ContainerRegistry const& registry)
{
    Vector<String> rules;
    for (auto const& assignment : registry.assignments())
        rules.append(MUST(String::formatted("{} {} {}", assignment.site(), assignment.container == id(work_id) ? "work"sv : "bank"sv, assignment.never_ask ? "opens"sv : "asks"sv)));
    return rules;
}

TEST_CASE(v35_set_site_association_covers_every_change_of_the_flag)
{
    struct Rule {
        StringView host_key;
        StringView container;
        bool never_ask;
    };
    struct Change {
        Vector<Rule> before;
        Optional<bool> includes_subdomains;
        Vector<String> after;
    };
    // NB: Each sets "x.example" to the container "work".
    Vector<Change> changes_to_test {
        // A site without rules.
        { {}, {}, { "x.example work opens"_string } },
        { {}, false, { "x.example work opens"_string } },
        { {}, true, { "*.x.example work opens"_string } },
        // The rule leads there already, so whether it asks stays.
        { { { "x.example"sv, work_id, false } }, {}, { "x.example work asks"_string } },
        { { { "x.example"sv, work_id, true } }, false, { "x.example work opens"_string } },
        { { { "*.x.example"sv, work_id, false } }, {}, { "*.x.example work asks"_string } },
        { { { "*.x.example"sv, work_id, false } }, true, { "*.x.example work asks"_string } },
        // The rule moves from another container.
        { { { "x.example"sv, bank_id, false } }, {}, { "x.example work opens"_string } },
        { { { "*.x.example"sv, bank_id, false } }, {}, { "*.x.example work opens"_string } },
        // The flag changes, which makes a rule that is new.
        { { { "x.example"sv, work_id, false } }, true, { "*.x.example work opens"_string } },
        { { { "*.x.example"sv, work_id, false } }, false, { "x.example work opens"_string } },
        // Both rules, which lead to the same container.
        { { { "x.example"sv, bank_id, false }, { "*.x.example"sv, bank_id, false } }, {}, { "*.x.example work opens"_string } },
        { { { "x.example"sv, work_id, true }, { "*.x.example"sv, work_id, false } }, true, { "x.example work opens"_string, "*.x.example work asks"_string } },
        { { { "x.example"sv, work_id, true }, { "*.x.example"sv, work_id, false } }, {}, { "x.example work opens"_string, "*.x.example work asks"_string } },
        { { { "x.example"sv, work_id, false }, { "*.x.example"sv, work_id, true } }, false, { "x.example work asks"_string } },
        // Both rules, which lead to different containers.
        { { { "x.example"sv, bank_id, false }, { "*.x.example"sv, work_id, false } }, {}, { "x.example work opens"_string, "*.x.example work asks"_string } },
        { { { "x.example"sv, work_id, false }, { "*.x.example"sv, bank_id, false } }, {}, { "x.example work asks"_string, "*.x.example bank asks"_string } },
        { { { "x.example"sv, bank_id, false }, { "*.x.example"sv, work_id, false } }, true, { "*.x.example work asks"_string } },
        { { { "x.example"sv, bank_id, false }, { "*.x.example"sv, work_id, false } }, false, { "x.example work opens"_string } },
    };
    for (auto const& change : changes_to_test) {
        Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
        write_file(containers_path(directory), valid_file_with_extra_state);
        auto registry = ContainerRegistry::load(config_directory(directory));
        TRY_OR_FAIL(registry.remove_assignment("example.com"sv));
        TRY_OR_FAIL(registry.remove_assignment("bank.example"sv));
        for (auto const& rule : change.before)
            TRY_OR_FAIL(registry.set_assignment(rule.host_key, id(rule.container), rule.never_ask));
        auto before = registry.assignments();

        size_t changes = 0;
        registry.on_change = [&] { ++changes; };
        TRY_OR_FAIL(registry.set_site_association("X.example"sv, id(work_id), change.includes_subdomains));
        EXPECT_EQ(rules_of(registry), change.after);
        // NB: Whoever hears of the change must never see a step of it.
        EXPECT_EQ(changes, registry.assignments() == before ? 0u : 1u);
        EXPECT_EQ(ContainerRegistry::load(config_directory(directory)).assignments(), registry.assignments());
    }
}

TEST_CASE(v35_set_and_remove_leave_path_port_and_other_rules_alone)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(registry.set_assignment("example.com"sv, id(bank_id), false, "/team"_string));
    TRY_OR_FAIL(registry.set_assignment("*.example.com"sv, id(bank_id), false, "/team"_string));
    TRY_OR_FAIL(registry.set_assignment("example.com:8080"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.set_assignment("*.example.com:8080"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.set_assignment("www.example.com"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.set_assignment("*.example.com"sv, id(work_id), false));
    Vector<String> others { "bank.example bank asks"_string, "example.com/team bank asks"_string, "*.example.com/team bank asks"_string,
        "example.com:8080 bank asks"_string, "*.example.com:8080 bank asks"_string, "www.example.com bank asks"_string };

    size_t changes = 0;
    registry.on_change = [&] { ++changes; };
    TRY_OR_FAIL(registry.set_site_association("example.com"sv, id(bank_id), true));
    auto expected = others;
    expected.append("*.example.com bank opens"_string);
    EXPECT_EQ(rules_of(registry), expected);
    TRY_OR_FAIL(registry.set_site_association("example.com"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.remove_site_association("Example.com"sv));
    EXPECT_EQ(rules_of(registry), others);
    EXPECT_EQ(changes, 3u);

    // NB: There is none left, which is no error, and nothing to write. A write would replace the file, and so drop the
    //     space at its end.
    auto text = ByteString::formatted("{} ", read_text(containers_path(directory)));
    write_file(containers_path(directory), text);
    TRY_OR_FAIL(registry.remove_site_association("example.com"sv));
    TRY_OR_FAIL(registry.set_site_association("bank.example"sv, id(bank_id), {}));
    EXPECT_EQ(changes, 3u);
    EXPECT_EQ(read_text(containers_path(directory)), text);
}

TEST_CASE(v35_site_association_that_changes_nothing_still_hears_of_another_browser)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto first = ContainerRegistry::load(config_directory(directory));
    auto second = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(second.set_assignment("new.example"sv, id(work_id), false));

    size_t changes = 0;
    first.on_change = [&] { ++changes; };
    TRY_OR_FAIL(first.set_site_association("new.example"sv, id(work_id), {}));
    EXPECT_EQ(changes, 1u);
    EXPECT_EQ(first.assignments(), second.assignments());
}

TEST_CASE(v35_wildcard_of_a_public_suffix_is_left_alone)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    // NB: Such a rule can only be there if its domain became a public suffix after it was stored.
    write_file(containers_path(directory), R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [
        { "host_key": "github.io", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true },
        { "host_key": "*.github.io", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true }
    ], "pending_delete": [] })"sv);
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT(!registry.is_read_only());
    auto before = registry.assignments();
    size_t changes = 0;
    registry.on_change = [&] { ++changes; };

    auto work = before[0].container;
    TRY_OR_FAIL(registry.set_site_association("github.io"sv, work, {}));
    EXPECT_EQ(registry.assignments(), before);
    EXPECT_EQ(changes, 0u);
    TRY_OR_FAIL(registry.remove_site_association("github.io"sv));
    EXPECT_EQ(registry.assignments(), (Vector { before[1] }));
}

TEST_CASE(v35_site_association_that_changes_nothing_restores_a_missing_file)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    MUST(Core::System::unlink(containers_path(directory)));
    TRY_OR_FAIL(registry.set_site_association("bank.example"sv, id(bank_id), {}));
    EXPECT_EQ(ContainerRegistry::load(config_directory(directory)).assignments(), registry.assignments());
}

TEST_CASE(v35_rules_of_a_container_being_deleted_are_no_associations)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    TRY_OR_FAIL(registry.set_assignment("*.bank.example"sv, id(bank_id), false));
    TRY_OR_FAIL(registry.mark_pending_delete(id(bank_id)));

    // NB: The wildcard that is left of the container does not make the new association cover subdomains.
    TRY_OR_FAIL(registry.set_site_association("bank.example"sv, id(work_id), {}));
    EXPECT_EQ(rules_of(registry), (Vector<String> { "example.com work opens"_string, "bank.example work opens"_string }));
    // NB: A host that had two rules of the same kind would make the file malformed.
    EXPECT(!ContainerRegistry::load(config_directory(directory)).is_read_only());

    EXPECT(registry.set_site_association("example.com"sv, id(bank_id), {}).is_error());
}

TEST_CASE(v35_site_association_rejects_bad_sites_and_a_read_only_registry)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), valid_file_with_extra_state);
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto text = read_text(containers_path(directory));
    for (auto site : { ""sv, "x:8080"sv, "*.x"sv, "x/path"sv, "u@x"sv, "[::1]"sv }) {
        EXPECT(registry.set_site_association(site, id(work_id), {}).is_error());
        EXPECT(registry.remove_site_association(site).is_error());
    }
    for (auto site : { "co.uk"sv, "127.0.0.1"sv })
        EXPECT(registry.set_site_association(site, id(work_id), true).is_error());
    EXPECT_EQ(read_text(containers_path(directory)), text);

    write_file(containers_path(directory), "not json"sv);
    EXPECT(registry.set_site_association("example.com"sv, id(work_id), {}).is_error());
    EXPECT(registry.is_read_only());
    EXPECT(registry.remove_site_association("example.com"sv).is_error());
    EXPECT_EQ(read_text(containers_path(directory)), "not json"sv);
}

TEST_CASE(v14_non_canonical_assignment_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [
        { "host_key": "Example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true }
    ], "pending_delete": [] })"sv);
}

TEST_CASE(v14_duplicate_assignment_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [
        { "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true },
        { "host_key": "example.com", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false }
    ], "pending_delete": [] })"sv);
}

TEST_CASE(v14_duplicate_path_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [
        { "host_key": "example.com", "path": "/a", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true },
        { "host_key": "example.com", "path": "/a", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": false }
    ], "pending_delete": [] })"sv);
}

TEST_CASE(v14_assignment_to_unknown_container_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "A", "color": "red", "icon": "gift", "is_isolated": false }
    ], "assignments": [
        { "host_key": "example.com", "container": "7c9e6679-7425-40de-944b-e07fc1f90ae7", "never_ask": true }
    ], "pending_delete": [] })"sv);
}

TEST_CASE(v14_assignment_that_is_not_an_object_is_read_only)
{
    expect_malformed_file_is_left_alone(R"({ "version": 1, "containers": [], "assignments": ["example.com"], "pending_delete": [] })"sv);
}

TEST_CASE(v9_missing_file_recovers_containers_from_their_directories)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    // NB: Out of order, so that the recovered list is seen to be ordered by ID.
    make_data_directory(directory, "7c9e6679-7425-40de-944b-e07fc1f90ae7"sv);
    make_data_directory(directory, "0f8fad5b-d9cb-469f-a165-70867728950e"sv);
    auto notes = make_data_directory(directory, "notes"sv);

    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));

    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Recovered);
    EXPECT(!registry.is_read_only());
    auto const& containers = registry.containers();
    EXPECT_EQ(containers.size(), 2u);
    EXPECT_EQ(containers[0].id.to_string(), "0f8fad5b-d9cb-469f-a165-70867728950e"sv);
    EXPECT_EQ(containers[0].name, "Recovered 1"sv);
    EXPECT_EQ(containers[1].id.to_string(), "7c9e6679-7425-40de-944b-e07fc1f90ae7"sv);
    EXPECT_EQ(containers[1].name, "Recovered 2"sv);

    // The recovered containers are written down, so the next start loads them as they are.
    auto reloaded = ContainerRegistry::load(config_directory(directory), data_directory(directory));
    EXPECT_EQ(reloaded.load_result(), ContainerRegistry::LoadResult::Loaded);
    EXPECT(reloaded.containers() == containers);
    EXPECT(file_exists(notes));
}

TEST_CASE(v9_missing_file_without_container_directories_seeds_defaults)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    make_data_directory(directory, "notes"sv);

    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));

    EXPECT_EQ(registry.load_result(), ContainerRegistry::LoadResult::Created);
    EXPECT_EQ(registry.containers().size(), 4u);
    EXPECT_EQ(registry.containers()[0].name, "Personal"sv);
}

TEST_CASE(v9_mark_pending_delete_is_persisted_and_blocks_new_sites)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto removed = registry.containers()[0].id;

    EXPECT(registry.mark_pending_delete(WebView::ContainerId::generate()).is_error());
    TRY_OR_FAIL(registry.mark_pending_delete(removed));
    TRY_OR_FAIL(registry.mark_pending_delete(removed));
    EXPECT_EQ(registry.pending_delete().size(), 1u);
    EXPECT(registry.set_assignment("example.com"sv, removed, true).is_error());

    // The container stays listed until its removal is done, so that a later start can finish it.
    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.pending_delete(), Vector { removed });
    EXPECT(reloaded.find(removed).has_value());
}

static constexpr auto file_for_sweep = R"({
    "version": 1,
    "containers": [
        { "id": "0f8fad5b-d9cb-469f-a165-70867728950e", "name": "Work", "color": "orange", "icon": "briefcase", "is_isolated": false },
        { "id": "16fd2706-8baf-433b-82eb-8c7fada847da", "name": "Old", "color": "red", "icon": "circle", "is_isolated": false }
    ],
    "assignments": [
        { "host_key": "work.example", "container": "0f8fad5b-d9cb-469f-a165-70867728950e", "never_ask": true },
        { "host_key": "old.example", "container": "16fd2706-8baf-433b-82eb-8c7fada847da", "never_ask": true }
    ],
    "pending_delete": ["16fd2706-8baf-433b-82eb-8c7fada847da"],
    "pending_clear": ["16fd2706-8baf-433b-82eb-8c7fada847da"]
})"sv;

static Vector<ByteString> sweep_ids(ContainerRegistry& registry, Test::TemporaryDirectory const& directory, ErrorOr<void>* result = nullptr)
{
    Vector<ByteString> deleted;
    auto sweep_result = registry.sweep(data_directory(directory), [&](WebView::ContainerId const& id) -> ErrorOr<void> {
        deleted.append(id.to_string().to_byte_string());
        return {};
    });
    if (result)
        *result = move(sweep_result);
    return deleted;
}

TEST_CASE(v9_sweep_deletes_data_of_containers_gone_or_being_deleted)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), file_for_sweep);
    make_data_directory(directory, "0f8fad5b-d9cb-469f-a165-70867728950e"sv);
    make_data_directory(directory, "16fd2706-8baf-433b-82eb-8c7fada847da"sv);
    make_data_directory(directory, "7c9e6679-7425-40de-944b-e07fc1f90ae7"sv);
    make_data_directory(directory, "notes"sv);
    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));

    ErrorOr<void> result;
    auto deleted = sweep_ids(registry, directory, &result);
    EXPECT(!result.is_error());

    // The container being deleted and the directory that no container has; never a live container or another name.
    EXPECT_EQ(deleted, (Vector<ByteString> { "16fd2706-8baf-433b-82eb-8c7fada847da", "7c9e6679-7425-40de-944b-e07fc1f90ae7" }));

    auto reloaded = ContainerRegistry::load(config_directory(directory));
    EXPECT_EQ(reloaded.containers().size(), 1u);
    EXPECT_EQ(reloaded.containers()[0].name, "Work"sv);
    EXPECT_EQ(reloaded.assignments().size(), 1u);
    EXPECT_EQ(reloaded.assignments()[0].host_key, "work.example"sv);
    EXPECT(reloaded.pending_delete().is_empty());
    EXPECT(reloaded.pending_clear().is_empty());
}

TEST_CASE(v9_sweep_failure_keeps_removal_pending)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), file_for_sweep);
    make_data_directory(directory, "16fd2706-8baf-433b-82eb-8c7fada847da"sv);
    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));
    auto before = read_text(containers_path(directory));

    auto result = registry.sweep(data_directory(directory), [](auto const&) -> ErrorOr<void> { return Error::from_string_literal("disk"); });

    EXPECT(result.is_error());
    EXPECT_EQ(read_text(containers_path(directory)), before);
}

TEST_CASE(v9_malformed_registry_never_sweeps)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), "{"sv);
    make_data_directory(directory, "16fd2706-8baf-433b-82eb-8c7fada847da"sv);
    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));
    EXPECT(registry.is_read_only());

    ErrorOr<void> result;
    EXPECT(sweep_ids(registry, directory, &result).is_empty());
    EXPECT(result.is_error());
    EXPECT_EQ(read_text(containers_path(directory)), "{"sv);
}

TEST_CASE(v9_sweep_never_runs_on_a_file_that_is_gone)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), file_for_sweep);
    make_data_directory(directory, "0f8fad5b-d9cb-469f-a165-70867728950e"sv);
    auto registry = ContainerRegistry::load(config_directory(directory), data_directory(directory));
    MUST(Core::System::unlink(containers_path(directory)));

    // NB: What was read before still lists Work, but the sweep goes by the file alone.
    ErrorOr<void> result;
    EXPECT(sweep_ids(registry, directory, &result).is_empty());
    EXPECT(result.is_error());
    EXPECT(!file_exists(containers_path(directory)));
}

TEST_CASE(v15_each_request_to_clear_has_a_mark_of_its_own)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    using Marks = ContainerRegistry::PendingClearMarks;
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto id = registry.containers()[0].id;
    auto other_id = registry.containers()[1].id;
    auto other_browser = ContainerRegistry::load(config_directory(directory));

    TRY_OR_FAIL(registry.mark_pending_clear(id));
    TRY_OR_FAIL(other_browser.mark_pending_clear(id));
    TRY_OR_FAIL(registry.mark_pending_clear(other_id));
    EXPECT_EQ(registry.pending_clear(), (Vector { id, id, other_id }));

    TRY_OR_FAIL(registry.unmark_pending_clear(id, Marks::One));
    EXPECT_EQ(registry.pending_clear(), (Vector { id, other_id }));

    // The next start clears the container once, however many asked for it.
    TRY_OR_FAIL(registry.mark_pending_clear(id));
    size_t clears = 0;
    TRY_OR_FAIL(registry.finish_pending_clears([&](auto const&) -> ErrorOr<void> { ++clears; return {}; }));
    EXPECT_EQ(clears, 2u);
    EXPECT(registry.pending_clear().is_empty());

    TRY_OR_FAIL(registry.mark_pending_clear(id));
    TRY_OR_FAIL(registry.mark_pending_clear(id));
    TRY_OR_FAIL(registry.unmark_pending_clear(id, Marks::All));
    EXPECT(ContainerRegistry::load(config_directory(directory)).pending_clear().is_empty());
}

// A start that could not clear one container kept every mark, also those of the containers that it had cleared, and
// the next start deleted what the user had saved in them since.
TEST_CASE(v15_each_pending_clear_is_finished_by_itself)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    auto registry = ContainerRegistry::load(config_directory(directory));
    auto cleared = registry.containers()[0].id;
    auto failing = registry.containers()[1].id;
    auto being_deleted = registry.containers()[2].id;
    for (auto const& container_id : { cleared, failing, being_deleted })
        TRY_OR_FAIL(registry.mark_pending_clear(container_id));
    TRY_OR_FAIL(registry.mark_pending_delete(being_deleted));

    auto expect_pending = [&](Vector<WebView::ContainerId> const& clear, Vector<WebView::ContainerId> const& page_state) {
        // NB: What is in the file is what the next start reads.
        auto written = ContainerRegistry::load(config_directory(directory));
        EXPECT_EQ(registry.pending_clear(), clear);
        EXPECT_EQ(written.pending_clear(), clear);
        EXPECT_EQ(registry.pending_page_state(), page_state);
        EXPECT_EQ(written.pending_page_state(), page_state);
    };

    Vector<WebView::ContainerId> asked;
    auto fails = true;
    Function<ErrorOr<void>(WebView::ContainerId const&)> clear_data = [&](WebView::ContainerId const& container_id) -> ErrorOr<void> {
        asked.append(container_id);
        if (fails && container_id == failing)
            return Error::from_string_literal("disk");
        return {};
    };
    TRY_OR_FAIL(registry.finish_pending_clears(clear_data));
    // The data of a container that is being deleted is left to its removal.
    EXPECT_EQ(asked, (Vector { cleared, failing }));
    expect_pending({ failing }, { cleared });

    asked.clear();
    fails = false;
    TRY_OR_FAIL(registry.finish_pending_clears(clear_data));
    EXPECT_EQ(asked, (Vector { failing }));
    expect_pending({}, { cleared, failing });

    TRY_OR_FAIL(registry.unmark_pending_page_state(cleared));
    expect_pending({}, { failing });
    TRY_OR_FAIL(registry.remove_container(failing));
    expect_pending({}, {});
}

TEST_CASE(v15_containers_file_from_before_pending_page_state_stays_valid)
{
    Test::TemporaryDirectory directory { "TestContainerRegistry"sv };
    write_file(containers_path(directory), file_for_sweep);
    auto registry = ContainerRegistry::load(config_directory(directory));
    EXPECT(!registry.is_read_only());
    EXPECT(registry.pending_page_state().is_empty());

    // It is always written.
    TRY_OR_FAIL(registry.mark_pending_clear(registry.containers()[0].id));
    auto written = TRY_OR_FAIL(JsonValue::from_string(read_text(containers_path(directory))));
    EXPECT(written.as_object().get_array("pending_page_state"sv).has_value());

    auto with_invalid_id = read_text(containers_path(directory)).replace("\"pending_page_state\":[]"sv, "\"pending_page_state\":[\"work\"]"sv, ReplaceMode::FirstOnly);
    VERIFY(with_invalid_id != read_text(containers_path(directory)));
    write_file(containers_path(directory), with_invalid_id);
    EXPECT(ContainerRegistry::load(config_directory(directory)).is_read_only());
}
