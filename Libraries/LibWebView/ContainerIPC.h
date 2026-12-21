/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibIPC/Forward.h>
#include <LibWebView/Container.h>
#include <LibWebView/SiteAssignment.h>

// NB: A container and its sites come from another process, so they are checked as when they are read from the
//     containers file. An enum would otherwise be taken as it is, even with a value that it has no name for.
namespace IPC {

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::ContainerColor const&);

template<>
WEBVIEW_API ErrorOr<WebView::ContainerColor> decode(Decoder&);

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::ContainerIcon const&);

template<>
WEBVIEW_API ErrorOr<WebView::ContainerIcon> decode(Decoder&);

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::Container const&);

template<>
WEBVIEW_API ErrorOr<WebView::Container> decode(Decoder&);

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::SiteAssignment const&);

template<>
WEBVIEW_API ErrorOr<WebView::SiteAssignment> decode(Decoder&);

}
