/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Noncopyable.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Span.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibDatabase/Database.h>
#include <LibURL/URL.h>
#include <LibWebView/Container.h>
#include <UI/Qt/RemoteContainers.h>

namespace Ladybird {

// The tabs that the user hid with their container, until they show them again (SPEC V28).
class HiddenContainerTabs {
    AK_MAKE_NONCOPYABLE(HiddenContainerTabs);
    AK_MAKE_NONMOVABLE(HiddenContainerTabs);

public:
    AK_ALLOC_WITH_KMALLOC;

    struct HiddenTab {
        URL::URL url;
        bool pinned { false };

        bool operator==(HiddenTab const&) const = default;
    };

    // NB: The Sessions database may hold this store beside the session store, as each counts its own schema versions.
    static ErrorOr<NonnullOwnPtr<HiddenContainerTabs>> create(Database::Database&);

    // Whether the tabs that an earlier run hid are known here too.
    bool is_persistent() const { return m_database->database_path().has_value(); }

    // Adds all of the tabs after those already hidden, or none of them if that fails.
    ErrorOr<void> add(WebView::ContainerId const&, ReadonlySpan<HiddenTab>);
    // The hidden tabs of the container, in the order they were hidden.
    ErrorOr<Vector<HiddenTab>> tabs_of(WebView::ContainerId const&) const;
    ErrorOr<void> remove_tabs_of(WebView::ContainerId const&);
    // Forgets the tabs of every container that no longer exists.
    ErrorOr<void> remove_tabs_of_missing_containers(RemoteContainers::State const&);

private:
    struct Statements {
        Database::StatementID insert_tab { 0 };
        Database::StatementID select_tabs { 0 };
        Database::StatementID select_containers { 0 };
        Database::StatementID delete_tabs { 0 };
    };

    HiddenContainerTabs(Database::Database&, Statements);

    ErrorOr<void> remove_tabs_of(String const& container_id);

    NonnullRefPtr<Database::Database> m_database;
    Statements m_statements;
};

}
