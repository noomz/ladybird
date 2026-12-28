/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/NonnullRefPtr.h>
#include <AK/RefPtr.h>
#include <AK/Span.h>
#include <LibDatabase/Forward.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Export.h>
#include <LibWebView/Options.h>

namespace WebView {

using SessionStoreMigrator = ErrorOr<Database::MigrationOutcome> (*)(Database::Database&, Database::MigrationMode);

struct PersistentSessionPaths {
    // Holds the browsing database, FileSystem/ and ServiceWorkers/.
    ByteString data_directory;
    ByteString permissions_file;
};

struct PersistentSessionOptions {
    DisableSQLDatabase disable_sql_database { DisableSQLDatabase::No };
    // A profile another browser may be using keeps IndexedDB and service workers in memory.
    bool might_share_profile { false };
    CookieJar::PreviousSessionCookies previous_session_cookies { CookieJar::PreviousSessionCookies::Discard };
};

struct PersistentSession {
    NonnullRefPtr<BrowsingSession> session;
    // NB: Null if the SQL database is disabled.
    RefPtr<Database::Database> database;
    // True if every store, the extra ones included, may write to the database.
    bool database_is_writable { false };
    // True if every store is the one on disk, so that whatever the paths hold can be seen in the session.
    bool has_every_store_on_disk { false };
};

// Creates a non-private session whose stores persist under the given paths. The stores of the session and the extra
// migrators share one database, so a schema too new for any of them vetoes writes for all of them. The caller reports a
// veto, as only it knows which of its data goes unsaved.
WEBVIEW_API ErrorOr<PersistentSession> create_persistent_session(PersistentSessionPaths const&, PersistentSessionOptions const&, ReadonlySpan<SessionStoreMigrator> extra_migrators = {});

// Creates a non-private session that keeps all of its data in memory, so that nothing of it outlives the process.
WEBVIEW_API NonnullRefPtr<BrowsingSession> create_memory_only_session();

}
