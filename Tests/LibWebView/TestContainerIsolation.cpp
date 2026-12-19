/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <LibCore/EventLoop.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/Cookie/ParsedCookie.h>
#include <LibHTTP/HSTS/ParsedHSTSPolicy.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/FileSystem/FileSystemRequest.h>
#include <LibWebCommon/HTML/Scripting/EnvironmentId.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/DownloadStore.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/PersistentSession.h>
#include <LibWebView/StorageJar.h>

// Each session writes data under a key of its own, and must then find its own data and none of the data of the others.
// The keys differ only so that each session's data can be looked for in every other session.

namespace {

using WebView::BrowsingSession;

constexpr Array download_store_migrator { WebView::SessionStoreMigrator { &WebView::DownloadStore::migrate_schema } };

URL::URL url_of(StringView marker)
{
    return URL::Parser::basic_parse(ByteString::formatted("https://{}.example.test/", marker)).release_value();
}

String storage_key_of(StringView marker)
{
    return MUST(String::formatted("https://{}.example.test", marker));
}

String host_of(StringView marker)
{
    return MUST(String::formatted("{}.example.test", marker));
}

Web::FileSystem::Response ask_file_system(WebView::FileSystemStore& store, StringView marker, bool create)
{
    Web::FileSystem::Request request;
    request.operation = Web::FileSystem::Operation::GetChild;
    // NB: The root of a bucket file system is named by the empty string.
    request.path = { String {} };
    request.name = "isolation"_string;
    request.kind = Web::FileSystem::EntryKind::Directory;
    request.flag = create;
    return store.handle_request(storage_key_of(marker), 1, Web::HTML::EnvironmentId::generate(), request);
}

// A tab of a session. The tab's session storage lives in its traversable, not in the session.
struct Tab {
    StringView marker;
    NonnullRefPtr<BrowsingSession> session;
    NonnullOwnPtr<WebView::CanonicalTraversable> traversable;
};

struct Kind {
    StringView name;
    // Whether the data outlives the session, in the sessions that keep their data on disk.
    bool persists;
    // Returns false if the session has no store for the kind.
    Function<bool(Tab const&, StringView marker)> write;
    Function<bool(Tab const&, StringView marker)> holds;
};

Vector<Kind> kinds()
{
    Vector<Kind> kinds;

    kinds.append({ "cookie"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            auto url = url_of(marker);
            auto cookie = HTTP::Cookie::parse_cookie(url, ByteString::formatted("marker={}; Max-Age=3600", marker)).release_value();
            session.cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
            return true;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            for (auto const& cookie : session.cookie_jar->get_all_cookies()) {
                if (cookie.value == marker)
                    return true;
            }
            return false;
        } });

    kinds.append({ "localStorage"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            session.storage_jar->set_item(WebView::StorageEndpointType::LocalStorage, storage_key_of(marker), "marker"_utf16, Utf16String::from_utf8(marker));
            return true;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            return session.storage_jar->get_item(WebView::StorageEndpointType::LocalStorage, storage_key_of(marker), "marker"_utf16) == Utf16String::from_utf8(marker);
        } });

    kinds.append({ "sessionStorage"sv, false,
        [](Tab const& tab, StringView marker) {
            tab.traversable->session_storage().set_item(WebView::StorageEndpointType::SessionStorage, storage_key_of(marker), "marker"_utf16, Utf16String::from_utf8(marker));
            return true;
        },
        [](Tab const& tab, StringView marker) {
            return tab.traversable->session_storage().get_item(WebView::StorageEndpointType::SessionStorage, storage_key_of(marker), "marker"_utf16) == Utf16String::from_utf8(marker);
        } });

    kinds.append({ "IndexedDB"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            if (!session.indexed_db_store)
                return false;
            session.indexed_db_store->begin_write(storage_key_of(marker), "db"sv.bytes());
            session.indexed_db_store->put_metadata(marker.bytes());
            session.indexed_db_store->end_write(false);
            return true;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            if (!session.indexed_db_store)
                return false;
            auto found = false;
            session.indexed_db_store->load(
                storage_key_of(marker),
                1024,
                [&](ReadonlyBytes, ReadonlyBytes metadata) { found |= StringView { metadata } == marker; },
                [](auto...) { });
            return found;
        } });

    kinds.append({ "OPFS"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            if (!session.file_system_store)
                return false;
            return ask_file_system(*session.file_system_store, marker, true).error == Web::FileSystem::Error::None;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            if (!session.file_system_store)
                return false;
            return ask_file_system(*session.file_system_store, marker, false).error == Web::FileSystem::Error::None;
        } });

    kinds.append({ "HSTS"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            session.hsts_store->store_policy(host_of(marker), HTTP::HSTS::ParsedHSTSPolicy { AK::Duration::from_seconds(3600), false });
            return true;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            return session.hsts_store->is_known_hsts_host(host_of(marker));
        } });

    kinds.append({ "HTTP authentication"sv, false,
        [](Tab const& tab, StringView marker) {
            tab.session->authentication_store.set_credentials("https://example.test"_utf16, url_of(marker), "realm"sv, { marker, "password"sv });
            return true;
        },
        [](Tab const& tab, StringView marker) {
            return tab.session->authentication_store.authorization_for_url("https://example.test"_utf16, url_of(marker)).has_value();
        } });

    // NB: An allowed site, as a private session also honors the sites the ordinary session blocks.
    kinds.append({ "permission"sv, true,
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            session.permission_manager->set_decision(Web::Permissions::PermissionName::Geolocation, url_of(marker).origin(), WebView::PermissionDecision::Allow);
            return true;
        },
        [](Tab const& tab, StringView marker) {
            auto& session = *tab.session;
            return session.permission_manager->site_permission(Web::Permissions::PermissionName::Geolocation, url_of(marker).origin()).decision.has_value();
        } });

    return kinds;
}

WebView::PersistentSessionOptions exclusive_profile()
{
    return {
        .disable_sql_database = WebView::DisableSQLDatabase::No,
        .might_share_profile = false,
        .previous_session_cookies = WebView::CookieJar::PreviousSessionCookies::Discard,
    };
}

// The sessions of one run of the browser on the profile in the directory.
class Run {
public:
    Run(Test::TemporaryDirectory const& directory, bool with_private_session)
    {
        auto root = directory.path().string();
        auto default_session = MUST(WebView::create_persistent_session(
            { .data_directory = root, .permissions_file = directory.path().append("Permissions.json"sv).string() },
            exclusive_profile(), download_store_migrator));
        VERIFY(default_session.database_is_writable);
        add("default"sv, default_session.session);

        if (with_private_session) {
            auto private_session = BrowsingSession::create(WebView::IsPrivate::Yes);
            private_session->permission_manager = WebView::PermissionManager::create_for_private_session(*default_session.session->permission_manager);
            add("private"sv, private_session);
        }

        m_containers = make<WebView::ContainerSessions>(WebView::ContainerRegistry::load(root), root, exclusive_profile());
        auto const& containers = m_containers->registry().containers();
        add("alpha"sv, MUST(m_containers->session_for(containers[0].id)));
        add("beta"sv, MUST(m_containers->session_for(containers[1].id)));
    }

    ~Run()
    {
        // NB: The private session follows the ordinary one, so it goes first.
        while (!m_sessions.is_empty())
            m_sessions.take_last();
        m_containers.clear();
    }

    Vector<Tab> const& sessions() const { return m_sessions; }

private:
    void add(StringView marker, NonnullRefPtr<BrowsingSession> session)
    {
        auto initial_history_entry = MUST(WebView::CanonicalSessionHistoryEntry::create_from_descriptor(Web::HTML::create_initial_session_history_entry_descriptor({}, {}, {}, {})));
        m_sessions.append({ marker, move(session), make<WebView::CanonicalTraversable>(Web::HTML::CrossProcessId {}, move(initial_history_entry)) });
    }

    OwnPtr<WebView::ContainerSessions> m_containers;
    Vector<Tab> m_sessions;
};

void expect_isolated(Run const& run, Kind const& kind, HashTable<StringView> const& written)
{
    for (auto const& owner : run.sessions()) {
        if (!written.contains(owner.marker))
            continue;
        for (auto const& reader : run.sessions()) {
            auto holds = kind.holds(reader, owner.marker);
            if (&reader == &owner && !holds)
                FAIL(ByteString::formatted("{} of {} is missing from its own session", kind.name, owner.marker));
            if (&reader != &owner && holds)
                FAIL(ByteString::formatted("{} of {} is visible in {}", kind.name, owner.marker, reader.marker));
        }
    }
}

}

TEST_CASE(v2_stores_are_isolated_between_sessions_and_across_restart)
{
    // NB: Loading the stored service worker registrations defers work to the event loop the browser always has.
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    auto all_kinds = kinds();

    Vector<HashTable<StringView>> written_by_kind;
    {
        Run run { directory, true };
        for (auto& kind : all_kinds) {
            HashTable<StringView> written;
            for (auto const& entry : run.sessions()) {
                if (kind.write(entry, entry.marker))
                    written.set(entry.marker);
                else if (entry.marker != "private"sv)
                    FAIL(ByteString::formatted("{} has no store for {}", entry.marker, kind.name));
            }
            // The default session and both containers keep every kind.
            EXPECT(written.contains("default"sv) && written.contains("alpha"sv) && written.contains("beta"sv));
            expect_isolated(run, kind, written);
            written_by_kind.append(move(written));
        }
    }

    // A new run finds the data of the sessions that keep theirs on disk, each in its own session only.
    Run run { directory, false };
    for (size_t i = 0; i < all_kinds.size(); ++i) {
        auto& kind = all_kinds[i];
        if (!kind.persists)
            continue;
        auto written = written_by_kind[i];
        written.remove("private"sv);
        expect_isolated(run, kind, written);
    }
}

TEST_CASE(v2_private_session_honors_only_the_blocks_of_the_default_session)
{
    Core::EventLoop event_loop;
    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    Run run { directory, true };
    auto const& sessions = run.sessions();
    auto& default_session = *sessions[0].session;
    auto& private_session = *sessions[1].session;
    auto& container = *sessions[2].session;

    auto origin = url_of("blocked"sv).origin();
    auto geolocation = Web::Permissions::PermissionName::Geolocation;
    default_session.permission_manager->set_decision(geolocation, origin, WebView::PermissionDecision::Block);

    EXPECT(private_session.permission_manager->site_permission(geolocation, origin).effective_state == Web::Permissions::EffectiveState::Denied);
    EXPECT(private_session.permission_manager->site_permission(geolocation, origin).decision == WebView::PermissionDecision::Block);
    EXPECT(!container.permission_manager->site_permission(geolocation, origin).decision.has_value());
    EXPECT(container.permission_manager->site_permission(geolocation, origin).effective_state != Web::Permissions::EffectiveState::Denied);
}
