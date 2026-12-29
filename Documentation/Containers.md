# Containers

A container is a named browsing session of its own. Tabs of different containers sit side by side in one window, but each container has its own cookies, storage, permissions and disk cache, so that a user can be signed in to one site with several accounts. The feature follows Multi-Account Containers in Firefox.

This document is for people who change the code. It covers the model, where the data is, and the rules that keep containers apart. [SPEC.md](../SPEC.md) has the full list of rules. It numbers them `V1`, `V2` and so on, and a test that checks a rule starts with its number, so `grep -rn "v9_" Tests` finds the tests of `V9`.

## Model

| Type | What it is |
| --- | --- |
| `WebView::Container` | What the user sees and edits: a name, a color, an icon, whether it is isolated, an optional proxy, and whether it is temporary |
| `WebView::ContainerId` | A random UUID that names the container. It is made once, stays the same across restarts, and is never used again |
| `WebView::SiteAssignment` | A site that opens in a container, see [Which session a page opens in](#which-session-a-page-opens-in) |
| `WebView::BrowsingSession` | The stores that pages use. The default session, the private session and each container have one |
| `WebView::SessionKey` | Names a session: `DefaultSession`, `PrivateSession` or a `ContainerId` |
| `WebView::ContainerRegistry` | Reads and writes `Containers.json`: the containers, their order, and the site assignments |
| `WebView::ContainerSessions` | Owns the registry and the sessions of the containers, and makes a session the first time it is asked for |

A tab without a container uses the default session, which works as it did before containers existed. The UI calls it "No Container". Private windows have one session of their own and take no part in containers: they have no container menus, and site assignments do not apply in them.

All of this lives in **Hub**. **UI** gets a copy of the containers and assignments over IPC, which it keeps in `Ladybird::RemoteContainers`. **Hub** sends the whole list again after each change. See [the process architecture](ProcessArchitecture.md) for the processes.

### What is kept apart

Each session has its own:

- cookies, `localStorage`, IndexedDB databases, origin private file system, service workers and Cache API
- HSTS policies, permission decisions and certificate exceptions
- **RequestServer** processes, and with them connections and the disk cache
- shared workers and `BroadcastChannel` messages

`sessionStorage` belongs to a tab, and a tab never changes its session.

History, bookmarks, favicons, settings, zoom levels, passkeys and the list of downloads are shared by the default session and all containers. A download still uses the cookies and **RequestServer** of the session it was started in. Only downloads of the default session are saved to disk, so an unfinished download of a container does not survive a restart.

## Files on disk

`<config>`, `<data>` and `<cache>` are the directories of the profile, see `WebView::ProfilePaths`.

```
<config>/
    Containers.json             The containers, their order, and the site assignments
    Containers.json.lock        Held while Containers.json is read or changed
    Permissions.json            Permission decisions of the default session
<data>/
    Ladybird.db                 The default session, and unfinished downloads
    Sessions.db                 Open, closed and hidden tabs, each with the ID of its container
    Extensions/
        ContainerExtensionOrigins.json  The extensions whose data a container may hold
    Containers/
        <container ID>/
            Ladybird.db         Cookies, localStorage, HSTS, IndexedDB, and records of service workers and caches
            FileSystem/         Origin private file system
            ServiceWorkers/     Scripts of service workers, and bodies of the Cache API
            Permissions.json    Permission decisions
            Cache/              HTTP disk cache, laid out like <cache>
```

The directory of a container appears when its session is first made, not when the container is created. Certificate exceptions are only kept in memory.

### Containers.json

The file has a `version`, the lists `containers` and `assignments`, and the lists `pending_delete` and `pending_clear` for work that a later start finishes. The order of `containers` is the order that the UI shows.

Two browsers may use one profile, so `ContainerRegistry` never writes what it has in memory. For each change it takes the lock, reads the file again, applies the change, writes a temporary file, and renames that over the old one.

The file is parsed strictly. If any part of it is wrong, the whole file counts as malformed. It is then left as it is, and the registry is read-only: containers and assignments cannot be changed, and sessions made from then on keep everything in memory. If this happens at startup, the browser runs with the default containers under new IDs. When you add a member to the file, let it be missing, or every older file becomes malformed. `proxy`, `is_temporary`, `path` and `pending_clear` do this.

### Startup

1. `ContainerRegistry::load()` reads `Containers.json`. If there is no file, it writes one with the default containers. If there is no file but `<data>/Containers/` has directories of containers, it lists those as "Recovered 1" and so on, under their old IDs.
2. The sweep deletes each directory in `<data>/Containers/` that belongs to no container, or to one in `pending_delete`. Directories whose name is not a container ID are left alone.
3. The data of each container in `pending_clear` is deleted.
4. If an extension in `ContainerExtensionOrigins.json` is gone, or that list is not complete, every container is loaded to delete what removed extensions left there. An ordinary start loads none.

Steps 2 and 3 delete data, so they only run when the file was read without an error and no other browser can be using the profile.

### When data is kept in memory

| Case | What containers keep in memory |
| --- | --- |
| `Containers.json` is malformed, or the SQL database is disabled | Everything |
| The profile may be shared: headless, driven by WebDriver, or logging statistics | IndexedDB and service workers, as in the default session, and the origin private file system if another browser has it open. Clearing and removing a container are deferred |
| The database of the container is from a newer Ladybird | Everything but the origin private file system, permission decisions and the disk cache |

## Which session a page opens in

For a new page in a tab, the first of these that applies decides:

1. **The user's choice.** The user picked a container from a menu, with a shortcut or on the confirmation page, or an extension named one. The choice holds for that navigation and its redirects.
2. **A site assignment.** The site is assigned to a container.
3. **Isolated mode.** The tab is in an isolated container and the site is assigned to no container. The page opens in the default session.
4. **The opener.** A page that is opened from another one gets the session of that page. So does a tab that an extension opens with an `openerTabId`.
5. **The default session.**

A page never moves between sessions. To change the session, the browser opens the URL in a new view and closes the old tab, so the history of the tab is not carried over.

`NavigationParamsCreation::continue_in_another_session()` applies steps 2 and 3. It runs before the first fetch and before each redirect. It leaves these where they are:

- frames, and popups that still have an opener, because they may talk to the page that opened them
- requests with a body, or with a method other than `GET` and `HEAD`, because a form must not be sent again in another session
- tabs in private windows, and URLs other than `http` and `https`
- views without a UI that could open the new tab, such as headless ones
- the tab that an extension opened for a sign-in with `identity.launchWebAuthFlow`, because the extension gets its answer from that tab alone

Sites can redirect to each other in a loop. `ContainerNavigation` therefore follows a chain of redirects across views, and lets it reopen in each session once, and five times in all. After that, the page stays where it is.

### Site assignments

An assignment names a host, such as `example.com`, and optionally a path. A port that is not the default one of the scheme is part of the host, as in `localhost:8000`. `assignment_for_url()` is the one place that matches them, for both **Hub** and **UI**.

| Assignment | Covers |
| --- | --- |
| `example.com` | That host only |
| `*.example.com` | `example.com` and all of its subdomains |
| `github.com/opendream` | `/opendream` and everything below it, but not `/opendream-labs` |

If several cover a URL, an exact host wins over a wildcard, then the longer host wins, then the longer path. A wildcard for a public suffix, such as `*.co.uk`, is refused.

Paths have one exception. If a container has a path on a host, a tab of that container also keeps the other pages of that host that no path covers, even if another assignment or isolated mode would move them. Without this, signing in to GitHub in the example above would leave the container, because `github.com/login` is outside the path.

### The confirmation page

An assignment asks first, unless its `never_ask` is set. The tab then shows `about:container-confirm`. The URL of that page has only a random token, so it does not give away the site. The history and the saved session hold the URL of the site instead of this page.

If the user goes back or forward to an assigned site, the page takes the place of that site in the history, so Back and Forward lead where they did before. **Hub** ends such a traversal without moving the history, as the tab still shows the page that it had. `CanonicalTraversable::load_in_place_of_canceled_traversal()` then puts the confirm page in the entry of the site and goes there. A page with unsaved input asks only once whether to leave it.

A window that an extension opened stays when the site opens in a container tab. After the answer it returns to the page that the user came from, which can be before or after the site in the history. `ViewReplaceTab` tells **UI** how far that is.

If the user declines, the tab does not ask again about that host and container until it closes. If the user opens the container and has that remembered, `never_ask` is set for that exact host only. When a wildcard matched, this adds a new assignment and the wildcard keeps asking for other subdomains.

## Clearing and removing a container

Open tabs would go on writing, so **Hub** first asks **UI** to close them. If one stays open, the operation fails: nothing is cleared or removed, but the tabs that did close are gone. Once all of them are closed, `Application::clear_container_data()`:

1. ends the workers of the session that no page owns
2. has each **RequestServer** of the session clear its cache, then retires it
3. wipes the stores, but keeps the session, the container and its assignments

If the profile may be shared, it adds the container to `pending_clear` instead, and the result is `Deferred`.

`Application::remove_container()`:

1. adds the container to `pending_delete`, which hides it from the UI and stops it from getting a session
2. ends the workers that no page owns, and waits up to 10 seconds for the **WebContent** processes of the session to exit
3. clears and retires the **RequestServer** processes
4. drops the session, deletes the directory, and removes the container and its assignments from the file

Because the first step is written to disk, a crash at any later point is safe: the sweep of the next start finishes the job. The same happens on purpose if something still holds the session in step 4, or if the profile may be shared. The result is then `Deferred` instead of `Removed`.

### Temporary containers

A temporary container is an ordinary one that is removed once nothing uses it. **New Temporary Container** in **File > New Container Tab**, which is also the menu of the New Tab button, creates one. That menu is hidden if there are no containers. Its last item, **Manage Containers…**, leads to `about:containers`, as does the menu of the container label in the URL bar.

**Hub** cannot tell on its own that a container is unused, because it has no view for a tab that has not loaded, and does not know about hidden tabs. So `TemporaryContainers` in **UI** decides, and asks **Hub** to remove the container. **Hub** refuses if the container still has a view or an active download, or if the profile may be shared. The container then stays as it was, and **UI** asks again after the next event that may have freed it.

- The check runs after a tab is destroyed, not when it is closed. Until then its view exists, and **Hub** would refuse. It also runs after a view is destroyed, because a Picture-in-Picture window may outlive its tab.
- Only containers that lost a tab in this run are checked. A new container has no tab for a moment, and must not go.
- Nothing is removed while the browser quits, or while no ordinary window is open, because the next start may restore those tabs.
- After a crash, tabs that the user may still restore count as use, until the next start.
- After a start has restored its windows, every unused temporary container is removed. This is skipped after a crash, because the user may still restore the tabs, and if the saved or hidden tabs of the last run could not be read.

An edit never changes whether a container is temporary.

## Proxies

A container with a proxy uses it for all of its HTTP and WebSocket connections, instead of the proxy settings of the browser. If the proxy cannot be reached, the load fails. It never falls back to a direct connection. Only hosts that are the computer itself, such as `localhost` and 127.0.0.1, connect directly, as with the proxy settings of the browser. WebRTC could not go through the proxy, so it gets no network access in such a container.

Proxies with a user name or password are refused, because `Containers.json` would hold them as plain text. Search suggestions for the address bar come from the default session, so they do not use the proxy of the container. `dns.resolve` of extensions uses the default session too, so it gives an error to an extension page in a container with a proxy.

## Extensions

Extensions see tabs and data of containers as they see those of the default session, within the permissions they have. The private session stays hidden from them, unless the user allows an extension in private windows. Each container has a store ID, `firefox-container-<n>`, which follows from its `ContainerId`. `ExtensionCookieStores` converts between the two, and `ExtensionContainers` implements `contextualIdentities`.

A download that an extension starts with a `cookieStoreId` belongs to that container and is sent its cookies. Without one, it belongs to the default session.

Extensions with the `contextualIdentities` permission can also read and change site assignments, as site associations. An association has a host, a container and a flag for the subdomains of the host. `SiteAssociation` maps it to assignments:

| Assignments of the host | Association |
| --- | --- |
| `example.com` | `example.com`, without subdomains |
| `*.example.com` | `example.com`, with subdomains |
| Both, to the same container | `example.com`, with subdomains |
| Both, to different containers | One for each |

An association cannot express a path, a port or an IPv6 address, so extensions neither see nor change such assignments. An assignment that an extension adds or moves to another container opens without the confirmation page.

The background page of an extension runs in the default session. For messages and events between an extension and its content scripts, the default session and all containers therefore count as one group. The private session belongs to it only for an extension that the user allows in private windows. `Extension::may_run_in()` tests for this.

Even then, containers and private windows stay apart. A page of an extension in a private window cannot name a container, and one in a container tab cannot name the private store. `ExtensionCookieStores::key_named_by()` decides this for all APIs.

## Rules for changing the code

The numbers are those of the rules in [SPEC.md](../SPEC.md).

**Compare sessions, not privacy (V25).** The default session and every container are all "not private", so a check such as `a.is_private() == b.is_private()` mixes them. Compare `&a.session() == &b.session()` instead. `Meta/check-session-filters.py` fails on each comparison of `is_private` that it does not list. Add one to its list only if privacy really is the question.

**Pass a `SessionKey`, not an `IsPrivate` (V6).** Going through `IsPrivate` turns a container into the default session without any error.

**Never fall back to the default session (V18, V26).** If a container is gone, `Application::session_for()` returns an error, and the caller must fail too. A restored tab of a missing container is dropped. A download of one cannot be retried.

**Check the ID before you touch the disk (V26).** Making a persistent session creates its directories. Ask `ContainerSessions::session_for()`, which checks first. Use `session_with_data()` if you only want to look at what is there, as it makes no directory for a container that has none.

**Reach every session (V19).** Code that handled "the default and the private session" must handle containers too. `Application::for_each_live_session()` covers the sessions in use. A container that no tab has used in this run has no session yet, so code that clears data calls `ContainerSessions::load_sessions_with_data()` first. It then asks `has_sessions_for_all_data_on_disk()`, and gives an error if some data was out of reach.

**Leave the spare process to the default session (V4).** The **WebContent** process that is kept ready for the next tab already belongs to the default session.

**Never delete on doubt (V9, V14).** A missing or malformed `Containers.json` must not cost the user any data, so nothing may treat "not in the list" as "delete" outside of the sweep.

### Adding state that belongs to a session

1. Put it on `BrowsingSession`, not in a global.
2. Set it up in `create_persistent_session()`, with its files under the directory it is given, and in `create_memory_only_session()`.
3. Wipe it in `ContainerSessions::wipe_stores()`.
4. Add it to `Tests/LibWebView/TestContainerIsolation.cpp` (V2), which sets each kind of data in one session and checks that no other session sees it.

## Where the code is

| Part | Files |
| --- | --- |
| Model and `Containers.json` | `Container`, `SiteAssignment`, `ContainerRegistry` in `Libraries/LibWebView` |
| Sessions | `SessionKey`, `ContainerSessions`, `PersistentSession` in `Libraries/LibWebView` |
| Changing the session of a page | `ContainerNavigation`, `ContainerConfirmation`, `NavigationParamsCreation` in `Libraries/LibWebView` |
| Proxy | `ContainerProxy` in `Libraries/LibWebView` |
| Extensions | `ExtensionCookieStores`, `ExtensionContainers` in `Libraries/LibWebView` |
| `about:containers` and `about:container-confirm` | `ContainersUI`, `ContainerConfirmUI` in `Libraries/LibWebView/WebUI`, pages in `Base/res/ladybird/about-pages` |
| IPC between **Hub** and **UI** | `Services/Hub/ConnectionFromUIContainers.cpp`, `Libraries/LibWebView/ContainerIPC.h` |
| Colors, icons and the copy of the list in **UI** | `ContainerAppearance`, `RemoteContainers` in `UI/Qt` |
| Removing unused temporary containers | `TemporaryContainers` in `UI/Qt` |
| Hiding, sorting and moving the tabs of a container | `HiddenContainerTabs`, `ContainerTabOrder`, `ContainerTabMove` in `UI/Qt` |

Most tests are in `Tests/LibWebView/TestContainer*.cpp` and `Tests/UI/Qt/TestBrowserUI.cpp`. `Tests/LibWebView/test-webdriver-containers.py` covers `about:containers`. [Testing](Testing.md) explains how to run them.
