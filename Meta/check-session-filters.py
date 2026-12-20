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
    ("Libraries/LibWebView/ExtensionContentScripts.cpp", "page.client().is_private() == IsPrivate::No"): (
        1,
        "extensions do not run in private sessions",
    ),
    ("Libraries/LibWebView/ExtensionContentScripts.cpp", "client.is_private() == IsPrivate::Yes"): (
        1,
        "extensions do not run in private sessions",
    ),
    ("Libraries/LibWebView/ExtensionMenus.cpp", "view.is_private() == IsPrivate::No"): (
        1,
        "extensions do not see private views",
    ),
    ("Libraries/LibWebView/ExtensionPopup.cpp", "owner_view.is_private() == IsPrivate::Yes"): (
        1,
        "extensions do not see private views",
    ),
    ("Libraries/LibWebView/ExtensionTabs.cpp", "view.is_private() == IsPrivate::No"): (
        1,
        "extensions do not see private views",
    ),
    ("Libraries/LibWebView/ExtensionWebNavigation.cpp", "page.client().is_private() == IsPrivate::Yes"): (
        1,
        "extensions do not see private sessions",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "if (is_private == IsPrivate::Yes)"): (
        2,
        "extensions do not see requests of private sessions",
    ),
    ("Libraries/LibWebView/ExtensionWebRequests.cpp", "client.is_private() == IsPrivate::No"): (
        1,
        "extensions do not see requests of private sessions",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "is_private == IsPrivate::No && mark_as_web_download"): (
        1,
        "a private download is not marked with its origin",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "download->is_private == IsPrivate::Yes"): (
        1,
        "a private download is not kept to resume",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "download.is_private == IsPrivate::No"): (
        1,
        "a private session leaves no record of its downloads",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "download.is_private == is_private"): (
        1,
        "the download list is shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/FileDownloader.cpp", "download.is_private == *only_of_session"): (
        1,
        "the download list is shared by the default session and the containers (SPEC §C), and kept apart from the private one",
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
    ("Libraries/LibWebView/SessionKey.h", "if (is_private == IsPrivate::Yes)"): (
        1,
        "maps privacy to the key of the default or the private session",
    ),
    ("Libraries/LibWebView/Settings.cpp", "if (is_private == IsPrivate::Yes) {"): (
        3,
        "per-host zoom and force-dark are shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/Settings.cpp", "if (is_private == IsPrivate::No) {"): (
        2,
        "per-host zoom and force-dark are shared by the default session and the containers (SPEC §C), and kept apart from the private one",
    ),
    ("Libraries/LibWebView/Utilities.cpp", "is_private == IsPrivate::Yes || !url.host()"): (
        1,
        "the system is not told which host a private page plays",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "VERIFY(page().client().is_private() == is_private());"): (
        1,
        "an assertion, not a filter; T24 adds the identity check beside it (V5)",
    ),
    ("Libraries/LibWebView/ViewImplementation.cpp", "website.has_value() && is_private() == IsPrivate::No"): (
        1,
        "a crash report names no website of a private page",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "view->is_private() == IsPrivate::Yes"): (
        2,
        "the system media controls show nothing of a private page",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "client().is_private() == IsPrivate::Yes"): (
        8,
        "extensions do not run in private sessions",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "if (is_private == IsPrivate::Yes)"): (
        1,
        "content scripts do not run in private sessions",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "requesting_client.is_private() == IsPrivate::Yes"): (
        1,
        "extensions do not run in private sessions",
    ),
    ("Libraries/LibWebView/WebWorkerClient.cpp", "|| is_private() == IsPrivate::Yes"): (
        1,
        "extensions do not see requests of private sessions",
    ),
    ("Libraries/LibWebView/WorkerAgentManager.cpp", "entry.value.client->is_private() == IsPrivate::Yes"): (
        1,
        "a private worker without owners does not outlive them",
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

# Filters and lookups across sessions that still compare privacy. T14 makes them compare session identity and empties
# this list.
PENDING_T14 = {
    ("Libraries/LibWebView/CookieJar.cpp", "view.is_private() != m_is_private"): (
        1,
        "cookie change notice reaches views of other sessions (V2)",
    ),
    ("Libraries/LibWebView/NotificationManager.cpp", "is_private == record.is_private"): (
        3,
        "a notification replaces or evicts one of another session",
    ),
    ("Libraries/LibWebView/WebContentClient.cpp", "client.is_private() == is_private && hosted_extension"): (
        1,
        "process hosting an extension is looked up by privacy (V7)",
    ),
    ("Libraries/LibWebView/WebContentPage.cpp", "client.is_private() != is_private"): (
        1,
        "extension documents are looked up by privacy (V7)",
    ),
    ("Libraries/LibWebView/WorkerAgentManager.cpp", "client->is_private() == is_private && worker_top_level_origin"): (
        1,
        "a shared worker process is reused across sessions (V7)",
    ),
    ("Libraries/LibWebView/WorkerAgentManager.cpp", "client.is_private() != is_private"): (
        1,
        "BroadcastChannel messages reach other sessions (V2, V7)",
    ),
    ("Libraries/LibWebView/WorkerAgentManager.cpp", "client.is_private() == is_private && obtain_a_storage_key"): (
        1,
        "BroadcastChannel messages reach other sessions (V2, V7)",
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
    listed = {**POLICY, **PENDING_T14}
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
    print(
        f"{sum(count for count, _ in POLICY.values())} privacy policy comparisons, {sum(count for count, _ in PENDING_T14.values())} pending for T14"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
