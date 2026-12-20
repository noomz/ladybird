/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/ViewImplementation.h>

namespace Hub {

// What it takes to make a view, which the UI asks for when the user opens a tab.
// NB: This is defined here rather than in HubServer.ipc, which gives each field an empty initializer, and a SessionKey
//     has none. HubServer.ipc lists the same fields in the same order.
struct NewViewRequest {
    WebView::SessionKey session_key { WebView::DefaultSession {} };
    double device_pixel_ratio {};
    double maximum_frames_per_second {};
    Optional<u64> display_id {};
    Optional<float> high_dynamic_range_headroom {};
    Core::AnonymousBuffer system_theme {};
    Optional<WebView::ViewImplementation::ScreenRects> screen_rects {};
    Optional<u64> owner_view_id {};
    Optional<u64> page_host_id {};
    bool websites_prefer_dark {};
    bool is_tab {};
};

}
