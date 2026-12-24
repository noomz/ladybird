/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/Utf16String.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <LibCore/Promise.h>
#include <LibCore/Timer.h>
#include <LibRequests/CacheSizes.h>
#include <LibRequests/RequestClient.h>
#include <LibRequests/RequestControlClient.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Forward.h>
#include <RequestServer/SiteBinding.h>

namespace RequestServer {

struct SiteGrant;

}

namespace WebView {

// The sites of the network partition key of a request that a navigation the UI process fetches makes.
struct NavigationRequestSites {
    Utf16String top_level_site;
    Optional<Utf16String> frame_site;

    bool operator==(NavigationRequestSites const&) const = default;
};

// The frame that a navigation the UI process fetches is for, as extensions name it: 0 for a top-level one, and its
// parent's ID, or -1.
struct NavigationFrame {
    u64 frame_id { 0 };
    i64 parent_frame_id { -1 };
    Optional<URL::Origin> document_origin {};
    Optional<URL::URL> inherited_url {};
    Optional<URL::URL> parent_document_url {};

    bool operator==(NavigationFrame const&) const = default;
};

// One RequestServer process. The UI process speaks its control endpoint and holds a data client of its own on it, and
// hands out the data clients of the renderers and workers it serves.
class WEBVIEW_API RequestServerInstance
    : public RefCounted<RequestServerInstance>
    , public Weakable<RequestServerInstance> {
public:
    ~RequestServerInstance();

    // The top-level site whose requests this RequestServer makes, or nothing for the one that serves the UI process and
    // requests under no site.
    Optional<Utf16String> const& site() const { return m_site; }
    BrowsingSession* session() const { return m_session.ptr(); }
    ByteString const& cache_path() const { return m_cache_path; }

    Requests::RequestControlClient& control_client() { return *m_control_client; }
    Requests::RequestClient& ui_client() { return *m_ui_client; }

    // The IDs of the clients this RequestServer handed out, besides the UI process's own.
    HashTable<int> const& client_ids() const { return m_client_ids; }
    bool is_retired() const { return m_retired; }
    bool has_client(int client_id) const { return m_client_ids.contains(client_id); }
    bool has_client_or_ui_client(int client_id) const;

    // Whether the client is one this RequestServer handed out for a navigation that the UI process fetches.
    bool has_navigation_client(int client_id) const { return m_navigation_clients.contains(client_id); }
    bool navigation_client_matches(int client_id, Optional<u64> performance_owner, Optional<NavigationFrame>) const;
    Optional<u64> navigation_client_performance_owner(int client_id) const;
    Optional<NavigationFrame> navigation_client_frame(int client_id) const;
    // A navigation's client uses the cookies of its own top-level site alone.
    bool navigation_client_may_use_cookies_under(int client_id, Utf16String const& top_level_site) const;

private:
    friend class RequestServerManager;

    RequestServerInstance(BrowsingSession&, Optional<Utf16String> site, ByteString cache_path);

    WeakPtr<BrowsingSession> m_session;
    Optional<Utf16String> m_site;
    ByteString m_cache_path;

    RefPtr<Requests::RequestControlClient> m_control_client;
    RefPtr<Requests::RequestClient> m_ui_client;
    HashTable<int> m_client_ids;
    HashTable<int> m_client_ids_retiring_without_delay;
    HashMap<int, Utf16String> m_fallback_client_sites;
    struct NavigationClient {
        // The client's top-level site, or nothing for one bound to no site.
        Optional<Utf16String> top_level_site;
        Optional<u64> performance_owner;
        Optional<NavigationFrame> frame;
    };
    HashMap<int, NavigationClient> m_navigation_clients;
    RefPtr<Core::Timer> m_idle_timer;
    bool m_retired { false };

    // As last reported by the RequestServer.
    u64 m_disk_cache_size { 0 };
};

struct RequestServerClientConnection;

// Manages RequestServers per browsing session and top-level site, plus one with no site for the UI process
// and requests under no site. Each site's server only makes and caches requests for that site's partitions;
// its sandbox confines the cache to that site's directory.
class WEBVIEW_API RequestServerManager {
public:
    AK_ALLOC_WITH_KMALLOC;

    static RequestServerManager& the();

    RequestServerManager();
    ~RequestServerManager();

    // The RequestServer with no site of the session. The default session's is launched with the browser.
    ErrorOr<NonnullRefPtr<RequestServerInstance>> browser_instance(BrowsingSession&);

    // The RequestServer of a site, launched when first asked for. Once there are as many as allowed and none is idle,
    // further sites share the RequestServer with no site.
    ErrorOr<NonnullRefPtr<RequestServerInstance>> instance_for_site(BrowsingSession&, Utf16String const& top_level_site);

    RefPtr<RequestServerInstance> instance_for_client(int client_id);
    void for_each_instance(Function<IterationDecision(RequestServerInstance&)> const&);

    ErrorOr<RequestServerClientConnection> connect_new_client(RequestServerInstance&, BrowsingSession&, RequestServer::SiteBinding, Optional<Utf16String> const& top_level_site = {}, Vector<RequestServer::SiteGrant> const& sites = {});

    // Connects a client for the requests of a navigation the UI process fetches, bound to the given sites, or to none on
    // the session's RequestServer with no site.
    ErrorOr<RequestServerClientConnection> connect_navigation_client(BrowsingSession&, Optional<NavigationRequestSites> const&, Optional<u64> performance_owner, Optional<NavigationFrame> = {});

    // The recently rejected certificate for this session, host and port, if unambiguous.
    Optional<BrowsingSession::RejectedCertificate> rejected_certificate(BrowsingSession&, URL::URL const&) const;
    void did_reject_certificate(BrowsingSession&, BrowsingSession::CertificateException);

    // Makes every RequestServer of the session accept the certificate, including those launched later.
    void trust_certificate(BrowsingSession&, BrowsingSession::CertificateException const&);

    void disk_cache_settings_changed();
    void dns_settings_changed();
    // Tells each RequestServer of the session what to connect through from now on.
    void proxy_changed(BrowsingSession const&);
    // Tells each RequestServer whether to ask the Hub about requests that extensions may see.
    void web_request_interception_changed();

    NonnullRefPtr<Core::Promise<Requests::CacheSizes>> estimate_cache_size_accessed_since(UnixDateTime since);
    NonnullRefPtr<Core::Promise<Empty>> clear_cache(UnixDateTime since);
    // Clears what the disk cache of the session keeps of the documents whose top-level site is the one given.
    void clear_cache_of_site(BrowsingSession&, Utf16String const& site);
    // Asks each RequestServer of the session to clear its disk cache, then retires it, so that the next ones start
    // without the certificates it trusted. One that has not answered within the time limit is ended.
    NonnullRefPtr<Core::Promise<Empty>> clear_cache_and_retire_session(BrowsingSession&, AK::Duration time_limit);
    // Deletes the disk caches of the session, whose RequestServers must have exited. A RequestServer of the session
    // that runs, or a cache that cannot be deleted, is an error.
    ErrorOr<void> delete_caches_of_session(BrowsingSession&);
    // Forgets the dormant caches kept in a directory that was deleted, so that they no longer count against the limit.
    void forget_dormant_caches_in(StringView directory);

    bool uses_site_request_servers() const { return m_maximum_site_instances > 0; }

    // The process of the client is about to exit for good, such as for a discarded tab. If no other client of its
    // RequestServer is left then, nothing is likely to need that server soon, so it is retired right away.
    void retire_without_delay_once_disconnected(int client_id);

    void retire_session(BrowsingSession&);

    // Whether a process that was launched for the session has yet to exit, even though its RequestServer is retired.
    bool has_running_process_of(u64 session_id) const;
    // The child IDs of those processes.
    Vector<u64> running_processes_of(u64 session_id) const;

private:
    ErrorOr<NonnullRefPtr<RequestServerInstance>> launch(NonnullRefPtr<BrowsingSession>, Optional<Utf16String> site);
    ErrorOr<void> launch_process(RequestServerInstance&);
    void did_lose_process(RequestServerInstance&);
    void client_disconnected(RequestServerInstance&, int client_id);
    void retire(RequestServerInstance&);
    void retire_idle_instances();
    Optional<u64> child_id_of(RequestServerInstance&) const;

    // The directory a session's RequestServers are given. A session that keeps no disk cache names one that its
    // RequestServers never write to.
    static ByteString cache_root(BrowsingSession const&);
    ByteBuffer const& site_cache_key(BrowsingSession const&, ByteString const& cache_root);
    static Vector<ByteString> cache_roots();
    static ByteString sites_directory(StringView cache_root);
    ByteString cache_path_for_site(BrowsingSession const&, Utf16String const& site);
    static ByteBuffer load_or_create_site_cache_key(StringView cache_root);
    bool is_live_cache_path(ByteString const&) const;
    Vector<ByteString> dormant_site_cache_paths();

    // Enforce the user's combined cache size limit with least-recently-used eviction.
    // Caches of sites without a RequestServer are evicted whole.
    void disk_cache_size_changed(RequestServerInstance&, u64 size);
    void evict_least_recently_used_cache_entries_if_needed();
    u64 maximum_disk_cache_size() const;

    struct DormantSiteCache {
        UnixDateTime last_use;
        u64 size { 0 };
    };
    HashMap<ByteString, DormantSiteCache>& dormant_site_caches();
    static DormantSiteCache measure_site_cache(ByteString const& path);

    Vector<NonnullRefPtr<RequestServerInstance>> m_instances;
    size_t m_maximum_site_instances { 0 };
    // The session that each process was launched for, by the child ID of the process.
    HashMap<u64, u64> m_session_ids_of_processes;

    // Only the UI process has these. Each names the cache directories of sites under its cache root, see
    // cache_path_for_site().
    HashMap<ByteString, ByteBuffer> m_site_cache_keys;
    // Names the caches of sessions that keep nothing on disk besides private ones. It is never stored.
    ByteBuffer m_memory_only_site_cache_key;

    Optional<HashMap<ByteString, DormantSiteCache>> m_dormant_site_caches;
    // Time out evictions if a RequestServer disappears before answering.
    Optional<MonotonicTime> m_cache_eviction_start_time;
    u64 m_cache_eviction_id { 0 };
};

}
