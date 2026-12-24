# SPEC — Ladybird containers (port of Firefox Multi-Account Containers)

Ref: LadybirdBrowser/ladybird#6048. Encoding: FORMAT.md.

## §G goal

Ladybird fork: per-tab containers = named, colored, persistent isolated BrowsingSessions. mix accounts of same site in one window. feature parity w/ Firefox Multi-Account Containers (MUST + SHOULD), LATER items staged.

## §C constraints

- fork, ⊥ upstream PR: upstream accepts no PRs from non-maintainers (CONTRIBUTING.md:3-4). branch `containers`. rebase on upstream `master` often. design may be shared on #6048 / Discord.
- rebase-friendly: new code in new files (`Libraries/LibWebView/Container*.{h,cpp}`, `Libraries/LibWebView/WebUI/ContainersUI.cpp`, `UI/Qt/Container*.{h,cpp}`). hot files (`Libraries/LibWebView/Application.cpp`, `UI/Qt/TabBar.cpp`, each >250 KiB) → narrow seams only.
- seam = existing `WebView::BrowsingSession` (`Libraries/LibWebView/BrowsingSession.h`). already owns cookie, WebStorage, IndexedDB, blob, OPFS, HSTS, SW, SW cache, permissions, cert exceptions. container = persistent BrowsingSession. ⊥ new isolation keys inside LibWeb unless T13 audit (is_private compares + LibWeb/LibWebView global registries) finds a registry a session cannot cover → spec amend first.
- "No Container" = existing ordinary session, existing `Ladybird` DB + paths. ⊥ migration for current profiles.
- RequestServer + ImageDecoder already per (session, site) → sockets, DNS, conn pools isolated free (Documentation/ProcessArchitecture.md:32-33).
- UI = `UI/Qt` only (serves Linux + macOS). ⊥ separate AppKit UI.
- shared across containers (= Firefox): history (HistoryStore), bookmarks, favicons (FaviconStore), download list (DownloadStore), Settings.json, autocomplete, per-host zoom + force-dark (`Settings.cpp:1349-1404`).
- extensions: see container tabs, cookies, requests, documents as those of default session, each labelled w/ its store (I.ext), within permissions they already have (= Firefox; user decision 2026-12-23). private session stays hidden.
- shared-profile mode (`might_share_profile`, `Application.cpp:2782`): container IndexedDB + SW stores memory-only, = default.
- isolated per container (deliberate ≠ Firefox, Firefox shares HSTS per old wiki — unverified ?): HSTS, permissions, cert exceptions. reason: BrowsingSession already isolates them; sharing = cross-container tracking vector.
- sync dropped: Ladybird has no account/sync system (rg Libraries/LibWebView UI Services, 2026-12-17).
- private windows: containers off (= Firefox).
- style: Documentation/CodingStyle.md, AK types, `NB:` comments. strings: CONTRIBUTING.md human language policy (American English, no contractions).
- build/test cmds (T1 + T2 green; first build compiles vcpkg deps, slow):
  - build: `Meta/ladybird.py build`
  - LibWebView tests: `Meta/ladybird.py test TestLibWebView`
  - Qt UI tests: `Meta/ladybird.py test TestUIQt`
  - rust: `Meta/ladybird.py test RustWorkspace` (ctest names RustWorkspace + RustWasmEngine; ⊥ libwebview_rust)
  - full: `Meta/ladybird.py test`
  - ! run tests via `Meta/ladybird.py test`, ⊥ raw ctest: raw ctest lacks `LADYBIRD_SOURCE_DIR` → Wasm fails. LibWebAccessibilityBridgeMacLayer1 skips w/o PyObjC.
  - baseline (T2): 122 pass, 1 skip, 0 fail (.planning/baseline.md).
- test templates: `Tests/LibWebView/TestRequestServerClientSessions.cpp` (HeadlessApplication), `TestCookieJar.cpp`, `TestStorageJar.cpp`, `TestRequestServerDiskCaches.cpp`, `Tests/UI/Qt/TestNewPrivateWindow.cpp`, `TestSessionStore.cpp`, `TestTabBar.cpp`.
- test names cite invariant: `TEST_CASE(v2_cookie_isolated_between_containers)`.

## §I interfaces

- I.container-model: `WebView::Container { ContainerId id; String name; ContainerColor color; ContainerIcon icon; bool is_isolated; Optional<HTTP::Proxy> proxy; }`
  - `ContainerId`: distinct type over UUID string. stable across restart.
  - `ContainerColor`: blue, turquoise, green, yellow, orange, red, pink, purple, toolbar (MDN contextualIdentities palette).
  - `ContainerIcon`: fingerprint, briefcase, dollar, cart, circle, gift, vacation, food, fruit, pet, tree, chill, fence.
  - `proxy` (T45): JSON string `<scheme>://<host>:<port>`, scheme ∈ http, https, socks4, socks4a, socks5, socks5h. optional on read (missing → browser-wide proxy config; older files stay valid), written iff set. rules in V31.
  - seed on first run: Personal(blue,fingerprint), Work(orange,briefcase), Banking(green,dollar), Shopping(pink,cart).
- I.containers-json: `<config>/Containers.json` — `{ "version": 1, "containers": [Container…] (`proxy` optional, T45), "assignments": [SiteAssignment…], "pending_delete": [ContainerId…], "pending_clear": [ContainerId…] }`. lock file `Containers.json.lock`. array order = UI order. `pending_clear` optional on read (missing → empty; files from before T19 stay valid), always written.
- I.site-assignment: `SiteAssignment { String host_key; Optional<String> path; ContainerId container; bool never_ask; }`. identity = (host_key, path): 1 host may have several rules → different containers. `path` lands w/ T54, optional on read (missing → whole host; older files stay valid). never_ask=true → open in assigned container w/o confirm page (= Firefox neverAsk); false → confirm page. "stay" choice ⊥ persisted. host_key = lowercase IDNA host (IPv6 in brackets), + `:port` iff port ≠ default for scheme (http 80, https 443). may start w/ `*.` = wildcard, rules in V12 (T50).
- I.container-dir: `<data>/Containers/<id>/` → `Ladybird.db`, `FileSystem/`, `ServiceWorkers/`, `Cache/`, `Permissions.json`.
- I.session-key: `WebView::SessionKey = Variant<DefaultSession, PrivateSession, ContainerId>`. replaces `IsPrivate` wherever a session is chosen. `IsPrivate` stays as derived query.
- I.app-api: `Application` → `containers()`, `create_container`, `update_container`, `remove_container` (→ Promise<RemoveContainerResult{Removed,Deferred}>; error: unknown id, open view, read-only registry), `clear_container_data`, `session_for(SessionKey)`, `assignment_for(URL)`, `set_assignment`, `remove_assignment`. change notifications to UI.
- I.hub-ipc: `Services/Hub/HubServer.ipc` NewViewRequest + `HubClient.ipc` `app_open_*` carry SessionKey. container registry list/CRUD/change msgs UI↔Hub.
- I.webui: `about:containers` page (`Base/res/ladybird/about-pages/containers.html`) + `ContainersUI` handlers, pattern = `WebUI/SettingsUI.cpp` register_interfaces. container editor has Proxy field (T45): empty → browser-wide config; saved value shown in canonical form. checkbox "choose a container for each new tab" (V33), hidden in private page.
- I.confirm-page: `about:container-confirm?token=<t>`. token = single-use, opaque, bound to (view, session, target URL), held in Application; ⊥ raw URL in page URL. → open in assigned / stay in current / open w/o container; checkbox remember → never_ask for exact host of target URL only: exact-host rule won → set its never_ask; wildcard rule won → ⊥ change it, add rule w/ exact host_key of target URL (same container, same path if any), never_ask=true → other subdomains still ask. [test: v12_v24_remembering_holds_for_that_host_only] stay / w/o container → view that loads target remembers (exact host_key of target URL, assigned container) in memory, also when wildcard or path rule matched: later loads there ⊥ ask again; ⊥ persisted, ⊥ suppress never_ask reopen.
- I.ui-qt: File ▸ New Container Tab ▸; long-press/right-click new-tab button → container menu, plain click too if setting on (V33); link ctx menu Open Link in New Container Tab ▸; tab ctx menu Reopen in Container ▸; URL-bar container label + "Always open this site in…" (toggles exact whole-host rule only; winning rule for page = wildcard or path → this container: item checked + disabled, text names rule, "Opens in Work: github.com/opendream"; edit such rules in about:containers); Ctrl+Shift+1…9,0 → new tab in container n; tab color line; container tab ctx menu Hide <name> Tabs, Move <name> Tabs to New Window (T44); New Container Tab menu lists Show Hidden <name> Tabs (n) below containers (T42), then Sort Tabs by Container (T43).
- I.sessions-db: `UI/Qt/SessionStore` Sessions DB: tab row gains nullable `container_id`; `RestoredSessionTab.container_id: Optional<ContainerId>`.
- I.hidden-tabs: `UI/Qt/HiddenContainerTabs`: rows (container_id, url, pinned) in order of hiding, in Sessions DB under own store name `HiddenContainerTabs` (own version count ⊥ collides w/ upstream `Sessions` versions). SessionStore ⊥ persistent → memory only.
- I.download: `WebView::Download` carries SessionKey; `FileDownloader` resolves RequestServer by session, ⊥ IsPrivate (`FileDownloader.cpp:252,641`, `.h:66,104-132`).
  - DownloadStore (default DB, upstream schema) persists + restores DefaultSession downloads only. container + private downloads ⊥ persisted. reason: `container_id` column = fork-owned DownloadStore schema v5 → collides w/ upstream v5 on rebase (§C), upstream build vetoes profile (V13). → paused/in-progress container download ⊥ survives restart; its temp file swept as orphan. LATER: fork-owned side table or file keyed by download id.
- I.ext: WebExtension `contextualIdentities` + `cookieStoreId` (`Libraries/LibWebView/Rust/src/web_extensions/`), semantics = Firefox `ext-contextualIdentities.js`, `ext-cookies.js`, `ext-tabs-base.js`.
  - store id: default `firefox-default`, private `firefox-private`, container `firefox-container-<n>`, n = first 48 bits of ContainerId UUID as decimal (all random in v4, exact in a JS number) → stable across restart, ⊥ field in Containers.json. resolve = scan `Application::containers()`.
  - `contextualIdentities` (own permission, no prompt): get, query, getSupportedColors, getSupportedIcons, create, update, move, remove, onCreated, onUpdated, onRemoved. remove deletes container + its data w/o asking user (= Firefox; user decision 2026-12-24). identity = name, icon, iconUrl, color, colorCode, cookieStoreId.
  - `cookies.*`: `storeId` picks jar, missing → default store. `getAllCookieStores` = stores of open tabs w/ their tab ids. `onChanged` ∀ non-private store.
  - `tabs.Tab.cookieStoreId` real; `tabs.query` filters by it (string or list); `tabs.create` + `windows.create` open in it, ! `cookies` permission. `tabs.duplicate` keeps store.
  - `contentScripts.register` + `userScripts.register`: `cookieStoreId` (string or list) limits script to those stores; unknown store → error. webRequest details + `sessions.getRecentlyClosed` tabs carry `cookieStoreId`. extension popup of container tab = default session (= background page).
  - `cookieStoreId` for `downloads.download`, site association API: T56. until then store named for download → error, ⊥ ignored.

## §V invariants

V1: ∀ container → all session-owned on-disk state (stores of BrowsingSession, not §C shared list) under `<data>/Containers/<id>/` (DB, FileSystem, ServiceWorkers, Cache, Permissions.json). container session ⊥ writes default `Ladybird` DB. [test: v1_container_state_under_container_dir]
V2: cookie, cookie-change notice, localStorage, sessionStorage, IndexedDB, OPFS, SW, Cache API, HSTS, permission, cert exception, BroadcastChannel message set/sent in session A ⊥ visible in session B, ∀ A≠B ∈ {default, private, each container}. [test: TestContainerIsolation — each kind: same-session positive control (sessionStorage: same top-level traversable), pairwise negative; persistent kinds in default + containers also checked after restart; private + sessionStorage + messages ⊥ restart check]
V3: private session → no disk cache (unchanged, `RequestServerManager.cpp:165`), ⊥ persistent private write. ∀ other RequestServer instance → cache path derived from (SessionKey, site), incl no-site `browser_instance` + its fallbacks (`RequestServerManager.cpp:105,124,151`). 2 sessions → distinct paths. container cache ∈ container dir. keep/sweep logic (`:165,321,471`) keyed by session, ⊥ IsPrivate. [test: TestRequestServerDiskCaches v3_*]
V4: spare WebContent process ! default session only. container or private tab ⊥ takes spare. [test: v4_container_tab_skips_spare]
V5: ∀ view → `&view.session() == &client.session()` (identity, not just privacy). VERIFY beside privacy check `ViewImplementation.cpp:4214`. [test: v5_container_popup_passes_session_verify]
V6: new view from page or app (window.open, target=_blank, open link in new tab/window, child frame process, Hub `initial_state_for_related_view`, notification click, `open_blank_new_tab` from container tab) ! same SessionKey as opener/parent/source, unless a higher V24 rule picks another. child frames + popups w/ opener: always same (⊥ V24 override). [test: v6_*]
V7: process + peer lookup keyed by session, ⊥ IsPrivate alone: `WebContentClient::process_hosting_extension`, BroadcastChannel/worker filters (`WorkerAgentManager.cpp:604,612`). [test: v7_*]
V8: ContainerId generated once, stable across restart. deleted id ⊥ reused.
V9: remove container → order: UI closes its tabs (one stays open → error, ⊥ mark) → add id to `pending_delete` + persist (under V14 lock) → end session workers w/o owners → wait (bounded) ∀ WebContent proc of session exited → clear + retire session RequestServers → `IndexedDBRegistry::remove_session` → drop session → delete dir → drop assignments + container entry + pending_delete id → persist. ⊥ any process reopens a file under removed dir. shared-profile mode → mark id in `pending_delete`, delete dir on next start w/ exclusive profile. restore + `session_for` reject ids ∈ pending_delete. `Application::containers()` ⊥ lists ids ∈ pending_delete (UI shows removed at once; Deferred → UI says finishes next start). ImageDecoder procs ⊥ ended by removal: each ends w/ its last client proc. removed session ! freed (⊥ ref left holding its DB) before dir delete; after its views close: removal waits (bounded) ∀ WebContent proc of session exited (closed tab's proc exits async; its client holds session until then); bound hit ∧ session still held → result Deferred (dir delete next exclusive start), ⊥ error [test: v9_remove_container_after_its_tab_with_a_page_closes]; dormant cache entries under dir dropped. idempotent: startup sweep (holds `Containers.json.lock` across re-read, classify, delete) deletes `<data>/Containers/<id>/` ∀ id ∉ containers ∪ id ∈ pending_delete — runs only after Containers.json loaded + parsed OK; missing or malformed file → ⊥ sweep, ⊥ delete. sweep re-read finds no file → abort, ⊥ fall back to in-memory state. non-UUID entries in `<data>/Containers/` ⊥ touched. missing file ∧ `<data>/Containers/` has UUID-named dirs → recovery under lock in load, before seed: rebuild entries from those dirs (sorted by id) ("Recovered 1"…), keep ids, persist, ⊥ seed. [test: v9_*, v9_malformed_registry_never_sweeps]
V10: private window → ⊥ container menus, ⊥ container sessions, ⊥ assignment redirects.
V11: change container of page = open URL in new view on target session + close old. ⊥ move live page, process, or history across sessions.
V12: assignment match on host of top-level navigation URL: exact host_key, or wildcard `*.<base>` = base itself + every subdomain at any depth, on label boundary (`*.example.com` ⊥ matches `badexample.com`). port ! equal, as for exact. most specific wins: exact > longest base. wildcard base ! domain w/ registrable domain (public suffix list): `*.com`, `*.co.uk`, `*.github.io`, IP → rejected on add. stored wildcard whose base later becomes public suffix → ⊥ matches, ⊥ malformed registry (V14). `*` only as whole first label, ⊥ regex. optional path prefix (T54): `github.com/opendream` matches `/opendream` + `/opendream/…`, whole segments only (⊥ `/opendream-labs`), case-sensitive, query + fragment ignored; trailing `/` dropped on store, `/` alone = no path. order: host specificity first, then longest path, then no path. path rule acts on navigations that load a document; same-document URL change (pushState, fragment) ⊥ reopen. tab in container C ∧ C has path rule on target host (same port) ∧ target matches no path rule → stay in C, beats whole-host + wildcard assignment + isolate mode (V24). reason: sign-in pages (`github.com/login`) lie outside path. [test: v12_path_container_keeps_rest_of_its_host] reopen only GET/HEAD navigations; POST, 307/308 w/ body → stay in current session, ⊥ body replayed across sessions. ⊥ subframes, ⊥ non-http(s). [test: v12_*; wildcard part lands w/ T50, path part w/ T54]
V13: default session disk layout + behavior unchanged. existing profile opens, all pre-existing tests green.
V14: Containers.json mutation = take `Containers.json.lock` → re-read → apply → write temp → rename → release. 2 instances, 1 profile ⊥ lost update. parse at boundary: malformed → log, keep file untouched, run w/ seed in memory read-only (⊥ persist, ⊥ sweep, container CRUD disabled until fixed), ⊥ crash. read-only seed ids fresh each run → their sessions ! memory-only (= private-style stores, ⊥ `<data>/Containers/<id>/` created, ⊥ disk write); else next good start sweeps that data. [test: v14_read_only_registry_sessions_touch_no_disk]
V15: `clear_container_data(id)`: id unknown or ∈ pending_delete → error. open view (tab) of that container → error, ⊥ clear (UI closes its tabs first: T25, T35). else terminate writers: session workers w/o owners removed, session RequestServers clear own disk cache then retired → wipe in place, session object kept (V5 identity, ⊥ second session per id): cookies, localStorage, IndexedDB, OPFS, SW registrations + Cache API, HSTS, permission decisions (+ Permissions.json), cert exceptions + rejections, dormant disk cache dirs of session. dormant container: dir exists → load session + wipe (= V19); no dir ∧ no live session → no-op, ⊥ create dir. shared-profile mode → add id to `pending_clear` (V14 lock), ⊥ wipe now, result Deferred, UI says so; next exclusive start, before any container session loads: under lock re-read → delete `<data>/Containers/<id>/` ∀ id ∈ pending_clear ∩ containers ∖ pending_delete → empty pending_clear → persist; malformed registry → ⊥ (= V9 sweep guard). read-only registry → session memory-only → wipe in place, ⊥ pending_clear. container entry + assignments kept. remove container (T20) drops id from pending_clear. [test: v15_*]
V16: redirect guard keyed by navigation chain id (carried across V11 reopen), ⊥ by view. chain: ≤ 1 reopen per target container, ≤ 5 reopens total; then stay. [test: v16_redirect_loop_bounded]
V17: ∀ container tab → tab color line + URL-bar label w/ name + icon. default tab → none.
V18: restore: container tab → reopens in same container. its load then follows V24 as any other: site assigned elsewhere → reopen or confirm page (V20); isolated container ∧ unassigned site → default. container gone or ∈ pending_delete → tab dropped, ⊥ reopened in other session.
V19: ∀ code looping "default + private" sessions → iterate ∀ live sessions incl containers: site-data part of `clear_browsing_data`, forgotten-extension site clear (`clear_site_data_of_forgotten_extensions` + `clear_cache_of_site` per session), permission expiry (schedule + `run_expiry`). `clear_browsing_data` site data + size estimate (`estimate_browsing_data_size_accessed_since`) also cover dormant containers: id ∈ containers, ∉ pending_delete, `<data>/Containers/<id>/` exists → load its session, ⊥ create dir (= RequestServerManager `clear_cache` already reaching dormant container caches). size estimate ⊥ private session (unchanged). global permission defaults (`update_permission_defaults` → `set_global_default`) + OS geolocation denial (`set_os_denies_geolocation`) → ∀ live container session, at creation + on each change (private session follows default via ordinary link, unchanged). SettingsUI site-permission views stay default session only (= "No Container"); container site permissions → about:containers (T35). DevTools `Application::clear_storage` already per `view.session()`. [test: v19_container_session_follows_global_permission_defaults, v19_clear_browsing_data_reaches_container_sessions, v19_permission_expiry_runs_in_container_sessions]
V20: assigned-site reopen: confirm page URL ⊥ in history (HistoryStore, saved tab snapshot + saved tab URL: target URL instead). restored tab w/ assigned entry → asks again w/ new token, history length kept. [test: v20_*]
V21: download from session S (start, retry, resume) → only S's RequestServers + cookies. [test: v21_download_uses_container_cookies]
V22: extensions ⊥ observe private session: tabs, cookies, webRequest, webNavigation, content scripts. container data seen by extension always carries store id of its container, ⊥ `firefox-default`; cookie call w/o `storeId` ⊥ reads or changes container jar. unknown store: `cookies.get`/`getAll`/`remove` find nothing, `set` → error, tab call → error. cookie read of dormant container ⊥ creates its dir. script registered for `firefox-default` only ⊥ runs in container. [test: v22_*]
V23: shared-profile mode → container IndexedDB + SW stores memory-only (= default, `Application.cpp:2808,2811`).
V24: session choice precedence for new top-level load: explicit pick (menu, shortcut, confirm page, extension that names `cookieStoreId`) > assignment (never_ask → direct, else confirm page) > isolate mode > opener inheritance (V6) > default. answer on confirm page holds for its tab until tab closes or assignment changes (I.confirm-page). [test: v24_*]
V25: ∀ cross-client filter or lookup (`client.is_private() ==/!=`, `view.is_private() !=`) compares session identity. `is_private()` kept only for privacy policy (UI, extension gating). exception: extension documents + their messages, ports, events: default session + containers = one group (background page lives in default session, content script in container tab must reach it), private session apart; group test = `Application::extensions_see` on both sessions. enforced by `Meta/check-session-filters.py` allow-list, run in tests. [test: check_session_filters]
V26: `session_for(ContainerId)` w/ unknown or pending_delete id → error. id check ! before any `create_persistent_session` call: factory + `Database::create` + `FileSystemStore::create` mkdir missing dirs. ⊥ create dir, ⊥ fall back to default session. callers (download retry, restore, IPC) surface error. [test: v26_retry_after_delete_fails_closed]
V27: about:containers dialog reopened for B before A’s queued close event → B stays selected, actions target B. [test: v27_reopen_sites_before_close_event]
V28: hide container C in window W → ∀ tabs of C in W: store URL + pinned, then close, ⊥ kept for Reopen Closed Tab, ⊥ beforeunload prompt (= V11 reopen). other windows ⊥ touched. store fails → ⊥ close any tab. confirm page tab → its target URL (V20). blank + new-tab-page tabs close, ⊥ stored. tab ⊥ loaded stays ⊥ loaded. ∀ tabs of W ∈ C → default new tab opens first, W stays. show C → all stored tabs of C, from any window, reopen at end of chosen window, in stored order, session C as explicit pick (V24), pinned again, unpinned wait to load; rows dropped only after tabs open (crash → duplicate, ⊥ loss). hidden tabs survive restart, any launch restore setting; `clear_browsing_data` + clear container data keep them (= open tabs). container gone → its rows dropped, ⊥ while registry read-only (seed ids fresh → would wipe all). history, scroll, form data ⊥ kept. private window → neither item (V10). [test: v28_*]
V29: sort tabs by container in window W → pinned tabs stay first, sorted among themselves; then unpinned. in each group: no container → containers in list order (= UI order, ⊥ id order) → container ∉ list. same container → order kept. W only (deliberate ≠ Firefox, which sorts all windows; = V28 hide). current tab stays current, tab ⊥ loaded stays ⊥ loaded, ⊥ change of session or page (V11). extensions told of every moved tab in 1 report. new order saved w/ session. item shown only if sort moves a tab. private window → ⊥ item (V10). [test: v29_*]
V30: move tabs of container C from window W to new window → ∀ tabs of C in W, no other window. live move: same view, session, history, ⊥ reload, ⊥ beforeunload prompt (allowed by V11: session ⊥ changes; V5 holds). order kept, pinned stay pinned. selected in new window: current tab of W if it moves, else tab whose menu was used. if current tab of W moves → nearest tab that stays is selected in W first, so ⊥ tab about to move gets loaded. tab ⊥ loaded stays ⊥ loaded, unless selected. ⊥ kept for Reopen Closed Tab. both windows' tab order saved w/ session → survives restart. ∀ tabs of W ∈ C → item not shown (move changes nothing). default tab → no item. private window → no item (V10). [test: v30_*]
V31: container w/ proxy → ∀ its new http(s) + ws(s) connections go through that proxy, from every RequestServer of its session (site, no-site, relaunched after crash). replaces browser-wide env proxy config; env `no_proxy` ⊥ applies. container w/o proxy → browser-wide config, unchanged; other sessions ⊥ affected. proxy unreachable → load fails, ⊥ direct fallback. WebRTC of that session → no network access (= browser-wide proxy rule, `HelperProcess.cpp:470`). change of proxy (also one made by other instance, seen on V14 re-read) → live RequestServers of session told at once, running WebRTC helpers of session ended; open WebSocket + in-flight request keep old route. session whose id ∉ registry → keeps its proxy. stored value ! parse → serialize → parse to same proxy, else rejected on add (⊥ write file that next read calls malformed); malformed on read → V14: live session keeps its proxy; seed containers of a malformed start have none (new ids, memory-only) → connect as browser-wide config says. userinfo (`user:pass@`) rejected: password would sit in plain text in Containers.json, + RequestServer ⊥ answers 407. "Recovered n" container (V9) has no proxy. browser-wide PAC option unchanged. passkey-by-phone tunnel (`HybridSession`) = session of tab that asks. outside V31: search suggestions typed in address bar of container tab → default session (autocomplete shared, §C) → ⊥ container proxy. [test: v31_*]
V32: tab moves from window W to window X (new or w/ tabs; menu, drag, V30) → session store's selected tab of W + of X = tab each window shows as current → restart selects same tabs. store hears of move ! before X inserts tab (empty X selects tab on insert). [test: v32_*, v30_container_tabs_move_live_to_a_new_window]
V33: setting `chooseContainerForNewTab` (bool, Settings.json, default off, value ≠ bool → off; checkbox on about:containers) (= Firefox "Select a container for each new tab"). off → click on new-tab button opens default tab, unchanged. on → click shows container menu, ⊥ tab until user picks; menu starts w/ No Container → default session. each pick = explicit (V24). dismissed menu → ⊥ tab. private window or 0 containers → click opens tab as before (V10). Ctrl+T, File ▸ New Tab, tab ctx menu New Tab ⊥ affected (= Firefox). change applies to open windows at once. read-only Containers.json ⊥ blocks setting. [test: v33_*]

## §T tasks

### P0 baseline

id|status|task|cites
T1|x|baseline build `Meta/ladybird.py build` green on branch `containers`. record wall time in .planning/baseline.md|-
T2|x|baseline tests: TestLibWebView, TestUIQt, rust suites. confirm rust ctest name → spec amend §C. record pre-existing failures|V13

### P1 domain model

id|status|task|cites
T3|x|`ContainerId`, `ContainerColor`, `ContainerIcon`, `Container` + JSON round-trip. TestContainerModel|I.container-model,V8
T4|x|`ContainerRegistry`: load/save Containers.json, CRUD, reorder, lock + re-read + atomic write, malformed → read-only mode, seed defaults|I.containers-json,V8,V14
T5|x|SiteAssignment in registry: host_key normalize (scheme default port, case, IDNA, IPv6), set/remove/lookup, never_ask|I.site-assignment,V12

### P2 sessions

id|status|task|cites
T6|x|extract store setup (`Application.cpp:2695` + `:2730-2850`) → `create_persistent_session(paths, extra_migrators)`. DownloadStore create (`:2820-2830`), `m_persists_sessions` (`:2825`), ext cookie hook (`:2834`) stay in caller. DownloadStore migrate (`:2742,2757`) stays in default-DB check/apply/veto via extra_migrators; container DBs pass none. no behavior change. test: newer-version DownloadStore schema still vetoes default DB. TestLibWebView green|V13
T7|x|factory per-DB migration-veto (`Application.cpp:2746-2778`) + `might_share_profile` guards apply per container DB. test|V13,V23
T8|x|`SessionKey`. Application owns container sessions (map ContainerId→session), `session_for(SessionKey)` creates lazily from container dir|I.session-key,I.container-dir,V1,V14,V26
T9|x|TestContainerIsolation store-level: cookie, WebStorage, IndexedDB, OPFS, HSTS, permission. positive control, pairwise negative, restart|V2
T10|x|cache path: `RequestServerManager.cpp:151` both branches, `:165`, `:321`, `:421`, `:471` keyed by SessionKey; container cache in container dir. extend TestRequestServerDiskCaches|V3,V1
T11|x|`session_for_new_view` + ViewImplementation ctor (`ViewImplementation.cpp:134`) take SessionKey|I.session-key,V5
T12|x|`open_page_for_new_tab` (`ViewImplementation.cpp:4208`, `Application.cpp:2548-2562`), child frame launch (`Application.cpp:2571-2575`), `request_server_client` (`Application.cpp:396`) take SessionKey|V6
T13|x|`Meta/check-session-filters.py`: list every `is_private()` compare in Libraries/LibWebView + Services; allow-list policy uses + `pending_T14` section listing current violations (worker reuse, cookie notice, BroadcastChannel, extension lookups); fail on any unlisted compare. also list LibWeb/LibWebView global registries w/o session key → .planning/registry-audit.md. wire into tests, green|V25
T14|x|fix filters in `pending_T14` to session identity, empty that section: `WorkerAgentManager.cpp:264,604,612`, `CookieJar.cpp:878`, `WebContentClient.cpp:369`, `WebContentPage.cpp:2363`, + rest. check script green. tests worker reuse + BroadcastChannel + cookie notice across containers|V25,V7,V2
T15|x|spare process: only default-session tab takes spare (`Application.cpp:2556,2615`). test|V4
T16|x|downloads: `Download` carries SessionKey; FileDownloader start/retry/resume via session; deleted container → retry fails closed. test|I.download,V21
T17|x|default+private loops → ∀ live sessions per V19 list; clear site data + size estimate also load dormant on-disk containers. tests clear_browsing_data (live + dormant container) + permission expiry + global defaults in container|V19,V2
T18|x|extension policy: container cookies/requests/docs hidden from extensions. test|V22
T19|x|clear container data incl dormant container; terminate writers first; keep entry + assignments. test|V15
T20|x|remove container session side per V9 (terminate procs, IndexedDB remove, delete dir, drop assignments, pending_delete in shared-profile) + guarded startup sweep. test w/ no open tabs (UI close lands T25), crash between steps, malformed registry|V9,V14,I.app-api

### P3 Hub IPC

id|status|task|cites
T21|x|Hub NewViewRequest, `InitialState` (`Services/Hub/View.cpp:136-139`), `app_open_*` carry SessionKey. IPC round-trip test|I.hub-ipc,V5,V6
T22|x|Hub msgs: container list/CRUD/assignments + change notifications to UI|I.hub-ipc,I.app-api
T23|x|popups + new tabs inherit opener SessionKey: `open_url_in_new_tab`/`open_navigation_in_new_tab`, notification click (`Services/Hub/Application.cpp:697-705`), `open_blank_new_tab` (`Services/Hub/Application.cpp:343`). tests window.open, target=_blank, named target|V6,V24
T24|x|session identity VERIFY at `ViewImplementation.cpp:4214`. tests: popup + child frame in container tab survive VERIFY|V5,V6
T25|x|remove container UI side: Hub tells UI to close container tabs + waits ack before V9 session side. test|V9,I.hub-ipc
T52|x|new window from container tab keeps container: `ViewImplementation::open_url_in_new_window`/`open_navigation_in_new_window`, Hub `view_open_*_in_new_window` (`HubServer.ipc`), `Application::open_*_in_new_window` + `app_open_*_in_new_window` carry SessionKey (not private → opener key). test|V6,I.hub-ipc
T53|x|remove container waits (bounded) for session WebContent procs to exit before finish_removal; timeout → Deferred. test real-page tab|V9,I.app-api

### P4 Qt UI

id|status|task|cites
T26|x|per-tab session: non-private BrowserWindow/TabWidget hold mixed container tabs. private window unchanged. TestTabBar|V10,V5
T27|x|private window guard: no container sessions, menus, or redirects in private windows. extend TestNewPrivateWindow|V10
T28|x|tab color line + URL-bar container label (name, icon). palette → theme colors|V17,I.ui-qt
T29|x|File ▸ New Container Tab ▸ + long-press/right-click new-tab button menu|I.ui-qt,V24
T30|x|link ctx menu + bookmark menu: Open Link in New Container Tab ▸ (`ContextMenus.cpp:65-97`, `Bookmarks.cpp:248`)|I.ui-qt,V6,V24
T31|x|tab ctx menu Reopen in Container ▸. http(s) only|V11,I.ui-qt
T32|x|shortcuts Ctrl+Shift+1…9,0 → new tab in container n|I.ui-qt,V24

### P5 session restore

id|status|task|cites
T33|x|Sessions DB `container_id` column + migration; restore into container; missing → drop per V18. TestSessionStore|I.sessions-db,V18

### P6 management page

id|status|task|cites
T34|x|about:containers + ContainersUI: list, create, edit (name/color/icon/isolated), reorder|I.webui,I.container-model
T35|x|per-container site list: view, remove, add host manually (#6048 ask). + per-container site permission decisions: view, revoke (Settings page lists default session only, V19)|I.webui,I.site-assignment,V12,V19
T36|x|page actions: clear data, delete w/ confirm dialog (shows open tab count)|V9,V15,I.webui

### P7 assignments

id|status|task|cites
T37|x|top-level navigation hook (CanonicalNavigable / Application): assigned host in other session → reopen per V11 + V24, w/ redirect chain guard + hop cap. tests: reopen, POST stays, redirect loop bounded|V12,V11,V10,V24,V16
T38|x|confirm page w/ opaque token: assigned / stay / no container + remember → never_ask. confirm URL ⊥ history, ⊥ session restore|I.confirm-page,V20,V24
T39|x|URL-bar container menu: "Always open this site in…" toggle|I.ui-qt,I.site-assignment
T40|-|redirect guard. merged into hook task above (guard must exist before first reopen)|V16
T41|x|isolate mode: isolated container + unassigned host → reopen in default. test|V12,V11,V24

### P8 should

id|status|task|cites
T42|x|hide/show container tabs: store URLs + pinned, reopen on show. test|V28,V11,V10,V24,I.hidden-tabs,I.ui-qt
T43|x|sort tabs by container (pinned stay first). test|V29,V10,V11,I.ui-qt
T44|x|move container tabs to new window. test|V30,V5,V10,V11,I.ui-qt
T55|x|tab moved to new window (`BrowserWindow::adopt_tab`) → session store forgets selected tab of both windows. failing test first, then fix|V32,V30

### P9 later (staged after parity)

id|status|task|cites
T45|x|per-container proxy: `Container.proxy` → RequestServer instances of that session (`HelperProcess.cpp:729`), WebRTC, about:containers field. #6048 ask. test|V31,V14,I.container-model,I.containers-json,I.webui
T46|x|WebExtension `contextualIdentities` + real `cookieStoreId` in cookies, tabs, windows; content scripts, webRequest, messages in container tabs. test|I.ext,V7,V22,V24,V25
T47|x|setting: pick container for every new tab. test|V33,V10,V13,V24,I.ui-qt,I.webui
T48|x|docs: `Documentation/Containers.md` (model, dirs, invariants)|-
T49|.|temporary containers (auto-delete on last tab close)|V9
T50|x|wildcard / subdomain assignments per V12 (#6048 ask): host_key parse + match, about:containers add, URL-bar item names covering rule. test|V12,V14,I.site-assignment,I.webui,I.ui-qt
T51|-|sync containers + assignments. dropped: no account system|-
T54|x|path prefix assignments per V12, after T50: `path` in model + JSON, match, IPC set/remove by (host_key, path), about:containers add, URL-bar item names covering rule. test|V12,V14,I.site-assignment,I.hub-ipc,I.webui,I.ui-qt
T56|.|extensions, rest of I.ext: `cookieStoreId` for `downloads.download`, site association API (setSiteAssociation, removeSiteAssociation, getSiteAssociation, querySiteAssociations, onSiteAssociationChanged). test|I.ext,V12,V21,V22

## §B bugs

id|date|cause|fix
B1|2026-12-21|remove container right after its tab w/ page closed → rejected: tab's WebContent proc exits async, its client holds session → finish_removal sees ref_count > 1; T20/T25 tests used ViewWithoutPage only|V9
B2|2026-12-22|queued Sites dialog close clears newly opened container selection → add site fails|V27
B3|2026-12-22|restored tab shows initial about:blank ∉ restored history → Replace navigation after canceled restore load finds no entry to replace, dropped silently → confirm page never shows|V20
B4|2026-12-23|tab moved to new empty window: window selects tab on insert, before session store hears of move → store takes tab for selected one of old window, then clears it → both windows restore w/ first tab|V32
