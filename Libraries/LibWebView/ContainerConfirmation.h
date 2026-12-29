/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/URL.h>
#include <LibWebView/ContainerNavigation.h>

namespace WebView {

enum class ContainerConfirmationAnswer : u8 {
    OpenInAssignedContainer,
    StayInCurrentSession,
    OpenWithoutContainer,
};

// A navigation that waits for the user to choose a session on about:container-confirm. The page's URL names it by an
// opaque token, so that the URL tells nothing of the site.
struct ContainerConfirmation {
    u64 view_id { 0 };
    SessionKey session_key;
    URL::URL url;
    SiteAssignment assignment;
    ContainerNavigation chain;
    // The step that the tab was at before it came to the page, unless the page took the place of that one.
    Optional<i32> previous_step {};
    // The navigation that shows the page, unless a traversal does.
    Optional<Utf16String> navigation_id {};
    // NB: An answered confirmation is kept for its view, whose history may still hold the page.
    bool is_answered { false };
};

class WEBVIEW_API ContainerConfirmations {
public:
    static URL::URL page_url(StringView token);
    static Optional<StringView> token_in(URL::URL const& page_url);
    // Whether the navigation shows the page that asks, in place of one that the user has let the document go for.
    static bool takes_over_a_navigation(CanonicalNavigation const&);

    String add(ContainerConfirmation);
    // The confirmation a page URL names, unless it belongs to another view.
    ContainerConfirmation* find(u64 view_id, URL::URL const& page_url);
    void remove_view(u64 view_id);

private:
    HashMap<String, ContainerConfirmation> m_confirmations;
};

}
