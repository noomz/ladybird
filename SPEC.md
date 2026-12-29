# SPEC: Ladybird containers (port of Firefox Multi-Account Containers)

Reference: LadybirdBrowser/ladybird#6048.

## How to maintain this file

The file has six sections, all required and in a fixed order: goal (§G, 1 to 3 short lines), constraints (§C: stack, upstream rules, non-goals), interfaces (§I), invariants (§V), tasks (§T) and bugs (§B). Write entries in plain English, with identifiers, paths and commands in code font. Refer to an entry as `V3` or `§V.3`, `T4` or `§T.4`, `B2` or `§B.2`, and `I.session-key`.

- **IDs are permanent.** Give a new entry the number after the highest one used. Never reuse or renumber an ID. If you drop an entry, keep its ID and mark it as dropped.
- **Interfaces** have the form `- I.<slug>: <what it is and its shape>`. The slug is lowercase, with `-` between words.
- **Invariants are testable.** Each one states behavior that a test can observe, and where it is checked. Say what must happen rather than what must not, where you can. You may name the test as `[test: <name or command>]`.
- **Tasks are rows of `id|status|task|cites`.** They have no leading or trailing pipes. Each phase is a block with a heading `### P<n> <name>` and this header. The status is `.` for to do, `~` for in progress, `x` for done, or `-` for dropped. Rows are in execution order. A task is one short unit of work that ends in a passing check. Its cites are the §V and §I entries that it depends on, separated by commas, or `-` for none.
- **Bugs are rows of `id|date|cause|fix`.** Only append to this table. The date is `YYYY-MM-DD`. The cause is the root cause in a few sentences at most. The fix is the invariant that now covers the bug, or `-` and a short note.
- **Open questions** start with "Open question:" and need an answer from the user.

To change a rule, edit it here before you change the code, and commit it alone as `amend §V.<n>: <what changed>`.

To do a task:

1. Take the first row with status `.` and read the entries that it cites.
2. If the task needs a rule that is missing or wrong, change the rule first.
3. Set the status to `~`, write the tests and the code, and run the tests.
4. Set the status to `x` once the check passes. Change nothing else in this file.
5. Commit as `T<n>: <task>` and name the cited invariants.

To record a bug, find the root cause, add a §B row, and add or amend the invariant that would have caught it.

To check the code against this file, go through §V and §I. For each entry, find its test and the code that it names, and report each difference. Then decide whether the code or the entry is wrong.

## §G goal

This is a Ladybird fork with containers for each tab. A container is a named, colored, persistent and isolated BrowsingSession. A user can mix accounts of the same site in one window. The goal is feature parity with Firefox Multi-Account Containers for MUST and SHOULD items. LATER items are staged.

## §C constraints

- This is a fork. Never open an upstream PR. Upstream accepts no PRs from non-maintainers (CONTRIBUTING.md:3-4). The branch is `containers`. Rebase it on upstream `master` often. The design may be shared on #6048 or Discord.
- Keep the fork easy to rebase. New code goes in new files (`Libraries/LibWebView/Container*.{h,cpp}`, `Libraries/LibWebView/WebUI/ContainersUI.cpp`, `UI/Qt/Container*.{h,cpp}`). Make only narrow changes in the hot files (`Libraries/LibWebView/Application.cpp`, `UI/Qt/TabBar.cpp`, each over 250 KiB).
- Containers build on the existing `WebView::BrowsingSession` (`Libraries/LibWebView/BrowsingSession.h`). It already owns cookies, WebStorage, IndexedDB, blobs, OPFS, HSTS, service workers, the service worker cache, permissions and certificate exceptions. A container is a persistent BrowsingSession. Add no new isolation keys inside LibWeb, unless the T13 audit (`is_private` comparisons and the global registries of LibWeb and LibWebView) finds a registry that a session cannot cover. In that case, amend this spec first.
- "No Container" is the existing ordinary session, with the existing `Ladybird` database and paths. Do not migrate current profiles.
- RequestServer and ImageDecoder already run per (session, site), so sockets, DNS and connection pools are isolated without more work (Documentation/ProcessArchitecture.md:32-33).
- The UI is `UI/Qt` only, which serves Linux and macOS. Do not add a separate AppKit UI.
- Containers share these, as in Firefox: history (HistoryStore), bookmarks, favicons (FaviconStore), the download list (DownloadStore), Settings.json, autocomplete, passkeys, which the system keeps for the whole browser (user decision 2026-12-29), and per-host zoom and force-dark (`Settings.cpp:1349-1404`).
- Extensions see the tabs, cookies, requests and documents of containers as they see those of the default session, each labelled with its store (I.ext), within the permissions they already have. Firefox does the same (user decision 2026-12-23). The private session stays hidden, unless the user allows an extension in private windows (V22).
- In shared-profile mode (`might_share_profile`, `Application.cpp:2782`), the IndexedDB and service worker stores of containers are memory-only, as they are for the default session.
- HSTS, permissions and certificate exceptions are isolated per container. This differs from Firefox on purpose. BrowsingSession already isolates them, and sharing them would let a site track the user across containers. Open question: an old wiki says that Firefox shares HSTS, which is unverified.
- Sync is dropped. Ladybird has no account or sync system (rg Libraries/LibWebView UI Services, 2026-12-17).
- Containers are off in private windows, as in Firefox.
- Code style: Documentation/CodingStyle.md, AK types, `NB:` comments. Strings follow the human language policy in CONTRIBUTING.md (American English, no contractions).
- Build and test commands (T1 and T2 are green, and the first build is slow because it compiles the vcpkg dependencies):
  - Build: `Meta/ladybird.py build`
  - LibWebView tests: `Meta/ladybird.py test TestLibWebView`
  - Qt UI tests: `Meta/ladybird.py test TestUIQt`
  - Rust tests: `Meta/ladybird.py test RustWorkspace` (the ctest names are RustWorkspace and RustWasmEngine, not libwebview_rust)
  - All tests: `Meta/ladybird.py test`
  - Always run tests through `Meta/ladybird.py test`, never through raw ctest. Raw ctest lacks `LADYBIRD_SOURCE_DIR`, so Wasm fails. LibWebAccessibilityBridgeMacLayer1 is skipped without PyObjC.
  - Baseline (T2): 122 pass, 1 skip, 0 fail (.planning/baseline.md).
- Use these tests as templates: `Tests/LibWebView/TestRequestServerClientSessions.cpp` (HeadlessApplication), `TestCookieJar.cpp`, `TestStorageJar.cpp`, `TestRequestServerDiskCaches.cpp`, `Tests/UI/Qt/TestNewPrivateWindow.cpp`, `TestSessionStore.cpp`, `TestTabBar.cpp`.
- Test names cite the invariant: `TEST_CASE(v2_cookie_isolated_between_containers)`.

## §I interfaces

- I.container-model: `WebView::Container { ContainerId id; String name; ContainerColor color; ContainerIcon icon; bool is_isolated; Optional<HTTP::Proxy> proxy; bool is_temporary; }`
  - `ContainerId` is a distinct type over a UUID string. It is stable across restarts.
  - `ContainerColor` is one of blue, turquoise, green, yellow, orange, red, pink, purple, toolbar (the MDN contextualIdentities palette).
  - `ContainerIcon` is one of fingerprint, briefcase, dollar, cart, circle, gift, vacation, food, fruit, pet, tree, chill, fence.
  - `proxy` (T45) is the JSON string `<scheme>://<host>:<port>`. The scheme is http, https, socks4, socks4a, socks5 or socks5h. The field is optional on read. If it is missing, the browser-wide proxy configuration applies, so older files stay valid. It is written only if it is set. V31 has the rules.
  - `is_temporary` (T49) is optional on read and written only if it is true, so older files stay valid. V34 has the rules.
  - The first run seeds Personal (blue, fingerprint), Work (orange, briefcase), Banking (green, dollar) and Shopping (pink, cart).
- I.containers-json: `<config>/Containers.json` holds `{ "version": 1, "containers": [Container…], "assignments": [SiteAssignment…], "pending_delete": [ContainerId…], "pending_clear": [ContainerId…], "pending_page_state": [ContainerId…] }`. The `proxy` of a container is optional (T45). The lock file is `Containers.json.lock`. The array order is the UI order. `pending_clear` is optional on read and always written. If it is missing, it is empty, so files from before T19 stay valid. The same holds for `pending_page_state` (V15).
- I.extension-origins: `<data>/Extensions/ContainerExtensionOrigins.json` holds `{ "version": 1, "complete": bool, "origins": ["moz-extension://<uuid>"…] }`, the origins of the extensions whose data a container may hold (T58). The lock file has `.lock` at the end. If the file is missing, malformed or not complete, nothing is known of the containers. V19 has the rules.
- I.site-assignment: `SiteAssignment { String host_key; Optional<String> path; ContainerId container; bool never_ask; }`
  - (host_key, path) identifies an assignment, so one host may have several rules that lead to different containers.
  - `path` (T54) is optional on read. If it is missing, the rule covers the whole host, so older files stay valid.
  - If `never_ask` is true, the site opens in the assigned container without the confirm page (neverAsk in Firefox). If it is false, the confirm page shows. The choice to stay is not persisted.
  - `host_key` is the lowercase IDNA host, with IPv6 in brackets. `:port` follows only if the port is not the default of the scheme (http 80, https 443). It may start with `*.`, which makes it a wildcard (T50). V12 has the rules.
- I.container-dir: `<data>/Containers/<id>/` holds `Ladybird.db`, `FileSystem/`, `ServiceWorkers/`, `Cache/` and `Permissions.json`.
- I.session-key: `WebView::SessionKey = Variant<DefaultSession, PrivateSession, ContainerId>`. It replaces `IsPrivate` wherever code chooses a session. `IsPrivate` stays as a derived query.
- I.app-api: `Application` has `containers()`, `create_container`, `update_container`, `remove_container`, `clear_container_data`, `session_for(SessionKey)`, `assignment_for(URL)`, `set_assignment` and `remove_assignment`. `remove_container` returns `Promise<RemoveContainerResult{Removed,Deferred}>`. It gives an error for an unknown ID, an open view or a read-only registry. The UI is notified of changes.
- I.hub-ipc: NewViewRequest in `Services/Hub/HubServer.ipc` and `app_open_*` in `HubClient.ipc` carry a SessionKey. Messages between UI and Hub list, create, update and delete containers, and report changes to the registry. A synchronous message creates a temporary container and returns it, so that the UI can open its tab at once. Another one removes a temporary container that is not in use (V34).
- I.webui: the `about:containers` page (`Base/res/ladybird/about-pages/containers.html`) and the `ContainersUI` handlers follow the register_interfaces pattern of `WebUI/SettingsUI.cpp`. The container editor has a Proxy field (T45). If the field is empty, the browser-wide configuration applies. A saved value is shown in its canonical form. The page has a checkbox "choose a container for each new tab" (V33), which is hidden in a private page.
- I.confirm-page: `about:container-confirm?token=<t>`
  - The token is single-use and opaque. It is bound to (view, session, target URL) and held in Application. The page URL never contains the raw target URL.
  - The choices are to open in the assigned container, to stay in the current one, or to open without a container.
  - The "remember" checkbox sets never_ask for the exact host of the target URL only. If an exact-host rule won, its never_ask is set. If a wildcard rule won, that rule does not change. Instead, a rule is added with the exact host_key of the target URL, the same container, the same path if there is one, and never_ask=true. Other subdomains still ask. [test: v12_v24_remembering_holds_for_that_host_only]
  - After "stay" or "without a container", the view that loads the target remembers (exact host_key of the target URL, assigned container) in memory, also when a wildcard or path rule matched. Later loads there do not ask again. This is not persisted, and it does not suppress a never_ask reopen.
- I.ui-qt: the Qt UI has these entry points.
  - **File > New Container Tab** is a submenu.
  - A long press or right-click on the new-tab button shows the container menu. A plain click does too if the setting is on (V33).
  - The link context menu has **Open Link in New Container Tab**, and the tab context menu has **Reopen in Container**. Both are submenus.
  - **New Tab to the Right** and **New Tab Below** in the tab context menu open the new tab in the container of the tab that was clicked, as in Firefox (V6).
  - The URL bar has a container label and "Always open this site in…". This item toggles only the exact whole-host rule. If the winning rule for the page is a wildcard or path rule to this container, the item is checked and disabled, and its text names the rule, as in "Opens in Work: github.com/opendream". Such rules are edited in about:containers.
  - Ctrl+Shift+1…9,0 opens a new tab in container n.
  - Container tabs have a color line.
  - The context menu of a container tab has `Hide <name> Tabs` and `Move <name> Tabs to New Window` (T44).
  - The New Container Tab menu lists `Show Hidden <name> Tabs (n)` below the containers (T42), then **Sort Tabs by Container** (T43). **New Temporary Container** (T49) follows the containers and opens a tab in a new one. It is disabled if the registry is read-only.
  - **Manage Containers…** (T61) is the last item of the New Container Tab menu and of the menu of the container label. It goes to the tab that shows about:containers, or opens one in the default session, so that the page outlives the container it is asked to delete.
  - The Task Manager lists a site once per session, also when several sessions have it open (T57). The row of a container has the name of the container after the site, as in `example.com (Work)`, in the way that a private one has `(Private)`. A process of a container that belongs to no site has the name too. If the UI does not know the container, the row says `(Container)` and stays apart. [test: v7_sites_group_processes_by_session, v7_process_snapshots_name_the_session]
- I.sessions-db: in the Sessions database of `UI/Qt/SessionStore`, the tab row gains a nullable `container_id`. The restored tab has `RestoredSessionTab.container_id: Optional<ContainerId>`.
- I.hidden-tabs: `UI/Qt/HiddenContainerTabs` keeps rows of (container_id, url, pinned) in the order of hiding. They are in the Sessions database under a store name of their own, `HiddenContainerTabs`, so its version count does not collide with the upstream `Sessions` versions. If the SessionStore is not persistent, the rows are in memory only.
- I.download: `WebView::Download` carries a SessionKey. `FileDownloader` finds the RequestServer by session, not by IsPrivate (`FileDownloader.cpp:252,641`, `.h:66,104-132`).
  - DownloadStore (default database, upstream schema) persists and restores downloads of DefaultSession only. Container and private downloads are not persisted. A `container_id` column would need a DownloadStore schema v5 owned by the fork. It would collide with an upstream v5 on rebase (§C), and an upstream build would veto the profile (V13).
  - As a result, a paused or in-progress container download does not survive a restart, and its temporary file is swept as an orphan. LATER: a side table or file owned by the fork and keyed by download ID.
- I.ext: WebExtension `contextualIdentities` and `cookieStoreId` (`Libraries/LibWebView/Rust/src/web_extensions/`) behave as in `ext-contextualIdentities.js`, `ext-cookies.js` and `ext-tabs-base.js` of Firefox.
  - The store ID is `firefox-default` for the default session, `firefox-private` for the private one, and `firefox-container-<n>` for a container. Here n is the first 48 bits of the ContainerId UUID as a decimal number. These bits are all random in v4 and exact in a JS number. The ID is therefore stable across restarts and needs no field in Containers.json. To resolve an ID, scan `Application::containers()`.
  - `contextualIdentities` has its own permission, which shows no prompt. It has get, query, getSupportedColors, getSupportedIcons, create, update, move, remove, onCreated, onUpdated and onRemoved. remove deletes the container and its data without asking the user, as in Firefox (user decision 2026-12-24). An identity has name, icon, iconUrl, color, colorCode and cookieStoreId.
  - In `cookies.*`, `storeId` picks the cookie jar. A missing one means the default store, or the private store for a page of an allowed extension in a private window (V22). `getAllCookieStores` returns the stores of open tabs with their tab IDs. `onChanged` covers every store that is not private, and the private one for an allowed extension. A page in a private window cannot name the store of a container, and a page in a container tab cannot name the private one. To open a window or start a download in `firefox-private`, the call must also set `incognito`, as in Firefox.
  - `tabs.Tab.cookieStoreId` is the real store. `tabs.query` filters by it (a string or a list). `tabs.create` and `windows.create` open in it, and require the `cookies` permission for this. Without one, `tabs.create` with `openerTabId` opens in the store of the opener (V6), and otherwise in the default one. `tabs.duplicate` keeps the store.
  - In `contentScripts.register` and `userScripts.register`, `cookieStoreId` (a string or a list) limits the script to those stores. An unknown store gives an error. webRequest details and `sessions.getRecentlyClosed` tabs carry `cookieStoreId`. The extension popup of a container tab and the extension sidebar over one run in the default session, as the background page does. A page that a popup or sidebar opens gets the session of that popup or sidebar. `identity.launchWebAuthFlow` signs in with the default session, because its call cannot name a store.
  - `downloads.download` takes `cookieStoreId`, which requires the `cookies` permission. An unknown store gives an error and is never ignored. The download then belongs to that session (V21). A DownloadItem carries `cookieStoreId`, and `downloads.search` and `erase` filter by it.
  - The site association API of `contextualIdentities` has setSiteAssociation, removeSiteAssociation, getSiteAssociation, querySiteAssociations and onSiteAssociationChanged. A SiteAssociation is `{ site, cookieStoreId, includeSubdomains }`. `site` is a host without port, path or wildcard, in lowercase ASCII. V35 has the rules.

## §V invariants

V1: All on-disk state that a container session owns is under `<data>/Containers/<id>/` (database, FileSystem, ServiceWorkers, Cache, Permissions.json). This covers the stores of BrowsingSession, not the shared list in §C. A container session never writes the default `Ladybird` database. [test: v1_container_state_under_container_dir]

V2: Data set or sent in session A is not visible in session B, for any two different sessions among default, private and each container. This covers cookies, cookie-change notices, localStorage, sessionStorage, IndexedDB, OPFS, service workers, Cache API, HSTS, permissions, certificate exceptions, HTTP credentials and BroadcastChannel messages. [test: TestContainerIsolation]
- The test has a positive control in the same session for each kind (for sessionStorage, in the same top-level traversable) and a negative check for each pair of sessions.
- It also checks the persistent kinds in the default session and containers after a restart. It has no restart check for the private session, sessionStorage or messages.

V3: The disk cache path of a RequestServer follows from its session.
- The private session has no disk cache (unchanged, `RequestServerManager.cpp:165`) and makes no persistent private write.
- Every other RequestServer instance derives its cache path from (SessionKey, site). This includes the `browser_instance` without a site and its fallbacks (`RequestServerManager.cpp:105,124,151`).
- Two sessions have distinct paths. The cache of a container is in the container directory.
- The logic that keeps or sweeps caches (`:165,321,471`) is keyed by session, not by IsPrivate. [test: TestRequestServerDiskCaches v3_*]

V4: The spare WebContent process is for the default session only. A container or private tab never takes it. [test: v4_container_tab_skips_spare]

V5: For every view, `&view.session() == &client.session()`. This compares identity, not just privacy. A VERIFY checks it beside the privacy check at `ViewImplementation.cpp:4214`. [test: v5_container_popup_passes_session_verify]

V6: A new view that comes from a page or the app has the same SessionKey as its opener, parent or source, unless a higher rule of V24 picks another. [test: v6_*]
- This covers window.open, target=_blank, a link opened in a new tab or window, a child frame process, Hub `initial_state_for_related_view`, a notification click, and `open_blank_new_tab` from a container tab. It also covers several tabs opened at once from a container tab: every link of a drop, a bookmark folder, and several selected bookmarks.
- It also covers **New Tab to the Right** and **New Tab Below** in the context menu of a container tab, whichever tab is selected, as in Firefox (user decision 2026-12-29). The new tab is an explicit pick (V24), as one from **New Container Tab** is.
- A tab that an extension opens with `openerTabId` and no `cookieStoreId` has the SessionKey of that opener, also if it is discarded or has no URL, as in Firefox (user decision 2026-12-29). An opener that a tab gets later does not change its session.
- Child frames and popups with an opener always have the same SessionKey. V24 does not override this.

V7: Process and peer lookups are keyed by session, not by IsPrivate alone. This covers `WebContentClient::process_hosting_extension` and the BroadcastChannel and worker filters (`WorkerAgentManager.cpp:604,612`). [test: v7_*]

V8: A ContainerId is generated once and is stable across restarts. The ID of a deleted container is never reused.

V9: Removing a container follows a fixed order and is idempotent. [test: v9_*, v9_malformed_registry_never_sweeps]
- The steps have this order:
  1. The UI closes the tabs of the container, loaded or not. The confirmation counts the unloaded ones too. Whatever may stop the removal, such as a running download that the user wants to keep, is asked before any tab closes. If one stays open, removal gives an error and does not mark the container.
  2. Add the ID to `pending_delete` and persist it, under the V14 lock.
  3. End the session workers that have no owners, service workers included.
  4. Wait, for a bounded time, until every WebContent process of the session has exited.
  5. Clear and retire the RequestServers of the session.
  6. Call `IndexedDBRegistry::remove_session`.
  7. Drop the session.
  8. Delete the directory.
  9. Drop the assignments, the container entry and the `pending_delete` ID, and persist.
- No process reopens a file under the removed directory. The removed session must be freed before the directory is deleted, with no reference left that holds its database. Dormant cache entries under the directory are dropped.
- The wait in step 4 is needed because the process of a closed tab exits asynchronously, and its client holds the session until then. If the time runs out and the session is still held, the result is Deferred, not an error. The next exclusive start then deletes the directory. [test: v9_remove_container_after_its_tab_with_a_page_closes]
- The UI deletes every stored tab of a container that is gone, closed ones included, from its session store as soon as it hears of the removal. A start does the same for what is left. With a read-only registry (V14) it deletes none.
- Removal does not end ImageDecoder processes. Each one ends with its last client process.
- In shared-profile mode, removal marks the ID in `pending_delete`. The next start with an exclusive profile deletes the directory.
- Restore and `session_for` reject IDs in `pending_delete`. `Application::containers()` does not list them, so the UI shows the container as removed at once. If the result is Deferred, the UI says that removal finishes on the next start.
- A startup sweep finishes what a crash interrupted. It deletes `<data>/Containers/<id>/` for each ID that is not in `containers` or is in `pending_delete`. It holds `Containers.json.lock` while it reads the file again, classifies and deletes.
- The sweep runs only after Containers.json was loaded and parsed without error. If the file is missing or malformed, nothing is swept or deleted. If the sweep reads again and finds no file, it aborts and does not fall back to the state in memory. It never touches entries of `<data>/Containers/` whose names are not UUIDs.
- If the file is missing but `<data>/Containers/` has directories with UUID names, the load recovers them under the lock, before any seeding. It rebuilds entries from those directories, sorted by ID ("Recovered 1" and so on), keeps their IDs, persists them, and does not seed.

V10: A private window has no container menus, no container sessions and no assignment redirects.

V11: Changing the container of a page opens its URL in a new view on the target session and closes the old view. A live page, process or history never moves across sessions.

V12: An assignment matches on the host of the top-level navigation URL. The most specific rule wins. [test: v12_*]
- **Host.** A rule has an exact host_key or a wildcard `*.<base>`. A wildcard matches the base itself and every subdomain at any depth, on a label boundary (`*.example.com` does not match `badexample.com`). The port must be equal, as for an exact rule. An exact rule beats a wildcard, and a longer base beats a shorter one.
- **Wildcard base (T50).** The base must be a domain that has a registrable domain by the public suffix list. `*.com`, `*.co.uk`, `*.github.io` and IP addresses are rejected on add. If the base of a stored wildcard later becomes a public suffix, the rule matches nothing, but the registry does not count as malformed (V14). `*` is allowed only as the whole first label. There is no regex.
- **Path (T54).** A rule may have a path prefix. `github.com/opendream` matches `/opendream` and `/opendream/…`. It matches whole segments only, so not `/opendream-labs`. It is case-sensitive and ignores the query and fragment. A trailing `/` is dropped on store, and `/` alone means no path.
- **Order.** Host specificity comes first, then the longest path, then no path.
- **Path rules and documents.** A path rule acts on navigations that load a document. A same-document URL change (pushState, fragment) does not reopen the tab.
- **Staying on the host of a path rule.** A tab stays in container C if C has a path rule on the target host (same port) and the target matches no path rule. This beats a whole-host or wildcard assignment and isolate mode (V24). The reason is that sign-in pages (`github.com/login`) are outside the path. [test: v12_path_container_keeps_rest_of_its_host]
- **Methods.** Only GET and HEAD navigations reopen. A POST, or a 307 or 308 with a body, stays in the current session, so that a body is never replayed across sessions. Subframes and URLs that are not http(s) never reopen.

V13: The disk layout and behavior of the default session do not change. An existing profile opens, and all pre-existing tests stay green.

V14: Every change to Containers.json takes `Containers.json.lock`, reads the file again, applies the change, writes a temporary file, renames it and releases the lock. Two instances on one profile never lose an update.
- The file is parsed at the boundary. If it is malformed, log this, leave the file untouched, and run read-only with the seed containers in memory. Do not crash. Until the file is fixed, nothing is persisted or swept, and creating, changing and removing containers is disabled.
- The seed IDs of a read-only registry are fresh on each run, so their sessions must be memory-only. They use stores like those of the private session, create no `<data>/Containers/<id>/` and write nothing to disk. Otherwise the next good start would sweep that data. [test: v14_read_only_registry_sessions_touch_no_disk]

V15: `clear_container_data(id)` wipes the data of a container and keeps its entry and assignments. [test: v15_*]
- An ID that is unknown or in `pending_delete` gives an error. An open view (tab) of the container gives an error and nothing is cleared. The UI closes the tabs first, loaded or not (T25, T35). An unloaded tab keeps its sessionStorage in the browser, so it must not survive the clear.
- Writers are terminated first. Nothing that a closing page still writes reaches the cleared stores.
- A clear is reported as done only if it is complete. Once the processes of the container have exited, the Hub asks the UI to drop the page state of its stored tabs and waits for the answer. Right before the wipe it checks again that no view and no process of the container is left. If a process does not end in time, a tab opened meanwhile, the page state could not be dropped, or the disk cache could not be deleted, the clear gives an error that the UI shows, and the user can try again. No wait is without a limit, except for a question that the user has not answered.
- The ID is in `pending_clear` from before the first tab closes until the clear has ended, whichever way. If the browser quits or crashes in between, the next exclusive start finishes it. A clear that is done always takes the ID out, whoever added it. One that gives an error takes out only what it added. Each request adds an entry of its own, and one that is left for the next start adds another at that moment, as a browser that started meanwhile may have finished the first. So an ID can be in the list several times, and a clear that fails leaves the entry that another browser added meanwhile. A start clears such a container once. [test: v15_each_request_to_clear_has_a_mark_of_its_own, v15_clear_that_fails_keeps_the_mark_that_another_browser_made_meanwhile]
- Only one clear or removal of a container runs at a time. A second one gives an error.
- A tab of the container can still be reopened after the clear, but only with its URLs. Everything else that a page or a site could recognize the user by is dropped, also for tabs that were closed before the clear: `history.state`, the state, keys and IDs of the Navigation API, `window.name`, `srcdoc` text, scroll positions, form data and sessionStorage. Session workers without owners are removed. The RequestServers of the session clear their own disk cache and are then retired.
- The wipe is in place, and the session object is kept (V5 identity, never a second session for one ID). It covers cookies, localStorage, IndexedDB, OPFS, service worker registrations, Cache API, HSTS, permission decisions with Permissions.json, certificate exceptions and rejections, HTTP credentials, and the dormant disk cache directories of the session.
- For a dormant container whose directory exists, load the session and wipe it, as in V19. If there is no directory and no live session, do nothing and create no directory.
- In shared-profile mode, add the ID to `pending_clear` under the V14 lock and do not wipe now. The result is Deferred, and the UI says so. The next exclusive start finishes the work before any container session loads. Under the lock, it reads the file again, deletes `<data>/Containers/<id>/` for each ID that is in `pending_clear` and in `containers` but not in `pending_delete`, and persists. Each ID whose directory is deleted moves from `pending_clear` to `pending_page_state`. One that fails stays and does not hold up the others. If the registry is malformed, it does none of this, as for the V9 sweep.
- The UI drops the page state of each container in `pending_page_state` before it restores a tab, and then tells the Hub, which takes the ID out. If the drop fails, or the browser has no UI, the ID stays for the next start. Nothing else is deleted because of this list.
- With a read-only registry, the session is memory-only. It is wiped in place, without `pending_clear`.
- If the file becomes unreadable during a run, a container that has a directory but no session on disk cannot be cleared, also if it got a memory-only session since then. The clear gives an error. So does one that is done but cannot take its ID out of `pending_clear`, as the next good start would clear the container again. [test: v15_clear_gives_an_error_for_data_that_cannot_be_loaded_since_the_registry_became_read_only]
- Removing a container (T20) drops its ID from `pending_clear` and `pending_page_state`.

V16: The redirect guard is keyed by the ID of the navigation chain, not by view. The ID is carried across a V11 reopen. A chain has at most 1 reopen per target container and at most 5 reopens in total. After that, the page stays where it is. [test: v16_redirect_loop_bounded]

V17: Every container tab has a tab color line and a URL-bar label with the name and icon. A default tab has neither.

V18: A restored container tab reopens in the same container. Its load then follows V24 like any other. If the site is assigned elsewhere, it reopens there or shows the confirm page (V20). If the container is isolated and the site is unassigned, it goes to the default session. If the container is gone or in `pending_delete`, the tab is dropped and never reopened in another session. With a read-only registry (V14) the containers of the stored tabs are unknown, so these tabs are not restored, but they stay stored and come back once the file is fixed. Clearing the history deletes them too: a closed one by the time it was closed, and a window that waits as if it was closed when this run started, as for a window that a crash left. [test: v14_v18_*]

V19: Code that loops over "default and private" sessions must iterate over all live sessions, containers included. [test: v19_container_session_follows_global_permission_defaults, v19_clear_browsing_data_reaches_container_sessions, v19_permission_expiry_runs_in_container_sessions]
- This covers the site-data part of `clear_browsing_data`, the site clear for forgotten extensions (`clear_site_data_of_forgotten_extensions` and `clear_cache_of_site` per session), and permission expiry (the schedule and `run_expiry`).
- The site clear for a removed extension, also the one at startup, covers dormant containers in the same way as the next rule. The startup scan loads a dormant container only if there is a removed extension whose data may be left, so an ordinary start loads none. [test: v19_ordinary_start_loads_no_dormant_container, v19_start_clears_what_a_listed_extension_left_in_dormant_containers]
  - The list of I.extension-origins tells this. An extension is added to it as it loads, before any page of it runs. The scan loads the containers if the list is not complete, or if it has an origin that no extension of the profile has any more.
  - The list becomes complete once a scan has read every container. An origin leaves the list only if a later scan finds no data of it, so a deletion that failed or was cut short is tried again. A scan that could not see all data of every container changes nothing in the list. That is so if a store is in memory instead of on disk, or if it gives an error. [test: v19_loading_containers_tells_whether_all_of_their_data_is_seen]
- The site data of `clear_browsing_data` and the size estimate (`estimate_browsing_data_size_accessed_since`) also cover dormant containers. If an ID is in `containers` and not in `pending_delete`, and `<data>/Containers/<id>/` exists, load its session. Never create the directory. RequestServerManager `clear_cache` already reaches the caches of dormant containers in the same way.
- `clear_browsing_data` gives an error if the site data of a container on disk could not be reached, as when Containers.json cannot be read. It clears everything else first, and the settings page tells the user. If the database is disabled, nothing on disk belongs to the run, and there is no error. Nor is there one for the IndexedDB and service worker data that a browser that may share the profile never opens, as for the default session. [test: v19_clear_browsing_data_gives_an_error_for_containers_out_of_reach]
- The size estimate does not include the private session (unchanged).
- Global permission defaults (`update_permission_defaults`, which calls `set_global_default`) and the OS denial of geolocation (`set_os_denies_geolocation`) apply to every live container session, at creation and on each change. The private session follows the default through its ordinary link (unchanged).
- The site-permission views of SettingsUI stay on the default session only ("No Container"). The site permissions of containers are on about:containers (T35).
- `Application::clear_storage` of DevTools already works per `view.session()`.

V20: When an assigned site reopens, the URL of the confirm page never enters history. HistoryStore, the saved tab snapshot and the saved tab URL hold the target URL instead. A restored tab with an assigned entry asks again with a new token, and its history length is kept. [test: v20_*]

V21: A download from session S (start, retry or resume) uses only the RequestServers and cookies of S. [test: v21_download_uses_container_cookies]

V22: An extension never observes the private session, unless the user allows that extension in private windows (user decision 2026-12-24, as upstream does). This is off by default for each extension. It covers tabs, cookies, downloads, webRequest, webNavigation, messages and content scripts. [test: v22_*]
- What an allowed extension sees of the private session carries the store ID `firefox-private`, never `firefox-default` or that of a container.
- Allowing an extension there changes nothing about containers. No container exists in a private window.
- Container data that an extension sees always carries the store ID of its container, never `firefox-default`. A cookie call without `storeId` never reads or changes the cookie jar of a container.
- For an unknown store, `cookies.get`, `getAll` and `remove` find nothing, `set` gives an error, and a tab call gives an error.
- Reading the cookies of a dormant container does not create its directory.
- A script registered for `firefox-default` only does not run in a container.

V23: In shared-profile mode, the IndexedDB and service worker stores of containers are memory-only, as for the default session (`Application.cpp:2808,2811`).

V24: A new top-level load takes its session from the first of these rules that applies. [test: v24_*]
  1. An explicit pick: a menu, a shortcut, the confirm page, or an extension that names `cookieStoreId`.
  2. An assignment. It opens directly if never_ask is set, and shows the confirm page otherwise.
  3. Isolate mode.
  4. Inheritance from the opener (V6).
  5. The default session.
- The tab that `identity.launchWebAuthFlow` opens for a sign-in stays in the default session until it closes, whatever sites it passes through (user decision 2026-12-24). Rules 2 and 3 do not apply to it, because in another tab the extension would never get its answer. Other tabs, also those that the sign-in page opens without an opener, follow the rules. [test: v24_sign_in_tab_of_an_extension_stays]
- An answer on the confirm page holds for its tab until the tab closes or the assignment changes (I.confirm-page).
- The opener that an extension names with `openerTabId` is rule 4 and not an explicit pick, so rules 2 and 3 come first.
- Going back or forward to a page that has to load follows the rules too, by button or by script, also in a restored or duplicated tab. The confirm page takes the place of that page in the history, so Back and Forward lead where they did before. If the page opens in another session and the view stays, as a window that an extension opened does, the view still shows the page it had, and its history is at that page. [test: v20_v24_going_back_to_an_assigned_site_asks_in_its_place_in_the_history, v24_going_back_to_a_site_that_does_not_ask_reopens_it_and_leaves_the_page, v24_going_back_twice_at_once_passes_an_assigned_site, v24_leaving_a_page_for_an_assigned_site_asks_once_whether_to_leave, v11_v24_going_back_to_an_assigned_site_replaces_the_tab_but_no_extension_window, v11_v24_extension_window_returns_to_the_page_it_had_after_the_question]

V25: Every filter or lookup across clients (`client.is_private() ==/!=`, `view.is_private() !=`) compares session identity. `is_private()` stays only for privacy policy (UI, extension gating). The allow-list in `Meta/check-session-filters.py` enforces this and runs with the tests. [test: check_session_filters]
- There is one exception, for extension documents and their messages, ports and events. For these, the default session and the containers are one group. The private session is apart, and belongs to the group only for an extension that the user allows there (V22). The background page lives in the default session, and a content script in a container tab must reach it. The test for the group is whether this extension may run in both sessions.

V26: `session_for(ContainerId)` gives an error for an ID that is unknown or in `pending_delete`. It must check the ID before any `create_persistent_session` call, because that factory, `Database::create` and `FileSystemStore::create` make missing directories. It never creates a directory for such an ID and never falls back to the default session. Callers (download retry, restore, IPC) pass the error on. [test: v26_retry_after_delete_fails_closed]

V27: If the about:containers dialog is reopened for container B before the queued close event of container A arrives, B stays selected and actions target B. [test: v27_reopen_sites_before_close_event]

V28: Hiding container C in window W stores the URL and pinned state of each tab of C in W, then closes these tabs. [test: v28_*]
- The tabs are not kept for Reopen Closed Tab, and no beforeunload prompt shows, as in a V11 reopen. Other windows are not touched. If the store fails, no tab closes.
- A confirm page tab is stored with its target URL (V20). Blank tabs and new-tab-page tabs close and are not stored. A tab that is not loaded stays not loaded.
- If all tabs of W are in C, a new default tab opens first, so W stays.
- Showing C reopens all its stored tabs, from any window, at the end of the chosen window and in stored order. Session C counts as an explicit pick (V24). Pinned tabs are pinned again. Unpinned tabs wait to load. The rows are dropped only after the tabs open, so a crash can duplicate tabs but never lose them.
- Hidden tabs survive a restart with any restore setting for launch. `clear_browsing_data` and clearing the container data keep them, as they keep open tabs.
- If a container is gone, its rows are dropped. This does not happen while the registry is read-only, because the seed IDs are fresh and all rows would be wiped.
- History, scroll position and form data are not kept.
- A private window has neither menu item (V10).

V29: Sorting tabs by container in window W keeps pinned tabs first, sorted among themselves. Unpinned tabs follow. [test: v29_*]
- In each group, tabs without a container come first, then containers in list order (the UI order, not the ID order), then containers that are not in the list. Tabs of the same container keep their order.
- Only W is sorted, as hiding covers only one window (V28). This differs from Firefox on purpose, which sorts all windows.
- The current tab stays current. A tab that is not loaded stays not loaded. No tab changes its session or page (V11).
- Extensions are told of every moved tab in 1 report. The new order is saved with the session.
- The menu item shows only if the sort would move a tab. A private window has no such item (V10).

V30: Moving the tabs of container C from window W to a new window moves all tabs of C in W, and none from other windows. [test: v30_*]
- The move is live. The view, session and history stay the same, with no reload and no beforeunload prompt. V11 allows this because the session does not change, and V5 holds.
- The order is kept, and pinned tabs stay pinned.
- The new window selects the current tab of W if it moves, or else the tab whose menu was used.
- If the current tab of W moves, W first selects the nearest tab that stays, so that no tab that is about to move gets loaded. A tab that is not loaded stays not loaded, unless it is selected.
- The tabs are not kept for Reopen Closed Tab. The tab order of both windows is saved with the session, so it survives a restart.
- The menu item does not show if all tabs of W are in C, because the move would change nothing. A default tab and a private window (V10) have no such item.

V31: If a container has a proxy, all its new http(s) and ws(s) connections go through that proxy, from every RequestServer of its session (with a site, without a site, or relaunched after a crash). [test: v31_*]
- The proxy replaces the browser-wide proxy configuration from the environment, and `no_proxy` from the environment does not apply. A container without a proxy uses the browser-wide configuration, unchanged. Other sessions are not affected. The browser-wide PAC option is unchanged.
- Loopback hosts are the exception, as upstream does for every proxy (user decision 2026-12-28): `localhost`, names that end in `.localhost`, 127.0.0.0/8 and [::1] connect directly. Such a connection never leaves the computer, and a proxy would take the host to mean itself.
- If the proxy is unreachable, the load fails. It never falls back to a direct connection.
- WebRTC of that session has no network access, by the same rule as for a browser-wide proxy (`HelperProcess.cpp:470`).
- `dns.resolve` gives an error to an extension page in that container, as in private browsing, because the browser looks up names for extensions in the default session (user decision 2026-12-29). In a container without a proxy, and in the default session, it works. [test: v31_extension_page_resolves_no_names_in_a_container_with_a_proxy]
- When the proxy changes, the live RequestServers of the session are told at once, and running WebRTC helpers of the session are ended. This includes a change by another instance that a V14 read finds. An open WebSocket and a request in flight keep the old route. A session whose ID is not in the registry keeps its proxy.
- A stored value must parse, serialize and parse again to the same proxy. Otherwise it is rejected on add, so that no write produces a file that the next read calls malformed. If a value is malformed on read, V14 applies and a live session keeps its proxy. The seed containers of a malformed start have no proxy (new IDs, memory-only), so they connect as the browser-wide configuration says.
- User information (`user:pass@`) is rejected. The password would be in plain text in Containers.json, and RequestServer does not answer a 407.
- A "Recovered n" container (V9) has no proxy.
- The tunnel for a passkey by phone (`HybridSession`) uses the session of the tab that asks.
- V31 does not cover search suggestions for text typed in the address bar of a container tab. They use the default session, because autocomplete is shared (§C), and so do not use the container proxy.

V32: When a tab moves from window W to window X, the selected tab that the session store has for W and for X is the tab that each window shows as current. A restart then selects the same tabs. This holds if X is new or already has tabs, and for a move by menu, by drag or by V30. The store must hear of the move before X inserts the tab, because an empty X selects a tab on insert. [test: v32_*, v30_container_tabs_move_live_to_a_new_window]

V33: The setting `chooseContainerForNewTab` makes the new-tab button ask for a container, as "Select a container for each new tab" does in Firefox. [test: v33_*]
- It is a bool in Settings.json and is off by default. A value that is not a bool counts as off. Its checkbox is on about:containers.
- If it is off, a click on the new-tab button opens a default tab, unchanged.
- If it is on, a click shows the container menu, and no tab opens until the user picks. The menu starts with No Container, which means the default session. Each pick is explicit (V24). If the user dismisses the menu, no tab opens.
- In a private window (V10), or with 0 containers, a click opens a tab as before.
- Ctrl+T, **File > New Tab** and the new tab items of the tab context menu are not affected, as in Firefox.
- A change applies to open windows at once. A read-only Containers.json does not block the setting.

V34: A temporary container is removed, with its data, once it is unused. [test: v34_*]
- It is an ordinary container with `is_temporary` set. It is listed after the others, and every other rule applies to it. Its name is "Temporary n" with the lowest free n, and its color follows from n. An edit keeps the flag.
- It is in use while any of these exists: a tab of it in any window, loaded or not; a hidden tab of it (V28); a tab of it that a start after a crash did not restore, but that the user may still restore, until the next start; an active download of it, which a removal would end, also one that still waits for its response.
- The check runs after a tab of the container is destroyed, and not before, because removal fails while the view exists (V9). It runs again when a download ends, when a window opens, and when another view of the container is destroyed, such as a Picture-in-Picture window that outlives its tab. If the Hub refuses for another reason, the container stays until one of these happens or until the next start. Only a container that lost a tab in this run is checked, so a new one that has no tab yet stays.
- A quit, a restart or a signal is not a close. Nor is closing the last ordinary window, because the session store counts it as left open until another window opens. The tabs come back in the container if the session is restored (V18).
- After the windows of a start are restored, every temporary container that is not in use is removed. This does not run after an unclean exit, because the user may still restore the tabs, or if the session store is not persistent, because it then does not know them.
- Removal follows V9 and closes no tab. If a view of the container exists, nothing is removed. In shared-profile mode nothing is removed or marked, because another browser may have tabs of the container. The next exclusive start removes it. As for V9, an exclusive browser cannot tell that a headless or WebDriver browser uses the same profile at that time.
- The last tab of the container cannot be reopened with Reopen Closed Tab (V18). An ordinary container is never removed by this rule. With a read-only registry (V14), no temporary container can be created.

V35: Extensions read and change assignments as site associations, one for each host (I.ext). [test: v35_*]
- **Mapping.** An association comes from the rules of a host that have no path and no port. An exact rule gives `includeSubdomains` false. A wildcard `*.<host>` gives true, because it covers the host too (V12). If both rules exist and lead to the same container, they are one association with true. If they lead to different containers, both are listed.
- **Path, port and IPv6 rules.** An association cannot express them. The API never lists, reports, changes or removes them. The same holds for a stored wildcard whose base became a public suffix, because it matches nothing (V12).
- **Set.** With `includeSubdomains` true, only the wildcard rule of the host remains, and with false only the exact one. If it is omitted, an existing association keeps its value and a new one gets false. If the two rules lead to different containers, only the exact one changes. All of this is one change to the registry (V14).
- **Asking first.** A rule that the call adds or moves to another container has never_ask set, because the API promises that the site loads there. A rule that already leads to that container keeps its never_ask.
- **No change.** If the host already has the association that the call asks for, all its rules stay, there is no write and no event. This also holds if an exact and a wildcard rule make up the association, as after "remember" on the confirm page (I.confirm-page).
- **Remove.** Both rules of the host go. If there is none, the call succeeds and changes nothing.
- **Get.** It returns the association that a load of the host follows by V12, without path, port and IPv6 rules, or null. `site` is then the host of the winning rule, which may be a parent domain.
- **Errors.** A `site` with a port, path, wildcard, user or brackets is invalid, and so is one longer than a DNS name (253 characters). `includeSubdomains` is refused for an IP address and a public suffix. An unknown store and a read-only registry give an error.
- **Event.** onSiteAssociationChanged fires once for each host whose associations changed, whoever changed them. It carries the association, or only `site` if there is none left. If the exact and the wildcard rule lead to different containers, it carries the exact one. A change to never_ask alone fires nothing. These events come after onCreated and before onRemoved, so an extension always knows the container that they name.
- **Difference from Firefox.** An association covers only the default ports of http and https (V12). Firefox ignores the port.

## §T tasks

### P0 baseline

id|status|task|cites
T1|x|Get the baseline build `Meta/ladybird.py build` green on branch `containers`. Record the wall time in .planning/baseline.md|-
T2|x|Run the baseline tests: TestLibWebView, TestUIQt, Rust suites. Confirm the ctest name of the Rust tests, then amend §C. Record failures that already exist|V13

### P1 domain model

id|status|task|cites
T3|x|`ContainerId`, `ContainerColor`, `ContainerIcon`, `Container` and their JSON round trip. TestContainerModel|I.container-model,V8
T4|x|`ContainerRegistry`: load and save Containers.json, create, update, delete, reorder, lock with re-read and atomic write, read-only mode for a malformed file, default seed|I.containers-json,V8,V14
T5|x|SiteAssignment in the registry: normalize host_key (default port of the scheme, case, IDNA, IPv6), set, remove, look up, never_ask|I.site-assignment,V12

### P2 sessions

id|status|task|cites
T6|x|Extract the store setup (`Application.cpp:2695` and `:2730-2850`) into `create_persistent_session(paths, extra_migrators)`. These stay in the caller: DownloadStore creation (`:2820-2830`), `m_persists_sessions` (`:2825`), extension cookie hook (`:2834`). DownloadStore migration (`:2742,2757`) stays in the check, apply and veto of the default database through extra_migrators. Container databases pass none. No behavior change. Test: a newer DownloadStore schema still vetoes the default database. TestLibWebView is green|V13
T7|x|Apply the migration veto per database (`Application.cpp:2746-2778`) and the `might_share_profile` guards of the factory to each container database. Test|V13,V23
T8|x|`SessionKey`. Application owns the container sessions (map from ContainerId to session), and `session_for(SessionKey)` creates them lazily from the container directory|I.session-key,I.container-dir,V1,V14,V26
T9|x|TestContainerIsolation at store level: cookies, WebStorage, IndexedDB, OPFS, HSTS, permissions. Positive control, negative check per pair, restart|V2
T10|x|Cache path: key both branches of `RequestServerManager.cpp:151`, and `:165`, `:321`, `:421`, `:471`, by SessionKey. The container cache is in the container directory. Extend TestRequestServerDiskCaches|V3,V1
T11|x|`session_for_new_view` and the ViewImplementation constructor (`ViewImplementation.cpp:134`) take a SessionKey|I.session-key,V5
T12|x|`open_page_for_new_tab` (`ViewImplementation.cpp:4208`, `Application.cpp:2548-2562`), child frame launch (`Application.cpp:2571-2575`) and `request_server_client` (`Application.cpp:396`) take a SessionKey|V6
T13|x|`Meta/check-session-filters.py`: list every `is_private()` comparison in Libraries/LibWebView and Services. Allow-list the policy uses, and list current violations in a `pending_T14` section (worker reuse, cookie notice, BroadcastChannel, extension lookups). Fail on any comparison that is not listed. Also list the global registries of LibWeb and LibWebView without a session key in .planning/registry-audit.md. Run it with the tests, green|V25
T14|x|Change the filters in `pending_T14` to session identity and empty that section: `WorkerAgentManager.cpp:264,604,612`, `CookieJar.cpp:878`, `WebContentClient.cpp:369`, `WebContentPage.cpp:2363` and the rest. The check script is green. Test worker reuse, BroadcastChannel and cookie notice across containers|V25,V7,V2
T15|x|Spare process: only a tab of the default session takes the spare (`Application.cpp:2556,2615`). Test|V4
T16|x|Downloads: `Download` carries a SessionKey. FileDownloader starts, retries and resumes through the session. A retry for a deleted container fails closed. Test|I.download,V21
T17|x|Change loops over default and private to all live sessions, per the V19 list. Clearing site data and the size estimate also load dormant containers on disk. Test clear_browsing_data (live and dormant container), permission expiry and global defaults in a container|V19,V2
T18|x|Extension policy: hide container cookies, requests and documents from extensions. Test|V22
T19|x|Clear the data of a container, dormant ones included. Terminate writers first. Keep the entry and assignments. Test|V15
T20|x|Session side of container removal per V9 (terminate processes, remove IndexedDB, delete directory, drop assignments, pending_delete in shared-profile mode) and the guarded startup sweep. Test with no open tabs (the UI close is T25), a crash between steps, and a malformed registry|V9,V14,I.app-api

### P3 Hub IPC

id|status|task|cites
T21|x|Hub NewViewRequest, `InitialState` (`Services/Hub/View.cpp:136-139`) and `app_open_*` carry a SessionKey. IPC round-trip test|I.hub-ipc,V5,V6
T22|x|Hub messages: list, create, update and delete containers, assignments, and change notifications to the UI|I.hub-ipc,I.app-api
T23|x|Popups and new tabs inherit the SessionKey of the opener: `open_url_in_new_tab`, `open_navigation_in_new_tab`, notification click (`Services/Hub/Application.cpp:697-705`), `open_blank_new_tab` (`Services/Hub/Application.cpp:343`). Test window.open, target=_blank and a named target|V6,V24
T24|x|VERIFY session identity at `ViewImplementation.cpp:4214`. Test that a popup and a child frame in a container tab survive the VERIFY|V5,V6
T25|x|UI side of container removal: Hub tells the UI to close the container tabs and waits for the acknowledgement before the session side of V9. Test|V9,I.hub-ipc
T52|x|A new window from a container tab keeps the container: `ViewImplementation::open_url_in_new_window`, `open_navigation_in_new_window`, Hub `view_open_*_in_new_window` (`HubServer.ipc`), `Application::open_*_in_new_window` and `app_open_*_in_new_window` carry a SessionKey (if not private, the key of the opener). Test|V6,I.hub-ipc
T53|x|Container removal waits, for a bounded time, until the WebContent processes of the session exit, then calls finish_removal. On timeout the result is Deferred. Test with a tab that has a real page|V9,I.app-api

### P4 Qt UI

id|status|task|cites
T26|x|Session per tab: a BrowserWindow or TabWidget that is not private holds tabs of different containers. Private windows are unchanged. TestTabBar|V10,V5
T27|x|Private window guard: no container sessions, menus or redirects in private windows. Extend TestNewPrivateWindow|V10
T28|x|Tab color line and URL-bar container label (name, icon). Map the palette to theme colors|V17,I.ui-qt
T29|x|**File > New Container Tab** and the menu for a long press or right-click on the new-tab button|I.ui-qt,V24
T30|x|Link context menu and bookmark menu: **Open Link in New Container Tab** (`ContextMenus.cpp:65-97`, `Bookmarks.cpp:248`)|I.ui-qt,V6,V24
T31|x|Tab context menu: **Reopen in Container**. http(s) only|V11,I.ui-qt
T32|x|Shortcuts Ctrl+Shift+1…9,0 open a new tab in container n|I.ui-qt,V24

### P5 session restore

id|status|task|cites
T33|x|Sessions database: `container_id` column and migration. Restore into the container. Drop the tab if the container is missing, per V18. TestSessionStore|I.sessions-db,V18

### P6 management page

id|status|task|cites
T34|x|about:containers and ContainersUI: list, create, edit (name, color, icon, isolated), reorder|I.webui,I.container-model
T35|x|Site list per container: view, remove, add a host by hand (asked for in #6048). Also site permission decisions per container: view, revoke (the Settings page lists the default session only, V19)|I.webui,I.site-assignment,V12,V19
T36|x|Page actions: clear data, and delete with a confirm dialog that shows the number of open tabs|V9,V15,I.webui

### P7 assignments

id|status|task|cites
T37|x|Hook for top-level navigation (CanonicalNavigable or Application): if the host is assigned to another session, reopen per V11 and V24, with the redirect chain guard and hop cap. Test that it reopens, that a POST stays, and that a redirect loop is bounded|V12,V11,V10,V24,V16
T38|x|Confirm page with an opaque token: assigned, stay, or no container, and remember, which sets never_ask. The confirm URL is not in history or session restore|I.confirm-page,V20,V24
T39|x|URL-bar container menu: toggle "Always open this site in…"|I.ui-qt,I.site-assignment
T40|-|Redirect guard. Merged into the hook task above, because the guard must exist before the first reopen|V16
T41|x|Isolate mode: an unassigned host in an isolated container reopens in the default session. Test|V12,V11,V24

### P8 should

id|status|task|cites
T42|x|Hide and show container tabs: store the URLs and pinned state, reopen on show. Test|V28,V11,V10,V24,I.hidden-tabs,I.ui-qt
T43|x|Sort tabs by container (pinned tabs stay first). Test|V29,V10,V11,I.ui-qt
T44|x|Move container tabs to a new window. Test|V30,V5,V10,V11,I.ui-qt
T55|x|When a tab moves to a new window (`BrowserWindow::adopt_tab`), the session store forgets the selected tab of both windows. Write the failing test first, then fix it|V32,V30

### P9 later (staged after parity)

id|status|task|cites
T45|x|Proxy per container: `Container.proxy` reaches the RequestServer instances of that session (`HelperProcess.cpp:729`), WebRTC and an about:containers field. Asked for in #6048. Test|V31,V14,I.container-model,I.containers-json,I.webui
T46|x|WebExtension `contextualIdentities` and a real `cookieStoreId` in cookies, tabs and windows. Content scripts, webRequest and messages in container tabs. Test|I.ext,V7,V22,V24,V25
T47|x|Setting: pick a container for every new tab. Test|V33,V10,V13,V24,I.ui-qt,I.webui
T48|x|Docs: `Documentation/Containers.md` (model, directories, invariants)|-
T49|x|Temporary containers, deleted automatically when their last tab closes. Test|V34,V9,V14,V18,V28,I.container-model,I.hub-ipc,I.ui-qt
T50|x|Wildcard and subdomain assignments per V12 (asked for in #6048): parse and match host_key, add in about:containers, name the covering rule in the URL-bar item. Test|V12,V14,I.site-assignment,I.webui,I.ui-qt
T51|-|Sync containers and assignments. Dropped: there is no account system|-
T54|x|Path prefix assignments per V12, after T50: `path` in model and JSON, match, set and remove by (host_key, path) over IPC, add in about:containers, name the covering rule in the URL-bar item. Test|V12,V14,I.site-assignment,I.hub-ipc,I.webui,I.ui-qt
T56|x|Extensions, the rest of I.ext: `cookieStoreId` for `downloads.download`, and the site association API (setSiteAssociation, removeSiteAssociation, getSiteAssociation, querySiteAssociations, onSiteAssociationChanged). Test|I.ext,V12,V14,V21,V22,V26,V35
T57|x|Process manager: keep the rows of one site apart by session, and name the container. Test|V7,V25,I.ui-qt
T58|x|The startup scan for removed extensions loads a dormant container only if data of a removed extension may be left. This needs a persisted mark. Test that an ordinary start loads none|V19
T59|x|Two browsers on one profile: a clear that fails must not take back the `pending_clear` mark that the other browser relies on. Test|V15,V14
T60|x|A containers file that becomes unreadable during a run: a clear of a container whose session is first loaded after that, and Clear Browsing Data, give an error for the data on disk that they do not reach. Clear Browsing Data also covers stored tabs that wait for their containers (V18). Test|V14,V15,V19
T61|x|**Manage Containers…** in the New Container Tab menu and in the menu of the container label. Test|I.ui-qt,I.webui,V10
T62|x|**New Tab to the Right** and **New Tab Below** in the tab context menu keep the container of the clicked tab. Test|V6,V24,I.ui-qt

## §B bugs

id|date|cause|fix
B1|2026-12-21|Removing a container right after its tab with a page closed was rejected. The WebContent process of the tab exits asynchronously and its client holds the session, so finish_removal sees ref_count > 1. The T20 and T25 tests used only ViewWithoutPage|V9
B2|2026-12-22|The queued close event of the Sites dialog clears the container selection that was just opened, so adding a site fails|V27
B3|2026-12-22|A restored tab shows an initial about:blank that is not in the restored history. After the restore load is canceled, the Replace navigation finds no entry to replace and is dropped silently, so the confirm page never shows|V20
B4|2026-12-23|When a tab moves to a new empty window, the window selects the tab on insert, before the session store hears of the move. The store takes the tab for the selected one of the old window, then clears it, so both windows restore with the first tab|V32
B5|2026-12-24|Clearing or removing a container closed only the tabs with a live view. An unloaded tab is no view, so its saved state, with sessionStorage, came back after the clear|V15,V9
B6|2026-12-24|The window that an extension opens as a popup has no handler for replacing its view, so a navigation there to an assigned site ended with no page at all|V11,V12
B7|2026-12-24|A temporary container counted only downloads that had started. One that waited for its response was dropped with the container when the last tab closed|V34
B8|2026-12-24|Ending the workers of a session missed service workers. One stays for 10 s after its last client, as long as the removal waits, so the removal was deferred to the next start|V9
B9|2026-12-24|The session store of the UI keeps the page state of tabs outside the directory of the container, and the clear reached only the directory and the Hub. So `history.state` and `window.name` came back with a reopened tab|V15
B10|2026-12-24|A start that failed to clear one container kept every mark in `pending_clear`, also those of containers that it had cleared. The next start deleted what the user had saved in them since|V15
B11|2026-12-24|With a malformed Containers.json the seed containers have new IDs, so every stored container tab looked like one of a removed container and was deleted from the session store|V18,V14
B12|2026-12-24|A removal deleted the open tabs of the container, but tabs closed earlier stayed in the session database, with URLs and page state, until a later start|V9
B13|2026-12-29|Going back to an assigned site ended the load without a document. The page then applied the entry of the other site to its own document, whose Navigation API has no such entry, and crashed. On the same origin, the confirm page went behind the entry and dropped the forward history|V24
B14|2026-12-29|Known upstream problem: going back to a page that now answers with 204 or 205, on another origin, crashes the page for the same reason as B13. Containers have no part in it|- left to upstream
B15|2026-12-29|A traversal whose load the browser or an extension canceled still committed its step. The current entry was then not that of the page that is shown, so a reload never ended and Back and Forward counted from the wrong page|V24
B16|2026-12-29|Two traversals can wait in the queue at once. The second one counted its delta after the first was canceled, from the page that both had started from, and ended on that page|V24
B17|2026-12-29|The confirm page came with a navigation of its own, which checked again whether the page may be left. So a page with unsaved input asked the user twice|V24,I.confirm-page
B18|2026-12-29|A window of an extension always went one page back after the answer on the confirm page. After Back, the page that the user came from is the entry after the question, so the window showed an older page or closed|V11,V24
B19|2026-12-29|A step can belong to a frame of the assigned page. Going back to such a step put the question one step too early, so Forward led to the same question, and a window that stays could return to it|V24
B20|2026-12-29|The user stopped the confirm page while it was loading, went on with the old page and pressed Reload. The page was then left without asking about its unsaved input|V24,I.confirm-page
B21|2026-12-29|Known limit: the user goes back to a page that redirects to an assigned site, and the page that is shown adds a history entry before the redirect arrives. The question is dropped and the tab stays where it is. Nothing is sent to the site, and going back again works|- accepted
B22|2026-12-29|Known upstream problem: a page that adds a history entry just after the user goes back can leave the entry and the shown page out of step, with or without containers. An answer on the confirm page can then load for ever, until the user goes back|- left to upstream
