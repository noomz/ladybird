#!/usr/bin/env python3
"""Keeps filters and lookups across sessions from comparing privacy alone.

A browser has more than two sessions: the default one, the private one, and one per container. Two clients, views or
records of the default session and of a container are both not private, so a filter that compares privacy mixes them.
A filter or lookup across clients, views or records compares session identity instead (SPEC V25). Privacy is still
compared for privacy policy: what a private session keeps, shows, or lets extensions see.

This lists every line in Libraries/LibWebView and Services that compares privacy, and fails on one that is not listed
below, on a listed line whose count changed, and on an entry that no line matches anymore, so that each new comparison
is decided on.

The check is a line-based heuristic, not a parser: a comparison split across lines so that `is_private` and the
operator are on different lines is missed.
"""

import pathlib
import re
import subprocess
import sys

SCANNED_DIRECTORIES = ("Libraries/LibWebView", "Services")
SCANNED_EXTENSIONS = (".cpp", ".h", ".mm", ".rs")
COMPARISON = re.compile(r"is_private\b.*[!=]=|[!=]=.*is_private\b")

# (file, text on the line) -> (number of such lines, why comparing privacy is the policy there)
POLICY = {
    ("Libraries/LibWebView/Autocomplete.cpp", "m_is_private == IsPrivate::Yes"): (
        1,
        "private autocomplete asks no remote engine and records nothing",
    ),
    ("Libraries/LibWebView/BrowsingSession.cpp", "m_is_private == IsPrivate::Yes && Application::is_initialized()"): (
        1,
        "an ending private session clears what it leaves behind",
    ),
    ("Libraries/LibWebView/BrowsingSession.cpp", "if (is_private == IsPrivate::Yes) {"): (
        1,
        "a private session is created with memory-only stores",
    ),
    (
        "Libraries/LibWebView/BrowsingSession.cpp",
        "m_is_private == IsPrivate::No || Application::private_session_if_open()",
    ): (
        1,
        "a private session ends with its windows or by a reset; every other session outlives them",
    ),
    ("Libraries/LibWebView/BrowsingSession.cpp", "m_is_private == IsPrivate::No || !Application::is_initialized()"): (
        1,
        "a private session ends with its windows or by a reset; every other session outlives them",
    ),
    ("Libraries/LibWebView/Extension.cpp", 'is_private == IsPrivate::Yes && namespace_name == "identity"sv'): (
        1,
        "the API of extensions is narrower in private sessions",
    ),
    ("Libraries/LibWebView/Extension.cpp", "return is_private == IsPrivate::No || m_private_browsing_allowed"): (
        1,
        "the user allows an extension in private windows or not; it runs in every other session (V22)",
    ),
    ("Libraries/LibWebView/Extension.cpp", "bytes_of(resource_type), is_private == IsPrivate::Yes)"): (
        1,
        "a webRequest listener may ask for private or for other requests only",
    ),
    ("Libraries/LibWebView/Extension.cpp", ".incognito = WebView::is_private(request.session_key) == IsPrivate::Yes"): (
        1,
        "tells extensions whether a tab, a window or a request is private; its store tells the session",
    ),
    ("Libraries/LibWebView/Extension.cpp", "extension->m_uses_request_rules && extension->may_run_in(is_private)"): (
        1,
        "the request rules of an extension apply in private windows only if the user allows it there (V22)",
    ),
    ("Libraries/LibWebView/Extension.cpp", "return is_private == IsPrivate::Yes ? m_private_api_bootstrap_json"): (
        1,
        "tells extensions whether a tab, a window or a request is private; its store tells the session",
    ),
    ("Libraries/LibWebView/ExtensionContainers.cpp", "if (page.client().is_private() == IsPrivate::No)"): (
        1,
        "the pages in private windows hear of no container (V10)",
    ),
    (
        "Libraries/LibWebView/ExtensionMenus.cpp",
        "is_tab_of(*extension, *tab) || tab->is_private() != view.is_private()",
    ): (
        1,
        "a page of an extension offers the menu of any tab that the extension sees, except across private windows (V25)",
    ),
    ("Libraries/LibWebView/ExtensionMenus.cpp", "subject->is_private() != view.is_private()"): (
        1,
        "a page of an extension offers the menu of any tab that the extension sees, except across private windows (V25)",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", ".is_private = view.is_private() == IsPrivate::Yes"): (
        1,
        "tells extensions whether a tab, a window or a request is private; its store tells the session",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "(view->is_private() == IsPrivate::Yes) != report.is_private"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "view->is_private() == IsPrivate::Yes, has_ui()"): (
        1,
        "tells extensions whether a tab, a window or a request is private; its store tells the session",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "is_private(session_key) != opener->is_private()"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "reject(is_private(session_key) == IsPrivate::Yes"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "is_private(*named_session) == IsPrivate::No"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    (
        "Libraries/LibWebView/ExtensionWebNavigation.cpp",
        "navigation.is_private = view->is_private() == IsPrivate::Yes",
    ): (
        1,
        "only extensions that run in private windows hear of the navigations there (V22)",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "is_private == IsPrivate::Yes ? *private_events"): (
        1,
        "fewer extensions listen to private requests than to those of every other session (V22)",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "is_private == IsPrivate::Yes ? *private_urls"): (
        1,
        "fewer extensions listen to private requests than to those of every other session (V22)",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "unique_urls == observed_urls(is_private)"): (
        1,
        "compares URLs, not privacy",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "if (client.is_private() == is_private)"): (
        1,
        "fewer extensions listen to private requests than to those of every other session (V22)",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "current_listened_events(is_private) == listened_events"): (
        1,
        "compares events, not privacy",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "download.is_private() == is_private"): (
        1,
        "the download list is shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    (
        "Libraries/LibWebView/FileDownloader.cpp",
        "only_of_session.map([](auto is_private) { return is_private == IsPrivate::Yes; })",
    ): (
        1,
        "the download list is shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "session.is_private() == IsPrivate::Yes ? &session : nullptr"): (
        1,
        "the key of a private session does not say which one it is, so the download holds on to its own",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "if (is_private == IsPrivate::Yes)"): (
        1,
        "a pending or detached download is one that outlives its private window",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "pending.has_value() && pending->session->is_private() == IsPrivate::Yes"): (
        1,
        "a pending or detached download is one that outlives its private window",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "return entry.value.session->is_private() == IsPrivate::Yes;"): (
        1,
        "a pending or detached download is one that outlives its private window",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "pending->session->is_private() == IsPrivate::No"): (
        1,
        "a private session ends with its windows or by a reset; every other session outlives them",
    ),
    (
        "Libraries/LibWebView/RequestServerManager.cpp",
        "session.is_private() == IsPrivate::Yes ? RequestServer::IsPrivate::Yes",
    ): (1, "a private RequestServer keeps nothing on disk"),
    ("Libraries/LibWebView/RequestServerManager.cpp", "if (session.is_private() == IsPrivate::Yes)"): (
        1,
        "a private session has no disk cache (V3)",
    ),
    ("Libraries/LibWebView/RequestServerManager.cpp", "session.is_private() == IsPrivate::No"): (
        1,
        "a private session has no disk cache (V3)",
    ),
    (
        "Libraries/LibWebView/Rust/src/downloads/mod.rs",
        "only_private.is_none_or(|is_private| download.is_private == is_private)",
    ): (
        1,
        "the download list is shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/Rust/src/downloads/mod.rs", "download.is_private && session.is_none_or("): (
        1,
        "a private session leaves no record of its downloads",
    ),
    ("Libraries/LibWebView/Rust/src/web_extensions/tabs.rs", "window.id == window_id && window.is_private"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/Rust/src/web_extensions/tabs.rs", "is_private(from_window) != is_private(to_window)"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/Rust/src/web_extensions/tabs.rs", "if id != PRIVATE_STORE_ID && is_private"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/Rust/src/web_extensions/windows.rs", "let mut is_private = incognito == Some(true)"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/SessionKey.h", "if (is_private == IsPrivate::Yes)"): (
        1,
        "maps privacy to the key of the default or the private session",
    ),
    (
        "Libraries/LibWebView/Settings.cpp",
        "is_private == IsPrivate::Yes && !m_private_last_open_directory.is_empty()",
    ): (
        1,
        "the last directory of a file picker is a setting (SPEC §C), and what a private window opened is not saved",
    ),
    ("Libraries/LibWebView/Settings.cpp", "if (is_private == IsPrivate::Yes)"): (
        3,
        "per-host zoom and force-dark are shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/Settings.cpp", ".is_private = is_private == IsPrivate::Yes }"): (
        3,
        "per-host zoom, force-dark and the last directory are shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/Settings.cpp", "is_private == IsPrivate::Yes && on_private_force_dark_change"): (
        1,
        "only private windows are told of a private force-dark choice",
    ),
    ("Libraries/LibWebView/Settings.cpp", "is_private == IsPrivate::No && configured_url"): (
        1,
        "an extension supplies no new tab page to private windows",
    ),
    (
        "Libraries/LibWebView/UIRequestSession.h",
        "is_private == IsPrivate::Yes ? Application::private_session_if_open()",
    ): (
        1,
        "the key of a private session does not say which one it is, so a request uses the open one or its own",
    ),
    ("Libraries/LibWebView/Utilities.cpp", "is_private == IsPrivate::Yes || !url.host()"): (
        1,
        "the system is not told which host a private page plays",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "if (is_private() == IsPrivate::No)"): (
        1,
        "a private window has no menu item that opens a link outside private windows",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "website.has_value() && is_private() == IsPrivate::No"): (
        1,
        "a crash report names no website of a private page",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "is_private != this->is_private() ? nullptr : this"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "if (related_view || is_private == IsPrivate::No)"): (
        1,
        "a tab never moves between or opens in the wrong kind of window (V10); its session is chosen by its key",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "is_private()) != m_zoom_level_of_host"): (
        1,
        "compares zoom levels, not privacy",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "view->is_private() == IsPrivate::Yes"): (
        2,
        "the system media controls show nothing of a private page",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "client().is_private() == IsPrivate::Yes"): (
        2,
        "the API of extensions is narrower in private sessions",
    ),
    ("Libraries/LibWebView/WebUI/ContainersUI.cpp", "if (client().is_private() == IsPrivate::Yes)"): (
        1,
        "private windows cannot list or change containers (V10)",
    ),
    ("Libraries/LibWebView/WorkerAgentManager.cpp", "entry.value.client->is_private() == IsPrivate::Yes"): (
        1,
        "a private worker without owners does not outlive them",
    ),
    ("Services/Hub/ConnectionFromUIContainers.cpp", "view->is_private() == WebView::IsPrivate::Yes"): (
        1,
        "a link in a private window opens in no container (V10)",
    ),
    ("Services/Hub/View.cpp", "view.is_private() == WebView::IsPrivate::No"): (
        1,
        "a private window may have a theme of its own",
    ),
    ("Services/RequestServer/Rust/src/server.rs", "new_client.is_private == RequestServer_IsPrivate::Yes"): (
        1,
        "a private RequestServer keeps nothing on disk",
    ),
}


def comparisons(root):
    files = subprocess.run(
        ["git", "ls-files", *SCANNED_DIRECTORIES], cwd=root, check=True, capture_output=True, text=True
    )
    for path in files.stdout.splitlines():
        if not path.endswith(SCANNED_EXTENSIONS):
            continue
        for number, line in enumerate((root / path).read_text(encoding="utf-8").splitlines(), 1):
            text = line.strip()
            if text.startswith("//") or not COMPARISON.search(text):
                continue
            yield path, number, text


def main():
    root = pathlib.Path(__file__).resolve().parent.parent
    listed = POLICY
    seen = {key: 0 for key in listed}
    errors = []

    for path, number, text in comparisons(root):
        matches = [key for key in listed if key[0] == path and key[1] in text]
        if not matches:
            errors.append(
                f"{path}:{number}: compares privacy, but is not listed; compare session identity, or list it as policy: {text}"
            )
        elif len(matches) > 1:
            errors.append(f"{path}:{number}: matches more than one entry: {text}")
        else:
            seen[matches[0]] += 1

    for key, (count, _) in listed.items():
        if seen[key] != count:
            errors.append(f'{key[0]}: "{key[1]}" is listed for {count} line(s), but {seen[key]} line(s) match')

    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 1
    print(f"{sum(count for count, _ in POLICY.values())} privacy policy comparisons")
    return 0


if __name__ == "__main__":
    sys.exit(main())
