/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebView/Export.h>

namespace WebView {

// The origins of the extensions whose data a container may hold (SPEC I.extension-origins), so that a start finds what
// a removed extension left there without loading every container. The browsers of a profile share the file.
class WEBVIEW_API ContainerExtensionOrigins {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ContainerExtensionOrigins(ByteString path);

    // Nothing if the list may lack an origin, as when no scan of the containers was done yet.
    Optional<Vector<String>> complete_list() const;

    // Lists an extension that is about to run. Without a list, this does not make one that counts as complete.
    ErrorOr<void> add(String const& origin);

    // Tells what a scan of every container found, which makes the list complete.
    ErrorOr<void> did_scan_containers(ReadonlySpan<String> origins_with_data, ReadonlySpan<String> origins_without_data);

private:
    struct State {
        bool is_complete { false };
        Vector<String> origins;
    };
    static ErrorOr<State> read(ByteString const& path);
    ErrorOr<void> mutate(Function<void(State&)> const&);

    ByteString m_path;
};

}
