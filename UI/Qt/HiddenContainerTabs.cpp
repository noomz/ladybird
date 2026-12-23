/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/Array.h>
#include <AK/ScopeGuard.h>
#include <LibDatabase/ResultRow.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/HiddenContainerTabs.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/WebContentView.h>

#include <QAction>
#include <QMenu>

namespace Ladybird {

static constexpr u32 HIDDEN_CONTAINER_TABS_SCHEMA_BASELINE_VERSION = 1u;
static constexpr size_t MAX_URL_BYTES = 8uz * 1024 * 1024;
static constexpr size_t MAX_CONTAINER_ID_BYTES = 64;

HiddenContainerTabs::HiddenContainerTabs(Database::Database& database, Statements statements)
    : m_database(database)
    , m_statements(statements)
{
}

ErrorOr<NonnullOwnPtr<HiddenContainerTabs>> HiddenContainerTabs::create(Database::Database& database)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = HIDDEN_CONTAINER_TABS_SCHEMA_BASELINE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS HiddenContainerTabs (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    container_id TEXT NOT NULL,
                    url TEXT NOT NULL,
                    pinned INTEGER NOT NULL
                );
            )#",
        },
    });
    if (TRY(database.migrate("HiddenContainerTabs"sv, migrations)) != Database::MigrationOutcome::Success)
        return Error::from_string_literal("Hidden container tabs were saved by a newer Ladybird version");

    Statements statements {
        .insert_tab = TRY(database.prepare_statement("INSERT INTO HiddenContainerTabs (container_id, url, pinned) VALUES (:container_id, :url, :pinned);"sv)),
        .select_tabs = TRY(database.prepare_statement("SELECT url, pinned FROM HiddenContainerTabs WHERE container_id = :container_id ORDER BY id;"sv)),
        .select_containers = TRY(database.prepare_statement("SELECT DISTINCT container_id FROM HiddenContainerTabs;"sv)),
        .delete_tabs = TRY(database.prepare_statement("DELETE FROM HiddenContainerTabs WHERE container_id = :container_id;"sv)),
    };
    return adopt_own(*new HiddenContainerTabs(database, statements));
}

ErrorOr<void> HiddenContainerTabs::add(WebView::ContainerId const& container_id, ReadonlySpan<HiddenTab> tabs)
{
    return m_database->transaction([&]() -> ErrorOr<void> {
        for (auto const& tab : tabs) {
            auto url = tab.url.serialize();
            if (url.bytes().size() > MAX_URL_BYTES)
                return Error::from_string_literal("The URL of a tab is too long to save");
            TRY(m_database->try_execute_bound_statement(m_statements.insert_tab, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("container_id"sv, container_id.to_string()));
                TRY(bind("url"sv, url));
                TRY(bind("pinned"sv, tab.pinned));
                return {};
            }));
        }
        return {};
    });
}

ErrorOr<Vector<HiddenContainerTabs::HiddenTab>> HiddenContainerTabs::tabs_of(WebView::ContainerId const& container_id) const
{
    Vector<HiddenTab> tabs;
    TRY(m_database->try_execute_bound_statement(
        m_statements.select_tabs,
        [&](auto& bind) -> ErrorOr<void> {
            return bind("container_id"sv, container_id.to_string());
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto url = URL::Parser::basic_parse(TRY(row.read_text("url"sv, MAX_URL_BYTES)));
            // NB: One tab that cannot be read does not keep the others hidden.
            if (url.has_value())
                tabs.append({ .url = url.release_value(), .pinned = TRY(row.read_integer<i64>("pinned"sv)) != 0 });
            return {};
        }));
    return tabs;
}

ErrorOr<void> HiddenContainerTabs::remove_tabs_of(WebView::ContainerId const& container_id)
{
    return remove_tabs_of(container_id.to_string());
}

ErrorOr<void> HiddenContainerTabs::remove_tabs_of(String const& container_id)
{
    return m_database->try_execute_bound_statement(m_statements.delete_tabs, [&](auto& bind) -> ErrorOr<void> {
        return bind("container_id"sv, container_id);
    });
}

ErrorOr<void> HiddenContainerTabs::remove_tabs_of_missing_containers(RemoteContainers::State const& state)
{
    // NB: While the container list cannot be read, the containers here are stand-ins with new ids (SPEC V14).
    if (state.is_read_only)
        return {};

    Vector<String> missing;
    TRY(m_database->try_execute_bound_statement(
        m_statements.select_containers,
        [](auto&) -> ErrorOr<void> { return {}; },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto id = TRY(row.read_text("container_id"sv, MAX_CONTAINER_ID_BYTES));
            if (!any_of(state.containers, [&](auto const& container) { return container.id.to_string() == id; }))
                missing.append(move(id));
            return {};
        }));
    // Buffered so the deletes never run while the select is still stepping.
    for (auto const& id : missing)
        TRY(remove_tabs_of(id));
    return {};
}

static bool is_blank_page(URL::URL const& url)
{
    auto const& new_tab_page = Application::settings().new_tab_page_url();
    if (url == URL::about_blank() || url == URL::about_newtab() || url == new_tab_page)
        return true;
    auto const& page_of_extension = HubConnection::the().new_tab_page_override();
    return page_of_extension.has_value() && WebView::Settings::allows_new_tab_page_override(WebView::IsPrivate::No, new_tab_page)
        && url.equals(*page_of_extension, URL::ExcludeFragment::Yes);
}

void BrowserWindow::hide_container_tabs(WebView::ContainerId container_id)
{
    if (m_is_private == WebView::IsPrivate::Yes)
        return;

    WebView::SessionKey const session_key { container_id };
    auto is_hidden = [&](int index) { return tab_at(index)->session_key() == session_key; };

    Vector<Tab*> tabs_to_close;
    Vector<HiddenContainerTabs::HiddenTab> hidden_tabs;
    for (int i = 0; i < tab_count(); ++i) {
        if (!is_hidden(i))
            continue;
        auto* tab = tab_at(i);
        tabs_to_close.append(tab);
        auto url = tab->url_to_reopen();
        // NB: Until the first page of a tab arrives, only the Hub knows what it loads. It answers after it has taken any
        //     load that is still on its way there.
        if (is_blank_page(url) && tab->is_loaded())
            url = HubConnection::the().view_description(tab->view().view_id()).displayed_url;
        if (!is_blank_page(url))
            hidden_tabs.append({ .url = AK::move(url), .pinned = tab->is_pinned() });
    }
    if (tabs_to_close.is_empty())
        return;

    // NB: The tabs are saved before they close, so that a failure never loses one.
    if (auto result = Application::hidden_container_tabs().add(container_id, hidden_tabs); result.is_error()) {
        warnln("Unable to hide the tabs of container {}: {}", container_id, result.error());
        return;
    }

    auto batch = batch_reports_to_hub();
    // NB: Closing the current tab selects a neighbor, which may be a tab about to close too, and selecting a tab that
    //     has not loaded loads it. So, a tab that stays open becomes the current tab first.
    if (tabs_to_close.size() == static_cast<size_t>(tab_count())) {
        open_new_tab();
    } else if (auto current = tab_index(m_current_tab); current >= 0 && is_hidden(current)) {
        for (int distance = 1; distance < tab_count(); ++distance) {
            if (auto next = current + distance; next < tab_count() && !is_hidden(next)) {
                activate_tab(next);
                break;
            }
            if (auto previous = current - distance; previous >= 0 && !is_hidden(previous)) {
                activate_tab(previous);
                break;
            }
        }
    }
    for (auto* tab : tabs_to_close)
        close_tab_without_keeping_it(tab_index(tab));
}

void BrowserWindow::show_hidden_container_tabs(WebView::ContainerId container_id)
{
    WebView::SessionKey const session_key { container_id };
    if (m_is_private == WebView::IsPrivate::Yes || !RemoteContainers::the().container_for(session_key).has_value())
        return;

    auto& store = Application::hidden_container_tabs();
    auto hidden_tabs = store.tabs_of(container_id);
    if (hidden_tabs.is_error()) {
        warnln("Unable to show the hidden tabs of container {}: {}", container_id, hidden_tabs.error());
        return;
    }

    auto batch = batch_reports_to_hub();
    // NB: The user picked the container, so neither an assignment nor isolated mode moves the tabs elsewhere (SPEC V24).
    for (auto const& hidden_tab : hidden_tabs.value()) {
        // NB: The session store saves the address of a tab at once only if the tab has not loaded yet, so a pinned tab
        //     loads after it is made.
        auto& tab = create_deferred_tab(hidden_tab.url, TabLocation::end(), session_key, WebView::SessionChoice::Explicit);
        if (hidden_tab.pinned) {
            pin_tab(tab);
            tab.ensure_loaded();
        }
    }

    // NB: The tabs are forgotten only now, so that a crash in between shows them twice rather than never.
    if (auto result = store.remove_tabs_of(container_id); result.is_error())
        warnln("Unable to forget the hidden tabs of container {}: {}", container_id, result.error());
}

void BrowserWindow::add_show_hidden_tabs_actions(QMenu& menu)
{
    bool has_separator = false;
    for (auto const& container : container_state().containers) {
        auto hidden_tabs = Application::hidden_container_tabs().tabs_of(container.id);
        if (hidden_tabs.is_error() || hidden_tabs.value().is_empty())
            continue;
        if (!exchange(has_separator, true))
            menu.addSeparator();
        auto text = QString("Show Hidden %1 Tabs (%2)").arg(qstring_from_ak_string(container.name)).arg(hidden_tabs.value().size());
        auto* action = menu.addAction(escape_ampersands(text));
        connect(action, &QAction::triggered, this, [this, id = container.id] { show_hidden_container_tabs(id); });
    }
}

}
