/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/Array.h>
#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/Cookie/ParsedCookie.h>
#include <LibHTTP/HSTS/ParsedHSTSPolicy.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/FileSystem/FileSystemRequest.h>
#include <LibWebCommon/HTML/Scripting/EnvironmentId.h>
#include <LibWebCommon/WebExtensions/DocumentId.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContainerSessions.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/DownloadStore.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionBackgroundPage.h>
#include <LibWebView/ExtensionRegistry.h>
#include <LibWebView/ExtensionCookieStores.h>
#include <LibWebView/ExtensionMenus.h>
#include <LibWebView/ExtensionSidebar.h>
#include <LibWebView/ExtensionTabs.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/NotificationManager.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/PersistentSession.h>
#include <LibWebView/RecordingNotificationBackend.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/Utilities.h>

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

// The tests below run pages in tabs of a whole application, whose sessions hear of each other's changes only through
// the browser process.

namespace {

using HeadlessTab = NonnullOwnPtr<WebView::HeadlessWebView>;

constexpr auto cookie_change_page = R"html(<!DOCTYPE html><script>
document.title = "ready";
cookieStore.addEventListener("change", event => {
    for (const cookie of event.changed)
        document.title += " " + cookie.value;
});
</script>)html"sv;

constexpr auto broadcast_channel_page = R"html(<!DOCTYPE html><script>
window.channel = new BroadcastChannel("isolation");
channel.onmessage = event => (document.title += " " + event.data);
document.title = "ready";
</script>)html"sv;

// The page starts as many dedicated workers as it is asked for, and says how many started and how many failed.
constexpr auto workers_page = R"html(<!DOCTYPE html><script>
const count = Number(new URLSearchParams(location.search).get("count"));
let started = 0;
let failed = 0;
// NB: The script is a blob, so that no worker waits on the test server.
const script = URL.createObjectURL(new Blob(["postMessage('started');"], { type: "text/javascript" }));
const report = () => {
    if (started + failed === count)
        document.title = `ready ${started} ${failed}`;
};
window.workers = [];
for (let i = 0; i < count; ++i) {
    const worker = new Worker(script);
    worker.onmessage = () => { ++started; report(); };
    worker.onerror = () => { ++failed; report(); };
    workers.push(worker);
}
</script>)html"sv;

Test::PageResponse respond(StringView path)
{
    if (path.starts_with("/cookies"sv))
        return { .body = cookie_change_page };
    if (path.starts_with("/broadcast"sv))
        return { .body = broadcast_channel_page };
    return { .body = workers_page };
}

Core::AnonymousBuffer load_test_theme()
{
    return MUST(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
}

ByteString title_of(WebView::HeadlessWebView const& tab)
{
    return tab.title().to_byte_string();
}

void wait_for_title(WebView::HeadlessWebView const& tab, Function<bool(ByteString const&)> const& done)
{
    Core::EventLoop::current().spin_until([&] { return done(title_of(tab)); });
}

HeadlessTab open_tab(Core::AnonymousBuffer const& theme, WebView::SessionKey const& key, URL::URL const& url)
{
    auto tab = WebView::HeadlessWebView::create(theme, { 800, 600 }, key);
    tab->load_from_browser_ui(url);
    wait_for_title(*tab, [](auto const& title) { return title.starts_with("ready"sv); });
    return tab;
}

// The sessions each test compares: two containers, the default session and the private one.
Vector<WebView::SessionKey> sessions_to_compare()
{
    auto const& containers = WebView::Application::containers();
    return { containers[0].id, containers[1].id, WebView::DefaultSession {}, WebView::PrivateSession {} };
}

void set_marker_cookie(WebView::HeadlessWebView const& tab, URL::URL const& url, StringView marker)
{
    auto cookie = HTTP::Cookie::parse_cookie(url, ByteString::formatted("marker={}", marker)).release_value();
    tab.session().cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
}

// An extension that tells the server of the pages it sees what it saw: the requests for the page /v22, the changes of its
// cookie, and the cookies that cookies.getAll() gives. Its content script marks the page, which shows in the page's title.
// NB: A content script's messages reach only the extension's documents of its own session, so the content script of a
//     container would not reach the background page; the mark shows it ran at all.
constexpr auto observing_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Observes every session it may",
    "version": "1.0",
    "permissions": ["cookies", "webRequest", "<all_urls>"],
    "background": { "scripts": ["background.js"] },
    "content_scripts": [{ "matches": ["<all_urls>"], "js": ["content.js"], "run_at": "document_start" }]
})json"sv;

// NB: Each thing seen is told as "<store ID> <marker>". A cookie is told by the store it was asked of or came with.
constexpr auto observing_extension_background = R"js(const seen = { requests: [], changed: [] };
const stores = new Set([undefined]);
browser.webRequest.onBeforeRequest.addListener(details => {
    const url = new URL(details.url);
    if (url.pathname !== "/v22")
        return;
    stores.add(details.cookieStoreId);
    seen.requests.push(`${details.cookieStoreId} ${url.searchParams.get("marker")}`);
}, { urls: ["<all_urls>"] });
browser.cookies.onChanged.addListener(change => {
    if (change.cookie.name === "v22" && !change.removed)
        seen.changed.push(`${change.cookie.storeId} ${change.cookie.value}`);
});
let reportURL = null;
const report = async () => {
    const all = [];
    for (const storeId of stores) {
        const cookies = await browser.cookies.getAll(storeId ? { name: "v22", storeId } : { name: "v22" });
        all.push(...cookies.map(cookie => `${storeId ?? "unnamed"} ${cookie.value}`));
    }
    fetch(reportURL + "?" + encodeURIComponent(JSON.stringify({ ...seen, all })));
};
browser.runtime.onMessage.addListener((message, sender) => {
    if (!reportURL) {
        reportURL = new URL("/report", sender.url).href;
        setInterval(report, 50);
    }
    return Promise.resolve(sender.tab.cookieStoreId);
});
)js"sv;

constexpr auto observing_extension_content_script = R"js(browser.runtime.sendMessage("loaded").then(storeId => {
    const answer = () => (document.title = "answered " + storeId);
    if (document.readyState === "complete")
        answer();
    else
        addEventListener("load", answer);
});
)js"sv;

// The page that the tab of each session loads, which sets a cookie named after that session. A content script that the
// background page answers changes its title.
constexpr auto observed_page = "<!DOCTYPE html><title>ready</title>"sv;

constexpr auto changing_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Changes containers",
    "version": "1.0",
    "permissions": ["contextualIdentities", "cookies", "tabs", "<all_urls>"],
    "background": { "scripts": ["background.js"] }
})json"sv;

// NB: The test puts the URL of its server before this.
constexpr auto changing_extension_background = R"js(const log = { events: [] };
const messageOf = promise => promise.then(() => "no error", error => error.message);
const containers = browser.contextualIdentities;
for (const event of ["onCreated", "onUpdated", "onRemoved"])
    containers[event].addListener(({ contextualIdentity }) => log.events.push(`${event} ${contextualIdentity.name}`));
const run = async () => {
    const { cookieStoreId: storeId } = await containers.create({ name: "Made", color: "red", icon: "pet" });
    log.storeId = storeId;
    const updated = await containers.update(storeId, { name: "Renamed" });
    const icon = new Image();
    icon.src = updated.iconUrl;
    await icon.decode();
    const context = document.createElement("canvas").getContext("2d");
    context.drawImage(icon, 0, 0);
    log.iconShows = context.getImageData(0, 0, 16, 16).data.some(value => value !== 0);
    log.updated = `${updated.name} ${updated.color} ${updated.icon}`;
    await containers.move(storeId, 0);
    log.order = (await containers.query({})).map(container => container.name).join();
    log.badColor = await messageOf(containers.create({ name: "Bad", color: "beige", icon: "pet" }));

    const cookie = { url: server, name: "c", storeId };
    log.set = (await browser.cookies.set({ ...cookie, value: "v" })).storeId === storeId;
    log.inStore = (await browser.cookies.get(cookie)).value;
    log.inDefault = await browser.cookies.get({ url: server, name: "c" });

    const tab = await browser.tabs.create({ url: server + "page", cookieStoreId: storeId });
    log.tab = tab.cookieStoreId === storeId;
    log.queried = (await browser.tabs.query({ cookieStoreId: storeId })).map(({ id }) => id).join() === String(tab.id);
    log.stores = (await browser.cookies.getAllCookieStores()).some(({ id, tabIds }) => id === storeId && tabIds.includes(tab.id));
    log.unknownStore = await messageOf(browser.tabs.create({ cookieStoreId: "firefox-container-1" }));

    log.removed = (await containers.remove(storeId)).name;
    log.gone = await messageOf(containers.get(storeId));
    log.setInGone = await messageOf(browser.cookies.set({ ...cookie, value: "v" }));
};
run().catch(error => (log.error = error.message)).then(() => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log))));
)js"sv;

constexpr auto associating_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Associates sites with containers",
    "version": "1.0",
    "permissions": ["contextualIdentities", "downloads"],
    "background": { "scripts": ["background.js"] }
})json"sv;

// NB: The test puts the URL of its server before this. Each association is told as "<site> <container> <subdomains>", and
//     one that is gone as "<site>" alone.
constexpr auto associating_extension_background = R"js(const log = { events: [], ready: false };
const messageOf = promise => promise.then(() => "no error", error => error.message);
const containers = browser.contextualIdentities;
const names = {};
const text = association => {
    if (association === null)
        return "null";
    if (Object.keys(association).join() === "site")
        return association.site;
    return `${association.site} ${names[association.cookieStoreId]} ${association.includeSubdomains}`;
};
containers.onCreated.addListener(({ contextualIdentity }) => (names[contextualIdentity.cookieStoreId] = contextualIdentity.name));
containers.onSiteAssociationChanged.addListener(change => log.events.push(text(change)));
containers.onRemoved.addListener(({ contextualIdentity }) => log.events.push(`removed ${contextualIdentity.name}`));
const get = async site => text(await containers.getSiteAssociation({ site }));
const query = async details => (await containers.querySiteAssociations(details)).map(text).join();
const run = async () => {
    const stores = {};
    for (const { name, cookieStoreId } of await containers.query({})) {
        stores[name] = cookieStoreId;
        names[cookieStoreId] = name;
    }
    const { Work, Banking } = stores;

    log.rulesThatAreNoAssociations = await query({});
    log.getNone = await get("example.com");
    log.set = await messageOf(containers.setSiteAssociation({ site: "Example.COM", cookieStoreId: Work }));
    log.getExact = await get("example.com");
    log.getSubdomainOfExact = await get("www.example.com");
    // NB: These two change nothing, so no event tells of them.
    await containers.setSiteAssociation({ site: "example.com", cookieStoreId: Work });
    await containers.setSiteAssociation({ site: "example.com", cookieStoreId: Work, includeSubdomains: false });
    await containers.setSiteAssociation({ site: "example.com", cookieStoreId: Work, includeSubdomains: true });
    log.getSubdomain = await get("a.www.example.com");
    await containers.setSiteAssociation({ site: "shop.example.com", cookieStoreId: Banking });
    log.getMoreExact = await get("shop.example.com");
    log.getParent = await get("example.com");
    log.queryAll = await query({});
    log.queryStore = await query({ cookieStoreId: Banking });
    log.querySite = await query({ site: "EXAMPLE.com" });
    log.querySiteIsExact = await query({ site: "www.example.com" });
    log.queryBoth = await query({ site: "example.com", cookieStoreId: Banking });
    log.remove = await messageOf(containers.removeSiteAssociation({ site: "shop.example.com" }));
    log.removeMissing = await messageOf(containers.removeSiteAssociation({ site: "missing.example" }));
    log.removePathRule = await messageOf(containers.removeSiteAssociation({ site: "path.example" }));

    log.invalidSites = [];
    for (const site of ["", "x:8080", "*.x", "x/path", "u@x", "[::1]"]) {
        const messages = new Set([
            await messageOf(containers.setSiteAssociation({ site, cookieStoreId: Work })),
            await messageOf(containers.removeSiteAssociation({ site })),
            await messageOf(containers.getSiteAssociation({ site })),
            await messageOf(containers.querySiteAssociations({ site })),
        ]);
        log.invalidSites.push([...messages].join());
    }
    const set = details => messageOf(containers.setSiteAssociation({ site: "x.example", cookieStoreId: Work, ...details }));
    log.address = await set({ site: "127.0.0.1", includeSubdomains: true });
    log.publicSuffix = await set({ site: "Co.uk", includeSubdomains: true });
    log.unknownStore = await set({ cookieStoreId: "firefox-container-1" });
    log.defaultStore = await set({ cookieStoreId: "firefox-default" });
    log.queryUnknownStore = await messageOf(containers.querySiteAssociations({ cookieStoreId: "firefox-container-1" }));
    log.unknownProperty = await set({ neverAsk: true });
    log.notBoolean = await set({ includeSubdomains: "yes" });
    log.noStore = await set({ cookieStoreId: null });
    log.noSite = await messageOf(containers.getSiteAssociation({}));
    const refused = await messageOf(browser.downloads.download({ url: "data:,x", cookieStoreId: Work }));
    log.downloadWithoutCookiesPermission = refused.replace(Work, "Work");
    log.final = await query({});
};
const report = () => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log)));
run().catch(error => (log.error = error.message)).then(() => {
    log.ready = true;
    setInterval(report, 50);
});
)js"sv;

constexpr auto downloading_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Downloads with the cookies of a container",
    "version": "1.0",
    "permissions": ["contextualIdentities", "cookies", "downloads", "<all_urls>"],
    "background": { "scripts": ["background.js"] }
})json"sv;

// NB: The test puts the URL of its server before this.
constexpr auto downloading_extension_background = R"js(const log = { created: [] };
const messageOf = promise => promise.then(() => "no error", error => error.message);
let store = null;
const storeName = id => (id === store ? "container" : id);
browser.downloads.onCreated.addListener(item => log.created.push(storeName(item.cookieStoreId)));
const download = async options => {
    const id = await browser.downloads.download(options);
    for (;;) {
        const [item] = await browser.downloads.search({ id });
        if (item.state !== "in_progress") {
            log.filenames = [...(log.filenames ?? []), item.filename];
            return `${item.state} ${storeName(item.cookieStoreId)}`;
        }
        await new Promise(resolve => setTimeout(resolve, 20));
    }
};
const files = async query => (await browser.downloads.search(query)).map(({ url }) => new URL(url).pathname).join();
const run = async () => {
    store = (await browser.contextualIdentities.query({ name: "Work" }))[0].cookieStoreId;
    log.contained = await download({ url: server + "contained", filename: "contained.txt", cookieStoreId: store });
    log.default = await download({ url: server + "default", filename: "default.txt" });
    log.namedDefault = await download({ url: server + "named", filename: "named.txt", cookieStoreId: "firefox-default" });
    // NB: The bytes of the blob are kept in the session of this page.
    const blob = URL.createObjectURL(new Blob(["blob"]));
    log.blob = await download({ url: blob, filename: "blob.txt", cookieStoreId: store });
    log.inStore = (await browser.downloads.search({ cookieStoreId: store })).length;
    log.inDefault = await files({ cookieStoreId: "firefox-default" });

    const unknown = { url: server + "unknown", filename: "unknown.txt", cookieStoreId: "firefox-container-1" };
    log.unknown = await messageOf(browser.downloads.download(unknown));
    // NB: The first of these must not leave the extension waiting for a dialog that never opened.
    log.unknownSaveAs = await messageOf(browser.downloads.download({ ...unknown, saveAs: true }));
    log.unknownSaveAsAgain = await messageOf(browser.downloads.download({ ...unknown, saveAs: true }));
    log.private = await messageOf(browser.downloads.download({ ...unknown, cookieStoreId: "firefox-private" }));
    log.saveAs = await download({ url: server + "saved", filename: "saved.txt", saveAs: true, cookieStoreId: store });

    // NB: The test removes the container while the user would choose where this file goes.
    log.gone = await messageOf(browser.downloads.download({ url: "data:,x", filename: "gone.txt", saveAs: true, cookieStoreId: store }));
    log.removed = (await browser.contextualIdentities.query({ name: "Work" })).length === 0;
    log.saveAsAfterGone = await download({ url: "data:,x", filename: "after.txt", saveAs: true });
    log.inRemovedStore = (await browser.downloads.search({ cookieStoreId: store })).length;
};
run().catch(error => (log.error = error.message)).then(() => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log))));
)js"sv;

void write_file(LexicalPath const& path, StringView contents)
{
    auto file = MUST(Core::File::open(path.string(), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    MUST(file->write_until_depleted(contents.bytes()));
}

// The pid of the spare WebContent process, once the browser has one.
pid_t wait_for_spare_web_content_process()
{
    Optional<pid_t> spare_pid;
    Core::EventLoop::current().spin_until([&] {
        WebView::Application::process_manager().for_each_process([&](WebView::Process& process) {
            if (process.type() == WebView::ProcessType::WebContent && process.title() == "(spare)"_utf16)
                spare_pid = process.pid();
        });
        return spare_pid.has_value();
    });
    return *spare_pid;
}

// Opens popups without the user's input, and keeps the session of each tab that a click on a notification whose page is
// gone opens.
class OpenerTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(OpenerTestApplication)

public:
    explicit OpenerTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    Vector<WebView::SessionKey> const& sessions_of_notification_tabs() const { return m_sessions_of_notification_tabs; }

private:
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        browser_options.allow_popups = WebView::AllowPopups::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }

    virtual NonnullOwnPtr<WebView::NotificationBackend> create_notification_backend() override
    {
        return make<WebView::RecordingNotificationBackend>();
    }

    virtual void open_url_in_new_tab_from_notification(URL::URL const&, Web::PageId, WebView::CanonicalTraversable*, WebView::SessionKey const& session_key) override
    {
        m_sessions_of_notification_tabs.append(session_key);
    }

    Vector<WebView::SessionKey> m_sessions_of_notification_tabs;
};

class SidebarOpenerApplication final : public OpenerTestApplication {
    WEB_VIEW_APPLICATION(SidebarOpenerApplication)

public:
    using OpenerTestApplication::OpenerTestApplication;

    virtual bool ui_places_tabs_in_windows() const override { return true; }

    virtual OwnPtr<WebView::ExtensionSidebar> create_extension_sidebar(WebView::ViewImplementation& tab, u64 window_id, String extension_id) override
    {
        auto created = OpenerTestApplication::create_extension_sidebar(tab, window_id, move(extension_id));
        sidebar = created.ptr();
        return created;
    }

    WebView::ExtensionSidebar* sidebar { nullptr };
};

// Opens the tabs that extensions ask for, and closes those of a container before it is removed, as the UI does.
class ExtensionTabsApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(ExtensionTabsApplication)

public:
    explicit ExtensionTabsApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual Optional<WebView::ViewImplementation&> open_blank_new_tab(Web::HTML::ActivateTab, WebView::ViewImplementation const*, Optional<WebView::SessionKey> const& session_key) const override
    {
        auto key = session_key.value_or(WebView::DefaultSession {});
        m_store_ids_of_opened_tabs.append(WebView::ExtensionCookieStores::id_of(key));
        m_opened_tabs.append(WebView::HeadlessWebView::create(load_test_theme(), { 800, 600 }, key));
        if (on_tab_opened)
            on_tab_opened(*m_opened_tabs.last());
        return *m_opened_tabs.last();
    }

    Function<void(WebView::HeadlessWebView&)> on_tab_opened;

    virtual CloseTabs close_tabs_in_ui(bool) override
    {
        return [this](ContainerTabs tabs, Function<void()> done) {
            m_opened_tabs.remove_all_matching([&](auto const& tab) { return tabs.view_ids.contains_slow(tab->view_id()); });
            done();
        };
    }

    Vector<String> const& store_ids_of_opened_tabs() const { return m_store_ids_of_opened_tabs; }

private:
    mutable Vector<NonnullOwnPtr<WebView::HeadlessWebView>> m_opened_tabs;
    mutable Vector<String> m_store_ids_of_opened_tabs;
};

// Calls a function when a download is about to get its path, which with saveAs is while the user would choose it.
class DownloadsApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(DownloadsApplication)

public:
    explicit DownloadsApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    Function<void()> on_path_chosen;

private:
    virtual ErrorOr<ByteString> default_download_directory() const override
    {
        if (on_path_chosen)
            on_path_chosen();
        return Test::HeadlessApplication::default_download_directory();
    }
};

// A tab that keeps the views that the browser UI would open as new tabs or windows for it.
class TabOpeningTabs final : public WebView::HeadlessWebView {
public:
    static NonnullOwnPtr<TabOpeningTabs> create(Core::AnonymousBuffer theme, WebView::SessionKey const& key)
    {
        auto view = adopt_own(*new TabOpeningTabs(move(theme), MUST(WebView::Application::session_for_new_view(key))));
        MUST(view->initialize_tab(Web::HTML::VisibilityState::Visible));
        return view;
    }

    Vector<WebView::ViewImplementation*> const& opened() const { return m_opened; }

private:
    TabOpeningTabs(Core::AnonymousBuffer theme, WebView::ViewSession session)
        : HeadlessWebView(move(theme), { 800, 600 }, move(session))
    {
    }

    virtual WebView::ViewImplementation* create_view_for_new_tab_or_window(WebView::SessionKey const& session_key) override
    {
        auto* view = HeadlessWebView::create_view_for_new_tab_or_window(session_key);
        m_opened.append(view);
        return view;
    }

    Vector<WebView::ViewImplementation*> m_opened;
};

// Keeps each view that a tab opens for its pages, as window.open() and a link with a target do.
void record_popups(WebView::HeadlessWebView& tab, Vector<WebView::HeadlessWebView*>& popups)
{
    tab.on_new_web_view = [open_popup = move(tab.on_new_web_view), &popups](auto activate_tab, auto hints, WebView::CanonicalTraversable& traversable) mutable {
        auto handle = open_popup(activate_tab, hints, traversable);
        popups.append(&static_cast<WebView::HeadlessWebView&>(*WebView::ViewImplementation::find_view_by_handle(handle)));
        return handle;
    };
}

void expect_in_session_of(WebView::ViewImplementation& view, WebView::ViewImplementation& opener)
{
    EXPECT(view.session_key() == opener.session_key());
    EXPECT_EQ(&view.session(), &opener.session());
    EXPECT_EQ(&view.page().client().session(), &opener.session());
}

void middle_click_at(WebView::ViewImplementation& view, Web::DevicePixelPoint position)
{
    for (auto type : { Web::MouseEvent::Type::MouseDown, Web::MouseEvent::Type::MouseUp }) {
        view.enqueue_input_event(Web::MouseEvent {
            .type = type,
            .position = position,
            .screen_position = position,
            .button = Web::UIEvents::MouseButton::Middle,
            .buttons = type == Web::MouseEvent::Type::MouseDown ? Web::UIEvents::MouseButton::Middle : Web::UIEvents::MouseButton::None,
            .click_count = 1,
            .browser_data = nullptr,
        });
    }
}

// Loads an extension whose background script starts with the URL of the server, which it sends its log to.
void load_reporting_extension(WebView::Application& app, Test::TemporaryDirectory const& directory, Test::PageServer const& server, StringView manifest, StringView background)
{
    write_file(directory.path().append("manifest.json"sv), manifest);
    write_file(directory.path().append("background.js"sv), ByteString::formatted("const server = \"{}\";\n{}", server.url("127.0.0.1"sv, "/"sv), background));
    if (auto extension = app.load_extension_with_new_id_for_testing(directory.path().string()); extension.is_error())
        FAIL(ByteString::formatted("Unable to load the extension: {}", extension.error()));
}

Optional<JsonObject> reported_log(StringView path)
{
    if (!path.starts_with("/report?"sv))
        return {};
    return MUST(JsonValue::from_string(URL::percent_decode(path.substring_view("/report?"sv.length())))).as_object();
}

void expect_logged(JsonObject const& log, StringView key, StringView expected)
{
    auto actual = log.get_string(key).value_or("(none)"_string);
    if (actual != expected)
        FAIL(ByteString::formatted("{} is \"{}\", not \"{}\"", key, actual, expected));
}

// The pages the opener tests load, each titled by its path.
Test::PageResponse opener_test_page(StringView path)
{
    if (path == "/link"sv)
        return { .body = R"html(<!DOCTYPE html><title>ready</title><body style="margin: 0"><a href="/opened" style="display: block; height: 100vh">link</a>)html"sv };
    if (path == "/notify"sv)
        return { .body = R"html(<!DOCTYPE html><script>new Notification("v6"); document.title = "ready";</script>)html"sv };
    if (path == "/container"sv)
        return { .body = "<!DOCTYPE html><title>container</title>"sv };
    if (path == "/again"sv)
        return { .body = "<!DOCTYPE html><title>again</title>"sv };
    if (path == "/away"sv)
        return { .body = "<!DOCTYPE html><title>away</title>"sv };
    return { .body = "<!DOCTYPE html><title>ready</title>"sv };
}

}

TEST_CASE(v4_container_tab_skips_spare)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();

    // NB: Spare processes are off by default.
    auto tab_settings = app->settings().tab_settings();
    tab_settings.keep_spare_web_content_process = true;
    app->settings().set_tab_settings(tab_settings);

    // A tab of the default session makes the browser launch a spare.
    auto first_tab = WebView::HeadlessWebView::create(theme, { 800, 600 });
    auto spare_pid = wait_for_spare_web_content_process();

    // NB: The event loop does not run between creating a tab and reading its pid, so a spare taken by the tab
    //     would not yet have been replaced.
    auto const& containers = WebView::Application::containers();
    for (WebView::SessionKey key : { WebView::SessionKey { containers[0].id }, WebView::SessionKey { WebView::PrivateSession {} } }) {
        auto tab = WebView::HeadlessWebView::create(theme, { 800, 600 }, key);
        EXPECT_NE(tab->web_content_pid(), spare_pid);
        EXPECT_EQ(wait_for_spare_web_content_process(), spare_pid);
    }

    // The spare was there to take all along: the next tab of the default session takes it.
    auto second_tab = WebView::HeadlessWebView::create(theme, { 800, 600 });
    EXPECT_EQ(second_tab->web_content_pid(), spare_pid);
}

TEST_CASE(v2_cookie_change_notice_stays_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();
    Test::PageServer server { respond };
    auto url = server.url("127.0.0.1"sv, "/cookies"sv);

    auto keys = sessions_to_compare();
    Vector<HeadlessTab> tabs;
    for (auto const& key : keys)
        tabs.append(open_tab(theme, key, url));

    // The first session's tab hears of the cookie set in its session.
    set_marker_cookie(*tabs[0], url, "first"sv);
    wait_for_title(*tabs[0], [](auto const& title) { return title == "ready first"sv; });

    // Each other tab hears of the cookie set in its own session, and of nothing before it.
    for (size_t index = 1; index < tabs.size(); ++index) {
        auto marker = ByteString::formatted("other{}", index);
        set_marker_cookie(*tabs[index], url, marker);
        wait_for_title(*tabs[index], [&](auto const& title) { return title.ends_with(marker); });
        EXPECT_EQ(title_of(*tabs[index]), ByteString::formatted("ready {}", marker));
    }
}

TEST_CASE(v2_broadcast_channel_message_stays_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();
    Test::PageServer server { respond };
    auto url = server.url("127.0.0.1"sv, "/broadcast"sv);

    // Two tabs of each session, so that each message has a receiver in the session of its sender.
    auto keys = sessions_to_compare();
    Vector<HeadlessTab> senders;
    Vector<HeadlessTab> receivers;
    for (auto const& key : keys) {
        senders.append(open_tab(theme, key, url));
        receivers.append(open_tab(theme, key, url));
    }

    senders[0]->run_javascript("channel.postMessage('first');"_string);
    wait_for_title(*receivers[0], [](auto const& title) { return title == "ready first"sv; });

    // The browser process sends each process its messages in order, so a receiver that had the first message would
    // have it before the one of its own session.
    for (size_t index = 1; index < receivers.size(); ++index) {
        auto marker = ByteString::formatted("other{}", index);
        senders[index]->run_javascript(MUST(String::formatted("channel.postMessage('{}');", marker)));
        wait_for_title(*receivers[index], [&](auto const& title) { return title.ends_with(marker); });
        EXPECT_EQ(title_of(*receivers[index]), ByteString::formatted("ready {}", marker));
    }
}

TEST_CASE(v7_worker_limit_counts_the_workers_of_each_session_apart)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv, 120 };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();
    Test::PageServer server { respond };

    // The first session fills the limit of the site, and the worker past it fails.
    auto keys = sessions_to_compare();
    auto full_tab = open_tab(theme, keys[0], server.url("127.0.0.1"sv, "/workers?count=65"sv));
    EXPECT_EQ(title_of(*full_tab), "ready 64 1"sv);

    // The same site still starts workers in every other session.
    for (size_t index = 1; index < keys.size(); ++index) {
        auto tab = open_tab(theme, keys[index], server.url("127.0.0.1"sv, "/workers?count=1"sv));
        EXPECT_EQ(title_of(*tab), "ready 1 0"sv);
    }
}

TEST_CASE(v22_store_id_follows_from_the_container)
{
    // NB: Extensions keep these IDs, so the same container must have the same one in every version of the browser.
    auto id = WebView::ContainerId::from_string("0000000a-000b-4000-8000-000000000000"sv).release_value();
    EXPECT_EQ(WebView::ExtensionCookieStores::id_of(id), "firefox-container-655371"sv);
    EXPECT_EQ(WebView::ExtensionCookieStores::id_of(WebView::DefaultSession {}), "firefox-default"sv);
    EXPECT_EQ(WebView::ExtensionCookieStores::id_of(WebView::PrivateSession {}), "firefox-private"sv);
}

TEST_CASE(v22_session_of_a_removed_container_is_never_taken_for_the_default_one)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto id = WebView::Application::containers()[0].id;
    auto session = TRY_OR_FAIL(WebView::Application::session_for(id));
    EXPECT(WebView::Application::session_key_of(*session) == WebView::SessionKey { id });

    // NB: A process of the container may hold the session, and still make requests, once the container is gone.
    auto removal = app->remove_container(id);
    Core::EventLoop::current().spin_until([&] { return removal->is_resolved() || removal->is_rejected(); });
    EXPECT(!WebView::ExtensionCookieStores::key_of(WebView::ExtensionCookieStores::id_of(id)).has_value());
    EXPECT(WebView::Application::session_key_of(*session) == WebView::SessionKey { id });
    EXPECT(WebView::Application::session_key_of(WebView::Application::default_session()).has<WebView::DefaultSession>());
}

TEST_CASE(v22_extensions_see_each_container_by_its_store_and_no_private_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();

    // What the extension saw, as it last told.
    Optional<JsonObject> seen;
    ByteString set_cookie;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        auto query = path.find('?').map([&](size_t index) { return path.substring_view(index + 1); }).value_or({});
        if (path.starts_with("/report?"sv)) {
            if (auto report = JsonValue::from_string(URL::percent_decode(query)); !report.is_error() && report.value().is_object())
                seen = report.value().as_object();
            return {};
        }
        set_cookie = ByteString::formatted("Set-Cookie: v22={}\r\n", query.substring_view("marker="sv.length()));
        return { .headers = set_cookie, .body = observed_page };
    } };

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    write_file(directory.path().append("manifest.json"sv), observing_extension_manifest);
    write_file(directory.path().append("background.js"sv), observing_extension_background);
    write_file(directory.path().append("content.js"sv), observing_extension_content_script);
    auto extension = app->load_extension_with_new_id_for_testing(directory.path().string());
    if (extension.is_error())
        FAIL(ByteString::formatted("Unable to load the extension: {}", extension.error()));
    Core::EventLoop::current().spin_until([&] {
        auto* background_page = extension.value()->background_page();
        return background_page && background_page->has_finished_loading();
    });

    // The tab of the default session loads last, so that what the extension would see of the others reaches it first.
    struct Visit {
        StringView marker;
        WebView::SessionKey key;
    };
    Array visits {
        Visit { "private"sv, WebView::PrivateSession {} },
        Visit { "work"sv, WebView::Application::containers()[1].id },
        Visit { "personal"sv, WebView::Application::containers()[0].id },
        Visit { "default"sv, WebView::DefaultSession {} },
    };
    Vector<HeadlessTab> tabs;
    for (auto const& visit : visits)
        tabs.append(WebView::HeadlessWebView::create(theme, { 800, 600 }, visit.key));
    for (size_t index = 0; index < visits.size(); ++index) {
        tabs[index]->load_from_browser_ui(server.url("127.0.0.1"sv, ByteString::formatted("/v22?marker={}", visits[index].marker)));
        // A content script runs in each tab but the private one, and the background page answers it.
        auto expected_title = visits[index].key.has<WebView::PrivateSession>()
            ? ByteString { "ready"sv }
            : ByteString::formatted("answered {}", WebView::ExtensionCookieStores::id_of(visits[index].key));
        wait_for_title(*tabs[index], [&](auto const& title) { return title == expected_title; });
    }

    constexpr Array channels { "requests"sv, "changed"sv, "all"sv };
    auto saw = [&](StringView channel, StringView store_id, StringView marker) {
        auto entries = seen->get_array(channel);
        auto expected = MUST(String::formatted("{} {}", store_id, marker));
        return entries.has_value() && any_of(entries->values(), [&](JsonValue const& value) { return value.is_string() && value.as_string() == expected; });
    };
    Core::EventLoop::current().spin_until([&] {
        return seen.has_value() && all_of(channels, [&](auto channel) {
            return all_of(visits, [&](auto const& visit) {
                return visit.key.template has<WebView::PrivateSession>() || saw(channel, WebView::ExtensionCookieStores::id_of(visit.key), visit.marker);
            });
        });
    });

    // Nothing is told of the private tab, and what is told of the others has the store of its own session.
    for (auto channel : channels) {
        for (auto const& entry : seen->get_array(channel)->values()) {
            auto is_expected = entry.as_string() == "unnamed default"sv || any_of(visits, [&](auto const& visit) {
                return !visit.key.template has<WebView::PrivateSession>()
                    && entry.as_string() == MUST(String::formatted("{} {}", WebView::ExtensionCookieStores::id_of(visit.key), visit.marker));
            });
            if (!is_expected)
                FAIL(ByteString::formatted("The extension saw \"{}\" through {}", entry.as_string(), channel));
        }
    }
}

TEST_CASE(v22_extension_makes_uses_and_removes_a_container)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());

    Optional<JsonObject> log;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (path.starts_with("/report?"sv))
            log = MUST(JsonValue::from_string(URL::percent_decode(path.substring_view("/report?"sv.length())))).as_object();
        return { .body = "<!DOCTYPE html><title>ready</title>"sv };
    } };

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    write_file(directory.path().append("manifest.json"sv), changing_extension_manifest);
    write_file(directory.path().append("background.js"sv), ByteString::formatted("const server = \"{}\";\n{}", server.url("127.0.0.1"sv, "/"sv), changing_extension_background));
    auto extension = app->load_extension_with_new_id_for_testing(directory.path().string());
    if (extension.is_error())
        FAIL(ByteString::formatted("Unable to load the extension: {}", extension.error()));
    Core::EventLoop::current().spin_until([&] { return log.has_value(); });

    auto expect_string = [&](StringView key, StringView expected) {
        auto actual = log->get_string(key).value_or("(none)"_string);
        if (actual != expected)
            FAIL(ByteString::formatted("{} is \"{}\", not \"{}\"", key, actual, expected));
    };
    expect_string("error"sv, "(none)"sv);
    expect_string("updated"sv, "Renamed red pet"sv);
    expect_string("order"sv, "Renamed,Personal,Work,Banking,Shopping"sv);
    expect_string("badColor"sv, "Invalid color name beige for container"sv);
    expect_string("inStore"sv, "v"sv);
    EXPECT(log->get("inDefault"sv).has_value() && log->get("inDefault"sv)->is_null());
    for (auto key : { "iconShows"sv, "set"sv, "tab"sv, "queried"sv, "stores"sv })
        EXPECT(log->get_bool(key).value_or(false));
    expect_string("unknownStore"sv, "No cookie store exists with ID firefox-container-1"sv);
    expect_string("removed"sv, "Renamed"sv);
    auto store_id = log->get_string("storeId"sv).value_or({});
    expect_string("gone"sv, ByteString::formatted("Invalid contextual identity: {}", store_id));
    expect_string("setInGone"sv, ByteString::formatted("Invalid cookie store id: \"{}\"", store_id));
    EXPECT_EQ(log->get_array("events"sv)->serialized(), R"(["onCreated Made","onUpdated Renamed","onRemoved Renamed"])"sv);

    // The tab was in the container, and closed before the container went away.
    EXPECT_EQ(app->store_ids_of_opened_tabs(), Vector<String> { store_id });
    EXPECT_EQ(WebView::Application::containers().size(), 4u);
}

constexpr auto keeping_extension_background = R"js(const log = {};
const loaded = async id => {
    for (;;) {
        const tab = await browser.tabs.get(id);
        if (tab.status === "complete" && tab.title === "ready")
            return tab.cookieStoreId;
        await new Promise(resolve => setTimeout(resolve, 20));
    }
};
const run = async () => {
    const [{ cookieStoreId }] = await browser.contextualIdentities.query({ name: "Work" });
    log.store = cookieStoreId;
    const tab = await browser.tabs.create({ url: server + "page", cookieStoreId });
    log.created = await loaded(tab.id);
    log.duplicated = await loaded((await browser.tabs.duplicate(tab.id)).id);
    const discarded = await browser.tabs.create({ url: server + "discarded", cookieStoreId, active: false, discarded: true });
    log.discarded = discarded.discarded && discarded.cookieStoreId;
    const copy = await browser.tabs.duplicate(discarded.id);
    log.copyOfDiscarded = await loaded(copy.id);
    await browser.tabs.update(discarded.id, { active: true });
    log.activated = await loaded(discarded.id);
    const [emptyStore] = [await browser.tabs.create({ url: server + "none", cookieStoreId: "" })];
    log.unnamed = emptyStore.cookieStoreId;
};
run().catch(error => (log.error = error.message)).then(() => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log))));
)js"sv;

// The site is assigned to another container, which an extension overrides by naming a store.
TEST_CASE(v22_v24_duplicated_and_discarded_tabs_keep_the_container_that_the_extension_named)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    auto reopenings = 0u;
    app->on_tab_opened = [&](auto& tab) {
        if (!tab.session_key().template has<WebView::DefaultSession>())
            tab.on_reopen_in_container = [&](auto const&, auto const&, auto) { ++reopenings; };
    };

    Optional<JsonObject> log;
    Vector<ByteString> cookies;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value())
            log = report.release_value();
        return { .body = "<!DOCTYPE html><title>ready</title>"sv };
    } };
    server.on_request = [&](StringView request) {
        for (auto line : request.split_view("\r\n"sv)) {
            if (line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies.append(line.substring_view("Cookie: "sv.length()));
        }
    };
    auto url = server.url("127.0.0.1"sv, "/"sv);
    auto const& containers = WebView::Application::containers();
    auto cookie = HTTP::Cookie::parse_cookie(url, "owner=work"sv).release_value();
    MUST(WebView::Application::session_for(containers[1].id))->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    TRY_OR_FAIL(WebView::Application::set_assignment(*WebView::host_key_for_url(url), containers[0].id, true));

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    load_reporting_extension(*app, directory, server, changing_extension_manifest, keeping_extension_background);
    Core::EventLoop::current().spin_until([&] { return log.has_value() || reopenings != 0; });
    EXPECT_EQ(reopenings, 0u);
    VERIFY(log.has_value());
    expect_logged(*log, "error"sv, "(none)"sv);
    auto store = WebView::ExtensionCookieStores::id_of(containers[1].id);
    for (auto key : { "store"sv, "created"sv, "duplicated"sv, "discarded"sv, "copyOfDiscarded"sv, "activated"sv })
        expect_logged(*log, key, store);
    expect_logged(*log, "unnamed"sv, "firefox-default"sv);
    // Each of the four loads in the container had its cookies.
    EXPECT(cookies.size() >= 4);
    for (auto const& sent : cookies)
        EXPECT_EQ(sent, "owner=work"sv);
}

// tabs.discard() ends the page of a tab and leaves the tab in place.
TEST_CASE(v6_tab_that_an_extension_discards_loads_again_in_its_container)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Vector<ByteString> cookies;
    Test::PageServer server { [](StringView) -> Test::PageResponse { return { .headers = "Set-Cookie: owner=work\r\n"sv, .body = "<!DOCTYPE html><title>ready</title>"sv }; } };
    server.on_request = [&](StringView request) {
        cookies.append({});
        for (auto line : request.split_view("\r\n"sv)) {
            if (line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies.last() = line.substring_view("Cookie: "sv.length());
        }
    };
    WebView::SessionKey const work { WebView::Application::containers()[1].id };
    auto tab = WebView::HeadlessWebView::create(load_test_theme(), { 800, 600 }, work);
    tab->load_from_browser_ui(server.url("127.0.0.1"sv, "/page"sv));
    wait_for_title(*tab, [](auto const& title) { return title == "ready"sv; });
    Core::EventLoop::current().spin_until([&] { return !tab->is_loading(); });

    tab->set_current_tab_of_window(false);
    tab->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    auto is_done = false;
    tab->discard_for_extension([&] { is_done = true; });
    Core::EventLoop::current().spin_until([&] { return is_done; });
    VERIFY(tab->has_discarded_document());
    EXPECT(tab->session_key() == work);

    auto requests = cookies.size();
    tab->load_if_deferred();
    Core::EventLoop::current().spin_until([&] { return cookies.size() > requests && !tab->is_discarded() && !tab->is_loading(); });
    EXPECT_EQ(cookies.last(), "owner=work"sv);
    EXPECT(tab->session_key() == work);
    EXPECT(&tab->page().client().session() == &tab->session());
}

// The page shows the color of the cookie of its session, so that a capture tells whose page it is.
constexpr auto page_colored_by_its_cookie = R"html(<!DOCTYPE html><script>
document.documentElement.style.background = document.cookie === "owner=work" ? "rgb(255, 0, 0)" : "rgb(0, 0, 255)";
document.title = "ready";
</script>)html"sv;

constexpr auto naming_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Names tabs and documents of containers",
    "version": "1.0",
    "permissions": ["bookmarks", "contextualIdentities", "cookies", "menus", "menus.overrideContext", "scripting", "tabs", "webNavigation", "<all_urls>"],
    "background": { "scripts": ["background.js"] },
    "content_scripts": [{ "matches": ["<all_urls>"], "js": ["content.js"] }]
})json"sv;

constexpr auto naming_extension_content_script = R"js(browser.runtime.onMessage.addListener(() => Promise.resolve(document.cookie));
browser.runtime.onConnect.addListener(port => port.postMessage(document.cookie));
)js"sv;

// NB: The background script of each test follows this.
constexpr auto naming_extension_prelude = R"js(const log = {};
const messageOf = promise => promise.then(() => "no error", error => error.message);
const storeOf = async name => (await browser.contextualIdentities.query({ name }))[0].cookieStoreId;
const loaded = async id => {
    for (;;) {
        const tab = await browser.tabs.get(id);
        if (tab.status === "complete" && tab.title === "ready")
            return tab;
        await new Promise(resolve => setTimeout(resolve, 20));
    }
};
const open = async (path, cookieStoreId, properties = {}) =>
    loaded((await browser.tabs.create({ url: server + path, cookieStoreId, ...properties })).id);
const report = () => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log)));
const start = run => run().catch(error => (log.error = error.message)).then(report);
)js"sv;

// An extension that acts on tabs of two containers, "Work" and "Personal", whose pages have a cookie that names their
// container, and what the extension told of it.
struct NamingExtension {
    explicit NamingExtension(ExtensionTabsApplication& app, StringView background, Function<Test::PageResponse(StringView path)> respond = {})
        : server([this, respond = move(respond)](StringView path) -> Test::PageResponse {
            if (auto report = reported_log(path); report.has_value()) {
                log = report.release_value();
                return {};
            }
            if (respond) {
                if (auto response = respond(path); !response.body.is_empty())
                    return response;
            }
            return { .body = page_colored_by_its_cookie };
        })
    {
        app.on_tab_opened = [this](auto& tab) { tabs.append(&tab); };
        auto url = server.url("127.0.0.1"sv, "/"sv);
        auto set_cookie = [&](WebView::SessionKey const& key, StringView value) {
            auto cookie = HTTP::Cookie::parse_cookie(url, value).release_value();
            MUST(WebView::Application::session_for(key))->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
        };
        set_cookie(personal(), "owner=personal"sv);
        set_cookie(work(), "owner=work"sv);
        set_cookie(WebView::DefaultSession {}, "owner=default"sv);
        write_file(directory.path().append("content.js"sv), naming_extension_content_script);
        write_file(directory.path().append("override.html"sv), "<!DOCTYPE html><title>ready</title><script src=\"override.js\"></script>"sv);
        write_file(directory.path().append("override.js"sv), "addEventListener(\"contextmenu\", () => browser.menus.overrideContext({ context: \"tab\", tabId: Number(location.search.slice(1)) }));"sv);
        load_reporting_extension(app, directory, server, naming_extension_manifest, ByteString::formatted("{}{}", naming_extension_prelude, background));
    }

    static WebView::SessionKey personal() { return WebView::Application::containers()[0].id; }
    static WebView::SessionKey work() { return WebView::Application::containers()[1].id; }

    void wait_for_log()
    {
        Core::EventLoop::current().spin_until([&] { return log.has_value(); });
        expect_logged(*log, "error"sv, "(none)"sv);
    }

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    Optional<JsonObject> log;
    Vector<WebView::HeadlessWebView*> tabs;
    Test::PageServer server;
};

// A message, a port and a script that name a document reach that one alone, and only in the tab that they name.
TEST_CASE(v22_v25_extension_reaches_a_document_of_a_container_by_its_id_alone)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    // NB: The tab is there before the extension, which asks for its ID.
    Test::PageServer private_server { [](StringView) -> Test::PageResponse { return { .body = page_colored_by_its_cookie }; } };
    auto private_tab = open_tab(load_test_theme(), WebView::PrivateSession {}, private_server.url("127.0.0.1"sv, "/"sv));
    auto private_ids = ByteString::formatted("{} {}", private_tab->view_id(), Web::WebExtensions::document_id_for_api(private_tab->traversable().active_document().id()));
    NamingExtension extension {
        *app, R"js(const documentOf = async tabId => (await browser.webNavigation.getFrame({ tabId, frameId: 0 })).documentId;
const answerOfPort = (tabId, documentId) => new Promise(resolve => {
    const port = browser.tabs.connect(tabId, { documentId });
    port.onMessage.addListener(resolve);
    port.onDisconnect.addListener(() => resolve("disconnected"));
});
const inject = (tabId, documentId) => browser.scripting.executeScript({ target: { tabId, documentIds: [documentId] }, func: () => document.cookie });
start(async () => {
    const work = (await open("work", await storeOf("Work"))).id;
    const personal = (await open("personal", await storeOf("Personal"))).id;
    const workDocument = await documentOf(work);
    const personalDocument = await documentOf(personal);

    log.message = await browser.tabs.sendMessage(work, "who", { documentId: workDocument });
    log.otherMessage = await browser.tabs.sendMessage(personal, "who", { documentId: personalDocument });
    log.crossedMessage = await messageOf(browser.tabs.sendMessage(work, "who", { documentId: personalDocument }));
    log.port = await answerOfPort(work, workDocument);
    log.crossedPort = await answerOfPort(work, personalDocument);
    log.script = (await inject(work, workDocument))[0].result;
    log.crossedScript = await messageOf(inject(work, personalDocument)) === "Invalid documentId: " + personalDocument ? "refused" : "not refused";
    log.frameStore = (await browser.tabs.get((await browser.webNavigation.getFrame({ documentId: personalDocument })).tabId)).cookieStoreId;

    const [privateTab, privateDocument] = (await (await fetch(server + "private-ids")).text()).split(" ");
    log.privateFrame = String(await browser.webNavigation.getFrame({ documentId: privateDocument }));
    log.privateMessage = await messageOf(browser.tabs.sendMessage(Number(privateTab), "who", { documentId: privateDocument }));
    log.privateScript = await messageOf(inject(work, privateDocument)) === "Invalid documentId: " + privateDocument ? "refused" : "not refused";
});
)js"sv,
        [&](StringView path) -> Test::PageResponse {
            if (path == "/private-ids"sv)
                return { .content_type = "text/plain"sv, .body = private_ids };
            return {};
        }
    };
    extension.wait_for_log();

    auto expect = [&](StringView key, StringView expected) { expect_logged(*extension.log, key, expected); };
    for (auto key : { "message"sv, "port"sv, "script"sv })
        expect(key, "owner=work"sv);
    expect("otherMessage"sv, "owner=personal"sv);
    expect("crossedMessage"sv, WebView::Extension::no_message_receiver_error);
    expect("crossedPort"sv, "disconnected"sv);
    expect("crossedScript"sv, "refused"sv);
    expect("frameStore"sv, WebView::ExtensionCookieStores::id_of(NamingExtension::personal()));
    expect("privateFrame"sv, "null"sv);
    expect("privateMessage"sv, ByteString::formatted("Invalid tab ID: {}", private_tab->view_id()));
    expect("privateScript"sv, "refused"sv);
}

// The store that an extension names comes before that of the opener, and a tab that is there already stays in its session
// when it gets an opener.
TEST_CASE(v6_v22_opener_changes_no_container_that_the_extension_named)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    Vector<ByteString> cookies;
    NamingExtension* self = nullptr;
    NamingExtension extension {
        *app, R"js(start(async () => {
    const work = await storeOf("Work");
    const personal = await storeOf("Personal");
    const opener = await open("opener", work);
    const child = await open("child", personal, { openerTabId: opener.id });
    log.child = child.cookieStoreId === personal && child.openerTabId === opener.id ? "personal" : JSON.stringify(child);
    const other = await open("other", "firefox-default");

    await fetch(server + "together");
    await browser.tabs.update(other.id, { openerTabId: opener.id, url: server + "updated" });
    await new Promise(resolve => setTimeout(resolve, 0));
    const updated = await loaded(other.id);
    log.updated = updated.openerTabId === opener.id ? updated.cookieStoreId : JSON.stringify(updated);
    // The child lost its opener as the UI moved it to the window that it reported.
    const opened = await browser.tabs.query({ openerTabId: opener.id });
    log.opened = opened.length === 1 && opened[0].id === other.id ? opened[0].cookieStoreId : JSON.stringify(opened);
    log.openedInWork = String((await browser.tabs.query({ openerTabId: opener.id, cookieStoreId: work })).length);
});
)js"sv,
        [&](StringView path) -> Test::PageResponse {
            // A tab can only get an opener of its own window, so the UI reports all of the tabs in one.
            if (path == "/together"sv) {
                Vector<Optional<u64>> view_ids;
                for (auto const* tab : self->tabs)
                    view_ids.append(tab->view_id());
                VERIFY(WebView::ExtensionTabs::window_did_report({ .window_key = 42, .bounds = {}, .view_ids = move(view_ids), .current_index = 0, .moved_view_id = {} }));
                return { .body = "together"sv };
            }
            return {};
        }
    };
    self = &extension;
    extension.server.on_request = [&](StringView request) {
        auto path = request.split_view(' ')[1];
        for (auto line : request.split_view("\r\n"sv)) {
            if (path.is_one_of("/child"sv, "/updated"sv) && line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies.append(ByteString::formatted("{} {}", path, line.substring_view("Cookie: "sv.length())));
        }
    };
    extension.wait_for_log();

    expect_logged(*extension.log, "child"sv, "personal"sv);
    expect_logged(*extension.log, "updated"sv, "firefox-default"sv);
    expect_logged(*extension.log, "opened"sv, "firefox-default"sv);
    expect_logged(*extension.log, "openedInWork"sv, "0"sv);
    EXPECT_EQ(cookies, (Vector<ByteString> { "/child owner=personal"sv, "/updated owner=default"sv }));
    VERIFY(extension.tabs.size() == 3);
    EXPECT(extension.tabs[0]->session_key() == NamingExtension::work());
    EXPECT(extension.tabs[1]->session_key() == NamingExtension::personal());
    EXPECT(extension.tabs[2]->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
}

// A tab that an extension opens from an opener is in the session of that one, as one that a page opens is.
TEST_CASE(v6_v24_tab_that_an_extension_opens_inherits_the_container_of_its_opener)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    Vector<ByteString> cookies;
    NamingExtension extension {
        *app, R"js(start(async () => {
    const work = await storeOf("Work");
    const names = { [work]: "work", "firefox-default": "default" };
    const nameOf = tab => names[tab.cookieStoreId] ?? tab.cookieStoreId;
    const opener = await open("opener", work);
    const openerTabId = opener.id;
    const child = await browser.tabs.create({ url: server + "child", openerTabId });
    log.child = nameOf(await loaded(child.id));
    log.opener = String(child.openerTabId === openerTabId);
    const discarded = await browser.tabs.create({ url: server + "discarded", openerTabId, active: false, discarded: true });
    log.discarded = discarded.discarded && nameOf(discarded);
    await browser.tabs.update(discarded.id, { active: true });
    log.activated = nameOf(await loaded(discarded.id));
    log.withoutURL = nameOf(await browser.tabs.create({ openerTabId }));
    log.named = nameOf(await open("named", "firefox-default", { openerTabId }));
    log.withoutOpener = nameOf(await loaded((await browser.tabs.create({ url: server + "alone" })).id));
    const defaultOpener = await open("default-opener", "firefox-default");
    log.defaultChild = nameOf(await loaded((await browser.tabs.create({ url: server + "default-child", openerTabId: defaultOpener.id })).id));
});
)js"sv
    };
    extension.server.on_request = [&](StringView request) {
        auto path = request.split_view(' ')[1];
        for (auto line : request.split_view("\r\n"sv)) {
            if (path.is_one_of("/child"sv, "/discarded"sv, "/named"sv, "/alone"sv, "/default-child"sv) && line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies.append(ByteString::formatted("{} {}", path, line.substring_view("Cookie: "sv.length())));
        }
    };
    extension.wait_for_log();

    expect_logged(*extension.log, "opener"sv, "true"sv);
    for (auto key : { "child"sv, "discarded"sv, "activated"sv, "withoutURL"sv })
        expect_logged(*extension.log, key, "work"sv);
    for (auto key : { "named"sv, "withoutOpener"sv, "defaultChild"sv })
        expect_logged(*extension.log, key, "default"sv);
    EXPECT_EQ(cookies, (Vector<ByteString> { "/child owner=work"sv, "/discarded owner=work"sv, "/named owner=default"sv, "/alone owner=default"sv, "/default-child owner=default"sv }));
}

// The opener is no explicit choice of a session, so the rules of the user come first.
TEST_CASE(v24_assignments_and_isolate_mode_come_before_the_opener_that_an_extension_names)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    NamingExtension extension {
        *app, R"js(start(async () => {
    const opener = await open("opener", await storeOf("Work"));
    await fetch(server + "add-rules");
    await browser.tabs.create({ url: server.replace("127.0.0.1", "localhost") + "assigned", openerTabId: opener.id });
    await browser.tabs.create({ url: server + "unassigned", openerTabId: opener.id });
});
)js"sv,
        [&](StringView path) -> Test::PageResponse {
            if (path != "/add-rules"sv)
                return {};
            auto work = WebView::Application::containers()[1];
            work.is_isolated = true;
            MUST(WebView::Application::update_container(work));
            MUST(WebView::Application::set_assignment(*WebView::host_key_for_url(extension.server.url("localhost"sv, "/"sv)), WebView::Application::containers()[0].id, true));
            return { .body = "added"sv };
        }
    };
    Vector<ByteString> reopenings;
    app->on_tab_opened = [&](auto& tab) {
        extension.tabs.append(&tab);
        tab.on_reopen_in_container = [&](auto const& url, auto const& target, auto) {
            reopenings.append(ByteString::formatted("{} {}", url.serialize_path(), WebView::ExtensionCookieStores::id_of(target)));
        };
    };
    extension.wait_for_log();
    Core::EventLoop::current().spin_until([&] { return reopenings.size() == 2; });

    EXPECT(reopenings.contains_slow(ByteString::formatted("/assigned {}", WebView::ExtensionCookieStores::id_of(NamingExtension::personal()))));
    EXPECT(reopenings.contains_slow("/unassigned firefox-default"sv));
    VERIFY(extension.tabs.size() == 3);
    for (auto const* tab : extension.tabs)
        EXPECT(tab->session_key() == NamingExtension::work());
}

// The browser looks up names in the default session, which would go around the proxy.
TEST_CASE(v31_extension_page_resolves_no_names_in_a_container_with_a_proxy)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    write_file(directory.path().append("manifest.json"sv), R"json({
        "manifest_version": 2,
        "name": "Resolves names",
        "version": "1.0",
        "permissions": ["dns"],
        "options_ui": { "page": "page.html" }
    })json"sv);
    write_file(directory.path().append("page.html"sv), "<!DOCTYPE html><title>ready</title>"sv);
    auto extension = TRY_OR_FAIL(app->load_extension_with_new_id_for_testing(directory.path().string()));
    auto page_url = extension->options_url().value();

    auto containers = WebView::Application::containers();
    auto proxied = open_tab(load_test_theme(), containers[0].id, page_url);
    auto unproxied = open_tab(load_test_theme(), containers[1].id, page_url);
    auto without_container = open_tab(load_test_theme(), WebView::DefaultSession {}, page_url);
    // NB: No server is needed for a name that ends in .localhost.
    auto result_of_resolving = [](WebView::HeadlessWebView& tab, StringView host) {
        tab.run_javascript(MUST(String::formatted("document.title = 'waits'; browser.dns.resolve('{}').then(() => 'resolved', error => error.message).then(result => {{ document.title = result; }});", host)));
        wait_for_title(tab, [](auto const& title) { return title != "waits"sv && title != "ready"sv; });
        auto result = tab.title().to_byte_string();
        tab.run_javascript("document.title = 'ready';"_string);
        wait_for_title(tab, [](auto const& title) { return title == "ready"sv; });
        return result;
    };
    EXPECT_EQ(result_of_resolving(*proxied, "name.localhost"sv), "resolved"sv);

    auto container = containers[0];
    container.proxy = HTTP::Proxy::parse("http://127.0.0.1:1"sv);
    TRY_OR_FAIL(WebView::Application::update_container(container));
    for (auto host : { "name.localhost"sv, "127.0.0.1"sv })
        EXPECT_EQ(result_of_resolving(*proxied, host), "dns is not available in a container with a proxy"sv);
    EXPECT_EQ(result_of_resolving(*unproxied, "name.localhost"sv), "resolved"sv);
    EXPECT_EQ(result_of_resolving(*without_container, "name.localhost"sv), "resolved"sv);

    container.proxy = {};
    TRY_OR_FAIL(WebView::Application::update_container(container));
    EXPECT_EQ(result_of_resolving(*proxied, "name.localhost"sv), "resolved"sv);
}

// Two containers show the same URL, and a capture of either tab has the page of that one.
TEST_CASE(v22_capture_shows_the_tab_of_the_container_that_the_extension_named)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    // NB: The tab is there before the extension, which asks for its ID.
    Test::PageServer private_server { [](StringView) -> Test::PageResponse { return { .body = page_colored_by_its_cookie }; } };
    auto private_tab = open_tab(load_test_theme(), WebView::PrivateSession {}, private_server.url("127.0.0.1"sv, "/"sv));
    auto private_id = ByteString::number(private_tab->view_id());
    NamingExtension extension {
        *app, R"js(const colorOf = async tab => {
    const image = new Image();
    image.src = await browser.tabs.captureTab(tab.id);
    await image.decode();
    const context = document.createElement("canvas").getContext("2d");
    context.drawImage(image, 0, 0);
    return context.getImageData(12, 12, 1, 1).data.join();
};
start(async () => {
    const work = await open("same", await storeOf("Work"));
    const personal = await open("same", await storeOf("Personal"));
    log.work = await colorOf(work);
    log.personal = await colorOf(personal);
    log.private = await messageOf(browser.tabs.captureTab(Number(await (await fetch(server + "private-id")).text())));
});
)js"sv,
        [&](StringView path) -> Test::PageResponse {
            if (path == "/private-id"sv)
                return { .content_type = "text/plain"sv, .body = private_id };
            return {};
        }
    };
    extension.wait_for_log();

    expect_logged(*extension.log, "work"sv, "255,0,0,255"sv);
    expect_logged(*extension.log, "personal"sv, "0,0,255,255"sv);
    expect_logged(*extension.log, "private"sv, ByteString::formatted("Invalid tab ID: {}", private_id));
}

// The menu of a tab, of a bookmark, and the one that a page of the extension opens for another tab: what the extension
// hears of each names the tab with the store of its own container, and none is for a private tab.
TEST_CASE(v22_v25_menus_of_an_extension_name_the_container_of_their_tab)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    // NB: The tab is there before the extension, which asks for its ID.
    Test::PageServer private_server { [](StringView) -> Test::PageResponse { return { .body = page_colored_by_its_cookie }; } };
    auto private_tab = open_tab(load_test_theme(), WebView::PrivateSession {}, private_server.url("127.0.0.1"sv, "/"sv));
    auto private_id = ByteString::number(private_tab->view_id());
    NamingExtension extension { *app, R"js(browser.menus.create({ id: "item", title: "Item", contexts: ["tab", "bookmark"] });
const heard = event => (info, tab) => {
    log[event] = (tab ? tab.cookieStoreId + " " + tab.id : "no tab") + (info.bookmarkId ? " " + info.bookmarkId : "");
    if (event === "clicked")
        report();
};
browser.menus.onShown.addListener(heard("shown"));
browser.menus.onClicked.addListener(heard("clicked"));
start(async () => {
    const work = await open("work", await storeOf("Work"));
    await open("personal", await storeOf("Personal"));
    const overridePage = "override.html?" + work.id;
    await loaded((await browser.tabs.create({ url: browser.runtime.getURL(overridePage) })).id);
    await loaded((await browser.tabs.create({ url: browser.runtime.getURL(overridePage), cookieStoreId: await storeOf("Personal") })).id);
    const privateTab = await (await fetch(server + "private-id")).text();
    await loaded((await browser.tabs.create({ url: browser.runtime.getURL("override.html?" + privateTab) })).id);
});
)js"sv,
        [&](StringView path) -> Test::PageResponse {
            if (path == "/private-id"sv)
                return { .content_type = "text/plain"sv, .body = private_id };
            return {};
        } };
    extension.wait_for_log();
    VERIFY(extension.tabs.size() == 5);
    auto& work = *extension.tabs[0];
    auto& personal = *extension.tabs[1];

    auto named = [](WebView::HeadlessWebView const& tab) { return ByteString::formatted("{} {}", WebView::ExtensionCookieStores::id_of(tab.session_key()), tab.view_id()); };
    auto expect_click = [&](WebView::HeadlessWebView& view, Vector<WebView::ExtensionMenu> const& menus, StringView expected) {
        VERIFY(menus.size() == 1);
        VERIFY(menus[0].items.size() == 1);
        extension.log.clear();
        WebView::ExtensionMenus::click(view, menus[0].items[0].id, 0);
        extension.wait_for_log();
        expect_logged(*extension.log, "shown"sv, expected);
        expect_logged(*extension.log, "clicked"sv, expected);
    };
    expect_click(work, WebView::ExtensionMenus::tab_menu_for(work, 1), named(work));
    expect_click(personal, WebView::ExtensionMenus::tab_menu_for(personal, 2), named(personal));
    expect_click(work, WebView::ExtensionMenus::bookmark_menu_for(work, 3, "toolbar_____"sv), "no tab toolbar_____"sv);

    auto menus_of_page = [](WebView::HeadlessWebView& view) {
        Optional<Vector<WebView::ExtensionMenu>> menus;
        view.on_request_context_menu = [&](auto const& request) { menus = request.extension_menus; };
        for (auto type : { Web::MouseEvent::Type::MouseDown, Web::MouseEvent::Type::MouseUp }) {
            view.enqueue_input_event(Web::MouseEvent {
                .type = type,
                .position = { 50, 50 },
                .screen_position = { 50, 50 },
                .button = Web::UIEvents::MouseButton::Secondary,
                .buttons = type == Web::MouseEvent::Type::MouseDown ? Web::UIEvents::MouseButton::Secondary : Web::UIEvents::MouseButton::None,
                .click_count = 1,
                .browser_data = nullptr,
            });
        }
        Core::EventLoop::current().spin_until([&] { return menus.has_value(); });
        view.on_request_context_menu = nullptr;
        return menus.release_value();
    };
    // The page of the extension is in the default session, then in the other container.
    expect_click(*extension.tabs[2], menus_of_page(*extension.tabs[2]), named(work));
    expect_click(*extension.tabs[3], menus_of_page(*extension.tabs[3]), named(work));
    EXPECT(menus_of_page(*extension.tabs[4]).is_empty());
}

TEST_CASE(v35_extension_reads_and_changes_site_associations)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto personal = WebView::Application::containers()[0].id;
    auto work = WebView::Application::containers()[1].id;
    // NB: An association cannot say either of these, so the extension must neither see nor remove them.
    TRY_OR_FAIL(WebView::Application::set_assignment("path.example"sv, work, true, "/team"_string));
    TRY_OR_FAIL(WebView::Application::set_assignment("port.example:8080"sv, work, true));

    Optional<JsonObject> log;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value())
            log = report.release_value();
        return {};
    } };
    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    load_reporting_extension(*app, directory, server, associating_extension_manifest, associating_extension_background);
    Core::EventLoop::current().spin_until([&] { return log.has_value(); });

    auto expect = [&](StringView key, StringView expected) { expect_logged(*log, key, expected); };
    expect("error"sv, "(none)"sv);
    expect("rulesThatAreNoAssociations"sv, ""sv);
    expect("getNone"sv, "null"sv);
    expect("set"sv, "no error"sv);
    expect("getExact"sv, "example.com Work false"sv);
    expect("getSubdomainOfExact"sv, "null"sv);
    expect("getSubdomain"sv, "example.com Work true"sv);
    expect("getMoreExact"sv, "shop.example.com Banking false"sv);
    expect("getParent"sv, "example.com Work true"sv);
    expect("queryAll"sv, "example.com Work true,shop.example.com Banking false"sv);
    expect("queryStore"sv, "shop.example.com Banking false"sv);
    expect("querySite"sv, "example.com Work true"sv);
    expect("querySiteIsExact"sv, ""sv);
    expect("queryBoth"sv, ""sv);
    for (auto key : { "remove"sv, "removeMissing"sv, "removePathRule"sv })
        expect(key, "no error"sv);
    EXPECT_EQ(log->get_array("invalidSites"sv)->serialized(), R"(["Invalid site: ","Invalid site: x:8080","Invalid site: *.x","Invalid site: x/path","Invalid site: u@x","Invalid site: [::1]"])"sv);
    expect("address"sv, "Site cannot include subdomains: 127.0.0.1"sv);
    expect("publicSuffix"sv, "Site cannot include subdomains: Co.uk"sv);
    expect("unknownStore"sv, "Invalid contextual identity: firefox-container-1"sv);
    expect("defaultStore"sv, "Invalid contextual identity: firefox-default"sv);
    expect("queryUnknownStore"sv, "Invalid contextual identity: firefox-container-1"sv);
    expect("unknownProperty"sv, "Unexpected property \"neverAsk\""sv);
    expect("notBoolean"sv, "includeSubdomains is not a boolean"sv);
    expect("noStore"sv, "The details have no cookieStoreId"sv);
    expect("noSite"sv, "The details have no site"sv);
    expect("downloadWithoutCookiesPermission"sv, "No permission for cookieStoreId: Work"sv);
    expect("final"sv, "example.com Work true"sv);

    // A load of the site opens in the container, without asking, as do the rules that the extension did not see.
    for (auto url : { "https://example.com/"sv, "http://a.example.com/"sv, "https://shop.example.com/"sv, "https://path.example/team"sv, "http://port.example:8080/"sv }) {
        auto assignment = WebView::Application::assignment_for(*URL::Parser::basic_parse(url));
        EXPECT(assignment.has_value() && assignment->container == work && assignment->never_ask);
    }
    EXPECT(!WebView::Application::assignment_for(*URL::Parser::basic_parse("https://x.example/"sv)).has_value());

    // The extension hears of what the user changes as well, once for each host, but not of what an association leaves out.
    TRY_OR_FAIL(WebView::Application::set_assignment("example.com"sv, personal, false));
    TRY_OR_FAIL(WebView::Application::set_assignment("example.com"sv, personal, true));
    TRY_OR_FAIL(WebView::Application::set_assignment("example.com"sv, personal, true, "/team"_string));
    TRY_OR_FAIL(WebView::Application::set_assignment("example.com:8080"sv, personal, true));
    TRY_OR_FAIL(WebView::Application::set_assignment("user.example"sv, personal, false));
    for (auto const& id : { personal, work }) {
        auto removal = app->remove_container(id);
        Core::EventLoop::current().spin_until([&] { return removal->is_resolved() || removal->is_rejected(); });
        EXPECT(removal->is_resolved());
    }
    auto events = [&] { return log->get_array("events"sv)->serialized(); };
    Core::EventLoop::current().spin_until([&] { return events().contains("removed Work"sv); });
    EXPECT_EQ(events(), R"(["example.com Work false","example.com Work true","shop.example.com Banking false","shop.example.com",)"
                        R"("example.com Personal false","user.example Personal false",)"
                        R"("example.com Work true","user.example","removed Personal","example.com","removed Work"])"sv);

    // Another browser makes a container with a site, which the next change here finds. The extension must know the
    // container before it hears of the site.
    auto other_browser = WebView::ContainerRegistry::load(app->profile().paths().config);
    auto container = TRY_OR_FAIL(other_browser.create_container("Elsewhere"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Pet, false));
    TRY_OR_FAIL(other_browser.set_assignment("elsewhere.example"sv, container.id, true));
    TRY_OR_FAIL(WebView::Application::remove_site_association("missing.example"sv));
    Core::EventLoop::current().spin_until([&] { return events().contains("elsewhere.example"sv); });
    EXPECT(events().contains("\"elsewhere.example Elsewhere false\""sv));
}

TEST_CASE(v35_read_only_containers_refuse_site_associations)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto containers_file = LexicalPath { app->profile().paths().config }.append("Containers.json"sv);
    VERIFY(FileSystem::exists(containers_file.string()));
    write_file(containers_file, "not json"sv);

    Optional<JsonObject> log;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value())
            log = report.release_value();
        return {};
    } };
    // NB: The first change finds that the file is broken, and the second that the containers are read-only since.
    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    load_reporting_extension(*app, directory, server, associating_extension_manifest, R"js(const log = {};
const messageOf = promise => promise.then(() => "no error", error => error.message);
const run = async () => {
    const { query, setSiteAssociation, removeSiteAssociation } = browser.contextualIdentities;
    const set = async () => setSiteAssociation({ site: "example.com", cookieStoreId: (await query({}))[0].cookieStoreId });
    log.broken = (await messageOf(set())) !== "no error";
    log.set = await messageOf(set());
    log.remove = await messageOf(removeSiteAssociation({ site: "example.com" }));
};
run().catch(error => (log.error = error.message)).then(() => fetch(server + "report?" + encodeURIComponent(JSON.stringify(log))));
)js"sv);
    Core::EventLoop::current().spin_until([&] { return log.has_value(); });
    expect_logged(*log, "error"sv, "(none)"sv);
    EXPECT(log->get_bool("broken"sv).value_or(false));
    for (auto key : { "set"sv, "remove"sv })
        expect_logged(*log, key, "Containers are read-only until the containers file is fixed"sv);
}

TEST_CASE(v21_extension_downloads_with_the_cookies_of_the_store_it_names)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto downloads = LexicalPath { environment.directory() }.append("downloads"sv);
    MUST(Core::Directory::create(downloads, Core::Directory::CreateDirectories::Yes));
    MUST(Core::Environment::set("XDG_DOWNLOAD_DIR"sv, downloads.string(), Core::Environment::Overwrite::Yes));
    auto app = TRY_OR_FAIL(environment.create_application<DownloadsApplication>());
    auto work = WebView::Application::containers()[1].id;
    size_t downloads_of_container = 0;
    // The cookies of each download that the server saw, as "<path> <cookies>".
    Vector<ByteString> requests;
    // NB: The download after that of /saved is the one of gone.txt.
    app->on_path_chosen = [&, is_removed = false]() mutable {
        if (is_removed || requests.is_empty() || !requests.last().starts_with("/saved"sv))
            return;
        is_removed = true;
        for (auto const& download : app->file_downloader().downloads_of_session(WebView::IsPrivate::No))
            downloads_of_container += download.session_key == WebView::SessionKey { work };
        (void)app->remove_container(work);
    };

    Optional<JsonObject> log;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value())
            log = report.release_value();
        return { .content_type = "text/plain"sv, .body = "body"sv };
    } };
    server.on_request = [&](StringView request) {
        auto lines = request.split_view("\r\n"sv);
        auto path = lines[0].split_view(' ')[1];
        if (path.starts_with("/report"sv))
            return;
        ByteString cookies;
        for (auto line : lines) {
            if (line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies = line.substring_view("Cookie: "sv.length());
        }
        requests.append(ByteString::formatted("{} {}", path, cookies));
    };
    auto url = server.url("127.0.0.1"sv, "/"sv);
    auto set_cookie = [&](WebView::SessionKey const& key, StringView cookie_string) {
        auto cookie = HTTP::Cookie::parse_cookie(url, cookie_string).release_value();
        MUST(WebView::Application::session_for(key))->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    };
    set_cookie(work, "owner=work"sv);
    set_cookie(WebView::DefaultSession {}, "owner=default"sv);

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    load_reporting_extension(*app, directory, server, downloading_extension_manifest, downloading_extension_background);
    Core::EventLoop::current().spin_until([&] { return log.has_value(); });

    auto expect = [&](StringView key, StringView expected) { expect_logged(*log, key, expected); };
    expect("error"sv, "(none)"sv);
    for (auto key : { "contained"sv, "blob"sv, "saveAs"sv })
        expect(key, "complete container"sv);
    for (auto key : { "default"sv, "namedDefault"sv, "saveAsAfterGone"sv })
        expect(key, "complete firefox-default"sv);
    EXPECT_EQ(requests, (Vector<ByteString> { "/contained owner=work"sv, "/default owner=default"sv, "/named owner=default"sv, "/saved owner=work"sv }));
    EXPECT_EQ(log->get_array("created"sv)->serialized(), R"(["container","firefox-default","firefox-default","container","container","firefox-default"])"sv);
    EXPECT_EQ(log->get_integer<int>("inStore"sv), 2);
    // NB: The blob counts too, although no request of the container fetches it.
    EXPECT_EQ(downloads_of_container, 3u);
    expect("inDefault"sv, "/default,/named"sv);
    for (auto key : { "unknown"sv, "unknownSaveAs"sv, "unknownSaveAsAgain"sv })
        expect(key, "No cookie store exists with ID firefox-container-1"sv);
    expect("private"sv, "Illegal to set private cookieStoreId in a non-private window"sv);

    // The container was gone once the path was chosen, and the downloads that it had keep its store.
    EXPECT(log->get_bool("removed"sv).value_or(false));
    expect("gone"sv, ByteString::formatted("No cookie store exists with ID {}", WebView::ExtensionCookieStores::id_of(work)));
    EXPECT_EQ(log->get_integer<int>("inRemovedStore"sv), 3);

    EXPECT(!FileSystem::exists(downloads.append("gone.txt"sv).string()));
    log->get_array("filenames"sv)->for_each([&](JsonValue const& filename) {
        EXPECT(filename.as_string().starts_with_bytes(downloads.string()));
        EXPECT(FileSystem::exists(filename.as_string()));
    });
}

// Loads an extension, whose scripts start with the URL of the server, and lets it run in private windows if the user
// would, which loads it again. Its background page is ready then.
static NonnullRefPtr<WebView::Extension> load_extension_for_private_windows(WebView::Application& app, Test::TemporaryDirectory const& directory, bool allowed)
{
    auto loaded = app.load_extension_with_new_id_for_testing(directory.path().string());
    if (loaded.is_error())
        FAIL(ByteString::formatted("Unable to load the extension: {}", loaded.error()));
    auto extension = loaded.release_value();
    if (allowed) {
        auto id = extension->id();
        if (auto result = app.set_extension_private_browsing_allowed(id, true); result.is_error())
            FAIL(ByteString::formatted("Unable to allow the extension in private windows: {}", result.error()));
        extension = *WebView::Application::extension_registry().find_by_id(id);
    }
    EXPECT_EQ(extension->may_run_in(WebView::IsPrivate::Yes), allowed);
    Core::EventLoop::current().spin_until([&] {
        auto* background_page = extension->background_page();
        return background_page && background_page->has_finished_loading();
    });
    return extension;
}

constexpr auto watching_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Watches every session it may",
    "version": "1.0",
    "permissions": ["cookies", "downloads", "tabs", "webRequest", "<all_urls>"],
    "background": { "scripts": ["background.js"] },
    "content_scripts": [{ "matches": ["<all_urls>"], "js": ["content.js"], "run_at": "document_start" }]
})json"sv;

// NB: Each thing seen is told as "<store ID> <marker>", where the marker is that of the page that it is about.
constexpr auto watching_extension_background = R"js(const seen = { requests: [], changed: [], updated: [], messages: [], created: [], mislabelled: [] };
const entry = (storeId, url, incognito) => {
    if (incognito !== (storeId === "firefox-private"))
        seen.mislabelled.push(`${storeId} ${incognito} ${url}`);
    return `${storeId} ${new URL(url).searchParams.get("marker")}`;
};
const isWatched = url => url && new URL(url).pathname === "/v22";
const stores = new Set(["firefox-default", "firefox-private"]);
browser.webRequest.onBeforeRequest.addListener(({ url, cookieStoreId, incognito }) => {
    if (!isWatched(url))
        return;
    stores.add(cookieStoreId);
    seen.requests.push(entry(cookieStoreId, url, incognito));
}, { urls: ["<all_urls>"] });
browser.cookies.onChanged.addListener(({ cookie, removed }) => {
    if (cookie.name === "v22" && !removed)
        seen.changed.push(`${cookie.storeId} ${cookie.value}`);
});
browser.tabs.onUpdated.addListener((id, change, tab) => {
    if (isWatched(tab.url))
        seen.updated.push(entry(tab.cookieStoreId, tab.url, tab.incognito));
});
browser.downloads.onCreated.addListener(item => seen.created.push(entry(item.cookieStoreId, item.url, item.incognito)));
const messageOf = promise => promise.then(() => "no error", error => error.message);
browser.runtime.onMessage.addListener((message, { tab, url }) => {
    seen.messages.push(entry(tab.cookieStoreId, url, tab.incognito));
    // The tab of the default session loads last, so every store that the extension sees is known by now.
    if (new URL(url).searchParams.get("marker") === "default")
        run(url);
});
const run = async url => {
    const markers = Object.fromEntries(seen.requests.map(request => request.split(" ")));
    for (const [cookieStoreId, marker] of Object.entries({ ...markers, "firefox-private": "private" })) {
        const incognito = cookieStoreId === "firefox-private";
        const download = browser.downloads.download({ url: `${new URL(url).origin}/v22?marker=${marker}`, filename: `${marker}.txt`, cookieStoreId, incognito });
        const error = await messageOf(download);
        if (incognito)
            seen.privateDownload = error;
    }
    setInterval(report, 50);
};
const report = async () => {
    const all = [];
    for (const storeId of stores) {
        const cookies = browser.cookies.getAll({ name: "v22", storeId });
        if (storeId === "firefox-private")
            seen.privateStore = await messageOf(cookies);
        all.push(...(await cookies.catch(() => [])).map(cookie => `${cookie.storeId} ${cookie.value}`));
    }
    const tabs = (await browser.tabs.query({})).filter(({ url }) => isWatched(url)).map(tab => entry(tab.cookieStoreId, tab.url, tab.incognito));
    const downloads = (await browser.downloads.search({})).map(item => entry(item.cookieStoreId, item.url, item.incognito));
    const jars = (await browser.cookies.getAllCookieStores()).map(({ id, incognito }) => `${id} ${incognito}`);
    const allowed = await browser.extension.isAllowedIncognitoAccess();
    fetch(server + "report?" + encodeURIComponent(JSON.stringify({ ...seen, all, tabs, downloads, jars, allowed })));
};
)js"sv;

// V22: Opens a tab in the private session, in two containers and in the default session, and checks on each channel that
// the extension sees each of them, the private one only if it is allowed there, and labelled with its own store.
static void expect_extension_to_see_each_session_by_its_store(bool allowed)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto downloads = LexicalPath { environment.directory() }.append("downloads"sv);
    MUST(Core::Directory::create(downloads, Core::Directory::CreateDirectories::Yes));
    MUST(Core::Environment::set("XDG_DOWNLOAD_DIR"sv, downloads.string(), Core::Environment::Overwrite::Yes));
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();

    Optional<JsonObject> seen;
    ByteString set_cookie;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value()) {
            seen = report.release_value();
            return {};
        }
        set_cookie = ByteString::formatted("Set-Cookie: v22={}\r\n", path.substring_view("/v22?marker="sv.length()));
        return { .headers = set_cookie, .body = observed_page };
    } };

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    write_file(directory.path().append("manifest.json"sv), watching_extension_manifest);
    write_file(directory.path().append("background.js"sv), ByteString::formatted("const server = \"{}\";\n{}", server.url("127.0.0.1"sv, "/"sv), watching_extension_background));
    write_file(directory.path().append("content.js"sv), "browser.runtime.sendMessage(\"loaded\");"sv);
    auto extension = load_extension_for_private_windows(*app, directory, allowed);

    // The tab of the default session loads last, so that what the extension would see of the others reaches it first.
    struct Visit {
        StringView marker;
        WebView::SessionKey key;
        bool is_seen { true };
    };
    Array visits {
        Visit { "private"sv, WebView::PrivateSession {}, allowed },
        Visit { "work"sv, WebView::Application::containers()[1].id },
        Visit { "personal"sv, WebView::Application::containers()[0].id },
        Visit { "default"sv, WebView::DefaultSession {} },
    };
    Vector<HeadlessTab> tabs;
    for (auto const& visit : visits)
        tabs.append(open_tab(theme, visit.key, server.url("127.0.0.1"sv, ByteString::formatted("/v22?marker={}", visit.marker))));

    auto entry_of = [](Visit const& visit) { return MUST(String::formatted("{} {}", WebView::ExtensionCookieStores::id_of(visit.key), visit.marker)); };
    constexpr Array channels { "requests"sv, "changed"sv, "updated"sv, "messages"sv, "created"sv, "all"sv, "tabs"sv, "downloads"sv };
    auto saw = [&](StringView channel, String const& entry) {
        return any_of(seen->get_array(channel)->values(), [&](JsonValue const& value) { return value.as_string() == entry; });
    };
    auto unexpected_entry_of = [&](StringView channel) -> Optional<String> {
        for (auto const& entry : seen->get_array(channel)->values()) {
            if (!any_of(visits, [&](auto const& visit) { return visit.is_seen && entry.as_string() == entry_of(visit); }))
                return entry.as_string();
        }
        return {};
    };
    // NB: Something seen that must not be ends the wait too, so that a wrong label fails the test rather than hangs it.
    Core::EventLoop::current().spin_until([&] {
        if (!seen.has_value())
            return false;
        return any_of(channels, [&](auto channel) { return unexpected_entry_of(channel).has_value(); }) || all_of(channels, [&](auto channel) {
            return all_of(visits, [&](auto const& visit) { return !visit.is_seen || saw(channel, entry_of(visit)); });
        });
    });

    for (auto channel : channels) {
        if (auto entry = unexpected_entry_of(channel); entry.has_value())
            FAIL(ByteString::formatted("The extension saw \"{}\" through {}", *entry, channel));
    }
    EXPECT_EQ(seen->get_array("mislabelled"sv)->serialized(), "[]"sv);
    EXPECT_EQ(seen->get_bool("allowed"sv), allowed);
    EXPECT_EQ(seen->get_array("jars"sv)->size(), allowed ? 4u : 3u);
    for (auto const& visit : visits) {
        auto is_private = visit.key.has<WebView::PrivateSession>();
        EXPECT_EQ(saw("jars"sv, MUST(String::formatted("{} {}", WebView::ExtensionCookieStores::id_of(visit.key), is_private))), visit.is_seen);
    }
    expect_logged(*seen, "privateStore"sv, allowed ? "no error"sv : "Extension disallowed access to the private cookies storeId."sv);
    expect_logged(*seen, "privateDownload"sv, allowed ? "no error"sv : "private browsing access not allowed"sv);
}

TEST_CASE(v22_extension_that_is_not_allowed_sees_nothing_private)
{
    expect_extension_to_see_each_session_by_its_store(false);
}

TEST_CASE(v22_allowed_extension_sees_what_is_private_by_the_private_store)
{
    expect_extension_to_see_each_session_by_its_store(true);
}

constexpr auto crossing_extension_manifest = R"json({
    "manifest_version": 2,
    "name": "Reaches for other sessions",
    "version": "1.0",
    "permissions": ["contextualIdentities", "cookies", "downloads", "tabs", "<all_urls>"],
    "background": { "scripts": ["background.js"] }
})json"sv;

// NB: The page is told by its URL which stores to name, and by which name to report.
constexpr auto crossing_extension_page = R"js(const parameters = new URL(location).searchParams;
const log = { page: parameters.get("page"), heard: 0, round: 0 };
const messageOf = promise => promise.then(() => "no error", error => error.message);
browser.contextualIdentities.onCreated.addListener(() => ++log.heard);
const run = async () => {
    log.unnamed = (await browser.cookies.getAll({ name: "owner" })).map(({ value, storeId }) => `${value} ${storeId}`).join();
    log.containers = await messageOf(browser.contextualIdentities.query({}));
    for (const name of ["container", "private"]) {
        const storeId = parameters.get(name);
        const url = server + name + "-from-" + log.page;
        log[name + "Get"] = await browser.cookies.getAll({ name: "owner", storeId }).then(cookies => cookies.map(({ value }) => value).join(), error => error.message);
        log[name + "Set"] = await messageOf(browser.cookies.set({ url, name: "set-from-" + log.page, value: "v", storeId }));
        log[name + "Remove"] = await messageOf(browser.cookies.remove({ url, name: "none", storeId }));
        log[name + "Download"] = await messageOf(browser.downloads.download({ url, cookieStoreId: storeId, incognito: name === "private" }));
        log[name + "Tab"] = await messageOf(browser.tabs.create({ url, cookieStoreId: storeId }));
        log[name + "Script"] = await messageOf(browser.contentScripts.register({ matches: ["<all_urls>"], js: [{ code: "1" }], cookieStoreId: storeId }));
    }
};
run().catch(error => (log.error = error.message)).then(() => setInterval(() => {
    ++log.round;
    fetch(server + "report?" + encodeURIComponent(JSON.stringify(log)));
}, 50));
)js"sv;

TEST_CASE(v22_allowed_extension_opens_no_way_between_private_windows_and_containers)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto downloads = LexicalPath { environment.directory() }.append("downloads"sv);
    MUST(Core::Directory::create(downloads, Core::Directory::CreateDirectories::Yes));
    MUST(Core::Environment::set("XDG_DOWNLOAD_DIR"sv, downloads.string(), Core::Environment::Overwrite::Yes));
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    auto theme = load_test_theme();
    auto work = WebView::Application::containers()[1].id;

    HashMap<String, JsonObject> logs;
    Vector<ByteString> loaded_paths;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (auto report = reported_log(path); report.has_value()) {
            auto page = *report->get_string("page"sv);
            logs.set(page, report.release_value());
        } else {
            loaded_paths.append(path);
        }
        return { .body = observed_page };
    } };
    auto url = server.url("127.0.0.1"sv, "/"sv);

    Test::TemporaryDirectory directory { "TestContainerIsolation"sv };
    write_file(directory.path().append("manifest.json"sv), crossing_extension_manifest);
    write_file(directory.path().append("background.js"sv), ""sv);
    write_file(directory.path().append("page.js"sv), ByteString::formatted("const server = \"{}\";\n{}", url, crossing_extension_page));
    write_file(directory.path().append("page.html"sv), "<!DOCTYPE html><title>ready</title><script src=\"page.js\"></script>"sv);
    auto extension = load_extension_for_private_windows(*app, directory, true);

    struct Page {
        StringView name;
        WebView::SessionKey key;
    };
    Array pages {
        Page { "private"sv, WebView::PrivateSession {} },
        Page { "container"sv, work },
        Page { "default"sv, WebView::DefaultSession {} },
    };
    // A web page keeps each session, and its cookie jar, there from the start.
    Vector<HeadlessTab> tabs;
    for (auto const& page : pages) {
        tabs.append(open_tab(theme, page.key, url));
        auto cookie = HTTP::Cookie::parse_cookie(url, ByteString::formatted("owner={}", page.name)).release_value();
        tabs.last()->session().cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    }
    for (auto const& page : pages) {
        auto page_url = URL::Parser::basic_parse(MUST(String::formatted("page.html?page={}&container={}&private=firefox-private", page.name, WebView::ExtensionCookieStores::id_of(work))), extension->base_url());
        tabs.append(open_tab(theme, page.key, *page_url));
    }
    Core::EventLoop::current().spin_until([&] { return logs.size() == pages.size(); });
    auto expect = [&](StringView page, StringView key, StringView expected) {
        auto const& log = *logs.get(MUST(String::from_utf8(page)));
        auto actual = log.get_string(key).value_or("(none)"_string);
        if (actual != expected)
            FAIL(ByteString::formatted("{} of the {} page is \"{}\", not \"{}\"", key, page, actual, expected));
    };
    for (auto const& page : pages)
        expect(page.name, "error"sv, "(none)"sv);

    // A call that names no store is for the private one in a private window, and never for a container.
    expect("private"sv, "unnamed"sv, "private firefox-private"sv);
    expect("container"sv, "unnamed"sv, "default firefox-default"sv);
    expect("default"sv, "unnamed"sv, "default firefox-default"sv);

    // The page of the default session, where the background page is too, reaches both, so the checks below can fail.
    expect("default"sv, "containers"sv, "no error"sv);
    expect("default"sv, "containerGet"sv, "container"sv);
    expect("default"sv, "privateGet"sv, "private"sv);
    for (auto key : { "containerSet"sv, "containerRemove"sv, "containerDownload"sv, "containerTab"sv, "containerScript"sv, "privateSet"sv, "privateRemove"sv, "privateDownload"sv, "privateScript"sv })
        expect("default"sv, key, "no error"sv);
    expect("default"sv, "privateTab"sv, "Illegal to set private cookieStoreId in a non-private window"sv);

    auto no_containers = "Contextual identities are not available in private browsing"sv;
    expect("private"sv, "containers"sv, "contextualIdentities is not available in private browsing"sv);
    for (auto key : { "containerGet"sv, "containerSet"sv, "containerRemove"sv, "containerDownload"sv, "containerTab"sv })
        expect("private"sv, key, no_containers);
    expect("private"sv, "containerScript"sv, "Invalid cookieStoreId"sv);

    auto no_private_store = "Extension disallowed access to the private cookies storeId."sv;
    for (auto key : { "privateGet"sv, "privateSet"sv, "privateRemove"sv, "privateDownload"sv, "privateTab"sv })
        expect("container"sv, key, no_private_store);
    expect("container"sv, "privateScript"sv, "Invalid cookieStoreId"sv);

    // What was refused also did nothing.
    EXPECT(!loaded_paths.contains_slow("/container-from-private"sv));
    EXPECT(!loaded_paths.contains_slow("/private-from-container"sv));
    auto has_cookie = [&](WebView::SessionKey const& key, StringView name) {
        return any_of(MUST(WebView::Application::session_for(key))->cookie_jar->get_all_cookies(), [&](auto const& cookie) { return cookie.name == name; });
    };
    EXPECT(has_cookie(work, "set-from-default"sv) && has_cookie(WebView::PrivateSession {}, "set-from-default"sv));
    EXPECT(!has_cookie(work, "set-from-private"sv));
    EXPECT(!has_cookie(WebView::PrivateSession {}, "set-from-container"sv));

    // V10: The pages outside private windows hear of a new container, and by the time that the private one told twice
    // more, it would have heard as well.
    TRY_OR_FAIL(WebView::Application::create_container("New"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Pet, false));
    auto number = [&](StringView page, StringView key) { return *logs.get(MUST(String::from_utf8(page)))->get_integer<u32>(key); };
    Core::EventLoop::current().spin_until([&] { return number("default"sv, "heard"sv) == 1 && number("container"sv, "heard"sv) == 1; });
    auto round = number("private"sv, "round"sv);
    Core::EventLoop::current().spin_until([&] { return number("private"sv, "round"sv) >= round + 2; });
    EXPECT_EQ(number("private"sv, "heard"sv), 0u);
}

TEST_CASE(v22_extension_page_in_a_container_signs_in_with_the_default_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    auto extension = TRY_OR_FAIL(app->load_extension(TRY_OR_FAIL(FileSystem::real_path("../LibWeb/Extensions/identity"sv))));

    // The cookies of each sign-in that the server saw, as "<path> <cookies>".
    Vector<ByteString> requests;
    Test::PageServer server { [&](StringView path, StringView request_head) {
        ByteString cookies;
        for (auto line : request_head.split_view("\r\n"sv)) {
            if (line.starts_with("Cookie: "sv, CaseSensitivity::CaseInsensitive))
                cookies = line.substring_view("Cookie: "sv.length());
        }
        if (path.starts_with("/sign-in"sv))
            requests.append(ByteString::formatted("{} {}", path, cookies));
        return Test::PageResponse { .body = "<!DOCTYPE html><title>ready</title>"sv };
    } };
    auto url = server.url("127.0.0.1"sv, "/"sv);
    WebView::SessionKey const container { WebView::Application::containers()[0].id };
    auto set_cookie = [&](WebView::SessionKey const& key, StringView cookie_string) {
        auto cookie = HTTP::Cookie::parse_cookie(url, cookie_string).release_value();
        MUST(WebView::Application::session_for(key))->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    };
    set_cookie(container, "owner=container"sv);
    set_cookie(WebView::DefaultSession {}, "owner=default"sv);

    auto options_url = extension->options_url().value();
    auto tab = WebView::HeadlessWebView::create(load_test_theme(), { 800, 600 }, container);
    auto loaded = false;
    tab->on_load_finish = [&](auto const& loaded_url) { loaded |= loaded_url == options_url; };
    tab->load_from_browser_ui(options_url);
    Core::EventLoop::current().spin_until([&] { return loaded; });
    tab->run_javascript(MUST(String::formatted(R"js(
        const signIn = (path, interactive) => browser.identity.launchWebAuthFlow({{ url: "{}" + path, interactive }}).catch(() => {{}});
        signIn("sign-in-silent", false).then(() => signIn("sign-in-interactive", true));
    )js",
        url)));
    Core::EventLoop::current().spin_until([&] { return requests.size() == 2; });

    // Like any other call that names no store, it reaches no container.
    EXPECT_EQ(requests, (Vector<ByteString> { "/sign-in-silent owner=default"sv, "/sign-in-interactive owner=default"sv }));
    EXPECT_EQ(app->store_ids_of_opened_tabs(), Vector<String> { "firefox-default"_string });
}

TEST_CASE(v24_sign_in_tab_of_an_extension_stays)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ExtensionTabsApplication>());
    auto extension = TRY_OR_FAIL(app->load_extension(TRY_OR_FAIL(FileSystem::real_path("../LibWeb/Extensions/identity"sv))));

    // The sign-in passes through a second site, which then hands the code to the extension.
    ByteString first_page;
    Test::PageServer server { [&](StringView path) -> Test::PageResponse {
        if (path.starts_with("/sign-in"sv))
            return { .body = first_page };
        if (path.starts_with("/next"sv))
            return { .body = "<script>location = new URLSearchParams(location.search).get('redirect_uri') + '?code=secret'</script>"sv };
        return {};
    } };
    auto first = server.url("127.0.0.1"sv, "/sign-in"sv);
    auto second = server.url("localhost"sv, "/next"sv);
    first_page = ByteString::formatted("<script>location = '{}' + location.search</script>", second);

    size_t reopened = 0;
    app->on_tab_opened = [&](auto& tab) {
        tab.on_reopen_in_container = [&](auto const&, auto const&, auto) { ++reopened; };
    };
    auto asks_about_a_container = [] {
        bool asks = false;
        WebView::ViewImplementation::for_each_view([&](auto& view) {
            asks |= view.url().serialize().starts_with_bytes("about:container-confirm"sv);
            return IterationDecision::Continue;
        });
        return asks;
    };

    auto options_url = extension->options_url().value();
    auto tab = WebView::HeadlessWebView::create(load_test_theme(), { 800, 600 });
    auto loaded = false;
    tab->on_load_finish = [&](auto const& loaded_url) { loaded |= loaded_url == options_url; };
    tab->load_from_browser_ui(options_url);
    Core::EventLoop::current().spin_until([&] { return loaded; });

    auto containers = WebView::Application::containers();
    for (auto first_opens_without_asking : { true, false }) {
        TRY_OR_FAIL(WebView::Application::set_assignment(*WebView::host_key_for_url(first), containers[0].id, first_opens_without_asking));
        TRY_OR_FAIL(WebView::Application::set_assignment(*WebView::host_key_for_url(second), containers[1].id, !first_opens_without_asking));

        String result;
        tab->on_title_change = [&](auto const& title) {
            if (title.starts_with(u"answer"sv))
                result = title.to_utf8();
        };
        tab->run_javascript(MUST(String::formatted(R"js(
            document.title = "";
            browser.identity.launchWebAuthFlow({{ url: "{}?redirect_uri=" + encodeURIComponent(browser.identity.getRedirectURL()), interactive: true }})
                .then(url => (document.title = "answer " + new URL(url).search), error => (document.title = "answer " + error.message));
        )js",
            first)));
        Core::EventLoop::current().spin_until([&] { return !result.is_empty() || reopened > 0 || asks_about_a_container(); });
        EXPECT_EQ(result, "answer ?code=secret"sv);
        EXPECT_EQ(reopened, 0u);
        EXPECT(!asks_about_a_container());
        if (result != "answer ?code=secret"sv)
            return;
    }

    // Any other tab follows the assignment of the same site.
    TRY_OR_FAIL(WebView::Application::set_assignment(*WebView::host_key_for_url(first), containers[0].id, true));
    auto other = WebView::HeadlessWebView::create(load_test_theme(), { 800, 600 });
    app->on_tab_opened(*other);
    other->load_from_browser_ui(first);
    Core::EventLoop::current().spin_until([&] { return reopened > 0; });
}

TEST_CASE(v5_container_popup_passes_session_verify)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    auto theme = load_test_theme();
    Test::PageServer server { opener_test_page };

    auto tab = open_tab(theme, WebView::Application::containers()[0].id, server.url("127.0.0.1"sv, "/"sv));
    Vector<WebView::HeadlessWebView*> popups;
    record_popups(*tab, popups);
    bool crashed = false;
    tab->on_web_content_crashed = [&](auto) { crashed = true; };

    // Each popup's tab checks that its page's process belongs to the tab's session, not only to a session as private.
    tab->run_javascript(MUST(String::formatted(R"js(
        window.open("/opened");
        window.open("{}", "_blank", "noopener");
        const frame = document.createElement("iframe");
        frame.onload = () => (document.title = "framed");
        frame.src = "{}";
        document.body.append(frame);
    )js",
        server.url("localhost"sv, "/opened"sv), server.url("localhost"sv, "/frame"sv))));
    Core::EventLoop::current().spin_until([&] { return crashed || (popups.size() == 2 && title_of(*tab) == "framed"sv); });
    EXPECT(!crashed);

    for (auto* popup : popups) {
        expect_in_session_of(*popup, *tab);
        wait_for_title(*popup, [](auto const& title) { return title == "ready"sv; });
        expect_in_session_of(*popup, *tab);
    }
    tab->traversable().for_each_hosting_page([&](WebView::WebContentPage& page) {
        EXPECT_EQ(&page.client().session(), &tab->session());
    });
}

TEST_CASE(v6_v12_assignments_skip_child_frames_and_popups_with_an_opener)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    Test::PageServer server { opener_test_page };
    auto tab = open_tab(load_test_theme(), WebView::DefaultSession {}, server.url("127.0.0.1"sv, "/"sv));
    auto assigned = server.url("localhost"sv, "/opened"sv);
    TRY_OR_FAIL(WebView::Application::set_assignment(*WebView::host_key_for_url(assigned), WebView::Application::containers()[0].id, true));

    bool reopened = false;
    tab->on_reopen_in_container = [&](auto const&, auto const&, auto) { reopened = true; };
    Vector<WebView::HeadlessWebView*> popups;
    record_popups(*tab, popups);
    tab->run_javascript(MUST(String::formatted(R"js(
        window.open("about:blank");
        const frame = document.createElement("iframe");
        frame.onload = () => (document.title = "framed");
        frame.src = "{}";
        document.body.append(frame);
    )js",
        assigned)));
    Core::EventLoop::current().spin_until([&] { return reopened || (popups.size() == 1 && title_of(*tab) == "framed"sv); });
    EXPECT(!reopened);
    VERIFY(popups.size() == 1);
    auto& popup = *popups.first();
    popup.on_reopen_in_container = [&](auto const&, auto const&, auto) { reopened = true; };
    popup.load_from_browser_ui(assigned);
    Core::EventLoop::current().spin_until([&] { return reopened || title_of(popup) == "ready"sv; });
    EXPECT(!reopened);
    expect_in_session_of(popup, *tab);
}

TEST_CASE(v6_popups_of_container_tab_stay_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    auto theme = load_test_theme();
    Test::PageServer server { opener_test_page };

    auto tab = open_tab(theme, WebView::Application::containers()[0].id, server.url("127.0.0.1"sv, "/"sv));
    Vector<WebView::HeadlessWebView*> popups;
    record_popups(*tab, popups);

    // A window with an opener, one without, and a link with target=_blank.
    tab->run_javascript(R"js(
        window.open("about:blank");
        window.open("about:blank", "_blank", "noopener");
        const link = document.createElement("a");
        link.href = "about:blank";
        link.target = "_blank";
        document.body.append(link);
        link.click();
    )js"_string);
    Core::EventLoop::current().spin_until([&] { return popups.size() == 3; });
    for (auto* popup : popups)
        expect_in_session_of(*popup, *tab);
}

TEST_CASE(v6_pages_opened_from_a_sidebar_over_a_container_tab_stay_in_the_session_of_the_sidebar)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<SidebarOpenerApplication>());
    auto extension = MUST(app->load_extension(TRY_OR_FAIL(FileSystem::real_path("../LibWeb/Extensions/side-panel"sv))));
    auto theme = load_test_theme();
    auto ordinary = WebView::HeadlessWebView::create(theme, { 800, 600 });
    auto tab = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::Application::containers()[0].id);
    VERIFY(WebView::ExtensionTabs::window_did_report({ .window_key = 42, .bounds = {}, .view_ids = { tab->view_id() }, .current_index = 0, .moved_view_id = {} }));
    Core::EventLoop::current().spin_until([&] { return WebView::ExtensionTabs::window_id_of(*tab).has_value(); });

    MUST(app->open_extension_sidebar(*WebView::ExtensionTabs::window_id_of(*tab), *extension));
    VERIFY(app->sidebar);
    auto& sidebar = app->sidebar->view();
    expect_in_session_of(sidebar, *ordinary);
    Core::EventLoop::current().spin_until([&] { return !sidebar.is_loading() && sidebar.url() == app->sidebar->url(); });

    Vector<WebView::HeadlessWebView*> popups;
    record_popups(*tab, popups);
    sidebar.run_javascript("window.open('about:blank'); window.open('about:blank', '_blank', 'noopener');"_string);
    Core::EventLoop::current().spin_until([&] { return popups.size() == 2; });
    for (auto* popup : popups)
        expect_in_session_of(*popup, *ordinary);
    app->close_extension_sidebar_view(sidebar.view_id());
}

TEST_CASE(v6_named_target_stays_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    auto theme = load_test_theme();
    Test::PageServer server { opener_test_page };

    auto default_tab = open_tab(theme, WebView::DefaultSession {}, server.url("127.0.0.1"sv, "/"sv));
    auto container_tab = open_tab(theme, WebView::Application::containers()[0].id, server.url("127.0.0.1"sv, "/"sv));
    Vector<WebView::HeadlessWebView*> default_popups;
    Vector<WebView::HeadlessWebView*> container_popups;
    record_popups(*default_tab, default_popups);
    record_popups(*container_tab, container_popups);

    default_tab->run_javascript(R"js(window.open("about:blank", "shared");)js"_string);
    Core::EventLoop::current().spin_until([&] { return default_popups.size() == 1; });

    // The container's tab does not find the window of the default session by its name, so it gets a window of its own.
    container_tab->run_javascript(R"js(window.open("/container", "shared");)js"_string);
    Core::EventLoop::current().spin_until([&] { return container_popups.size() == 1 || title_of(*default_popups[0]) == "container"sv; });
    EXPECT_EQ(container_popups.size(), 1u);
    if (container_popups.is_empty())
        return;
    expect_in_session_of(*container_popups[0], *container_tab);
    wait_for_title(*container_popups[0], [](auto const& title) { return title == "container"sv; });

    // Within its own session, the name finds the window it named.
    container_tab->run_javascript(R"js(window.open("/again", "shared");)js"_string);
    Core::EventLoop::current().spin_until([&] { return container_popups.size() > 1 || title_of(*container_popups[0]) == "again"sv; });
    EXPECT_EQ(container_popups.size(), 1u);
    EXPECT_EQ(default_popups.size(), 1u);
    EXPECT_NE(title_of(*default_popups[0]), "container"sv);
    EXPECT_NE(title_of(*default_popups[0]), "again"sv);
}

TEST_CASE(v6_new_tab_from_container_tab_stays_in_its_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    auto theme = load_test_theme();
    Test::PageServer server { opener_test_page };

    auto tab = TabOpeningTabs::create(theme, WebView::Application::containers()[0].id);
    tab->load_from_browser_ui(server.url("127.0.0.1"sv, "/link"sv));
    wait_for_title(*tab, [](auto const& title) { return title == "ready"sv; });

    // The user middle-clicks a link of the page, and opens a URL in a new tab beside it.
    middle_click_at(*tab, { 10, 10 });
    Core::EventLoop::current().spin_until([&] { return tab->opened().size() == 1; });
    tab->open_url_in_new_tab(server.url("127.0.0.1"sv, "/opened"sv), Web::HTML::ActivateTab::Yes);
    EXPECT_EQ(tab->opened().size(), 2u);
    for (auto* view : tab->opened()) {
        EXPECT(view);
        if (view)
            expect_in_session_of(*view, *tab);
    }

    // A tab that an extension opens is in a container only if the extension names it.
    auto extension_tab = tab->open_blank_new_tab_for_extension(Web::HTML::ActivateTab::Yes, WebView::DefaultSession {});
    EXPECT(extension_tab.has_value());
    if (!extension_tab.has_value())
        return;
    EXPECT(extension_tab->session_key().has<WebView::DefaultSession>());
    EXPECT_EQ(&extension_tab->session(), &WebView::Application::default_session());

    auto container_tab = tab->open_blank_new_tab_for_extension(Web::HTML::ActivateTab::Yes, WebView::Application::containers()[0].id);
    EXPECT(container_tab.has_value());
    if (container_tab.has_value())
        expect_in_session_of(*container_tab, *tab);
}

TEST_CASE(v6_new_window_opens_in_the_session_it_is_given)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application());
    auto theme = load_test_theme();
    auto container_id = WebView::Application::containers()[0].id;
    auto tab = TabOpeningTabs::create(theme, container_id);

    // The user opens a URL in a new window from the container tab, then one in a private window.
    tab->open_url_in_new_window(URL::about_blank(), container_id);
    tab->open_url_in_new_window(URL::about_blank(), WebView::PrivateSession {});
    VERIFY(tab->opened().size() == 2);
    VERIFY(tab->opened()[0] && tab->opened()[1]);
    expect_in_session_of(*tab->opened()[0], *tab);
    EXPECT(tab->opened()[1]->session_key().has<WebView::PrivateSession>());
    EXPECT_NE(&tab->opened()[1]->session(), &tab->session());
}

TEST_CASE(v6_notification_click_opens_site_in_session_of_notification)
{
    Test::HeadlessTestEnvironment environment { "TestContainerIsolation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<OpenerTestApplication>());
    auto theme = load_test_theme();
    Test::PageServer server { opener_test_page };

    WebView::SessionKey key = WebView::Application::containers()[0].id;
    auto url = server.url("127.0.0.1"sv, "/notify"sv);
    MUST(WebView::Application::session_for(key))->permission_manager->set_decision(Web::Permissions::PermissionName::Notifications, url.origin(), WebView::PermissionDecision::Allow);
    auto tab = open_tab(theme, key, url);
    auto page_id = tab->page().id();
    auto& backend = *WebView::NotificationManager::the().backend().as_recording_backend();
    Core::EventLoop::current().spin_until([&] {
        return any_of(backend.shown(), [&](auto const& notification) { return notification.page_id == page_id; });
    });

    // The tab leaves the page, and the notification stays up without it.
    tab->load_from_browser_ui(server.url("127.0.0.1"sv, "/away"sv));
    wait_for_title(*tab, [](auto const& title) { return title == "away"sv; });
    Core::EventLoop::current().spin_until([&] { return !WebView::NotificationManager::the().ids_without_a_page_for_testing(page_id).is_empty(); });

    backend.click(WebView::NotificationManager::the().ids_without_a_page_for_testing(page_id).first());
    Core::EventLoop::current().spin_until([&] { return !app->sessions_of_notification_tabs().is_empty(); });
    EXPECT(app->sessions_of_notification_tabs().first() == key);
}
