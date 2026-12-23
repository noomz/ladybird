/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <UI/Qt/HiddenContainerTabs.h>
#include <UI/Qt/SessionStore.h>

#include <QTemporaryDir>

using namespace Ladybird;
using HiddenTab = HiddenContainerTabs::HiddenTab;

static HiddenTab hidden_tab(StringView url, bool pinned = false)
{
    return { .url = URL::Parser::basic_parse(url).release_value(), .pinned = pinned };
}

static WebView::Container container_with(WebView::ContainerId id)
{
    return { .id = move(id), .name = "Work"_string, .color = WebView::ContainerColor::Orange, .icon = WebView::ContainerIcon::Briefcase, .is_isolated = false };
}

TEST_CASE(v28_tabs_are_kept_in_order_for_each_container)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    auto store = TRY_OR_FAIL(HiddenContainerTabs::create(*database));
    auto work = WebView::ContainerId::generate();
    auto personal = WebView::ContainerId::generate();

    Vector<HiddenTab> first { hidden_tab("https://b.example/"sv, true), hidden_tab("https://a.example/#x"sv) };
    Vector<HiddenTab> second { hidden_tab("https://a.example/"sv) };
    Vector<HiddenTab> other { hidden_tab("https://c.example/"sv) };
    TRY_OR_FAIL(store->add(work, first));
    TRY_OR_FAIL(store->add(personal, other));
    TRY_OR_FAIL(store->add(work, second));

    Vector<HiddenTab> expected { first[0], first[1], second[0] };
    EXPECT(TRY_OR_FAIL(store->tabs_of(work)) == expected);

    TRY_OR_FAIL(store->remove_tabs_of(work));
    EXPECT(TRY_OR_FAIL(store->tabs_of(work)).is_empty());
    EXPECT(TRY_OR_FAIL(store->tabs_of(personal)) == other);
}

TEST_CASE(v28_tabs_are_added_together_or_not_at_all)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    auto store = TRY_OR_FAIL(HiddenContainerTabs::create(*database));
    auto work = WebView::ContainerId::generate();

    auto too_long = TRY_OR_FAIL(String::repeated('a', 8 * MiB));
    auto too_long_url = TRY_OR_FAIL(String::formatted("https://a.example/{}", too_long));
    Vector<HiddenTab> tabs { hidden_tab("https://a.example/"sv), hidden_tab(too_long_url) };
    EXPECT(store->add(work, tabs).is_error());
    EXPECT(TRY_OR_FAIL(store->tabs_of(work)).is_empty());
}

TEST_CASE(v28_tabs_survive_a_restart_beside_the_session_store)
{
    QTemporaryDir directory;
    VERIFY(directory.isValid());
    auto path = directory.path().toUtf8();
    ByteString const data_directory { path.constData(), static_cast<size_t>(path.size()) };
    auto work = WebView::ContainerId::generate();
    Vector<HiddenTab> tabs { hidden_tab("https://a.example/"sv, true) };

    for (auto run = 0; run < 2; ++run) {
        auto database = TRY_OR_FAIL(Database::Database::create(data_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        EXPECT_EQ(TRY_OR_FAIL(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
        auto store = TRY_OR_FAIL(HiddenContainerTabs::create(*database));
        if (run == 0)
            TRY_OR_FAIL(store->add(work, tabs));
        EXPECT(TRY_OR_FAIL(store->tabs_of(work)) == tabs);
    }
}

TEST_CASE(v28_tabs_of_missing_containers_are_forgotten)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    auto store = TRY_OR_FAIL(HiddenContainerTabs::create(*database));
    auto kept = WebView::ContainerId::generate();
    auto gone = WebView::ContainerId::generate();
    Vector<HiddenTab> tabs { hidden_tab("https://a.example/"sv) };
    TRY_OR_FAIL(store->add(kept, tabs));
    TRY_OR_FAIL(store->add(gone, tabs));

    // A list that cannot be read says nothing about which containers are gone.
    RemoteContainers::State state { .containers = { container_with(WebView::ContainerId::generate()) }, .site_assignments = {}, .is_read_only = true };
    TRY_OR_FAIL(store->remove_tabs_of_missing_containers(state));
    EXPECT(TRY_OR_FAIL(store->tabs_of(kept)) == tabs);
    EXPECT(TRY_OR_FAIL(store->tabs_of(gone)) == tabs);

    state = { .containers = { container_with(kept) }, .site_assignments = {}, .is_read_only = false };
    TRY_OR_FAIL(store->remove_tabs_of_missing_containers(state));
    EXPECT(TRY_OR_FAIL(store->tabs_of(kept)) == tabs);
    EXPECT(TRY_OR_FAIL(store->tabs_of(gone)).is_empty());
}

TEST_CASE(v28_one_unreadable_url_does_not_keep_the_other_tabs_hidden)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    auto store = TRY_OR_FAIL(HiddenContainerTabs::create(*database));
    auto work = WebView::ContainerId::generate();
    Vector<HiddenTab> tabs { hidden_tab("https://a.example/"sv), hidden_tab("https://b.example/"sv) };
    TRY_OR_FAIL(store->add(work, tabs));
    TRY_OR_FAIL(database->execute_raw("UPDATE HiddenContainerTabs SET url = 'not a url' WHERE url = 'https://a.example/';"sv));

    Vector<HiddenTab> expected { tabs[1] };
    EXPECT(TRY_OR_FAIL(store->tabs_of(work)) == expected);
}
