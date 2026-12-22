/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Variant.h>
#include <LibIPC/Forward.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>

namespace WebView {

// A session picked by the user takes precedence over a site assignment for that navigation.
enum class SessionChoice : u8 {
    Automatic,
    Explicit,
};

// The ordinary session, which keeps its data in the profile.
struct DefaultSession {
    bool operator==(DefaultSession const&) const = default;
};

// The session that the private windows share.
struct PrivateSession {
    bool operator==(PrivateSession const&) const = default;
};

// Names the session a view browses in: the ordinary one, the private one, or that of a container.
using SessionKey = Variant<DefaultSession, PrivateSession, ContainerId>;

inline IsPrivate is_private(SessionKey const& key)
{
    return key.has<PrivateSession>() ? IsPrivate::Yes : IsPrivate::No;
}

inline SessionKey session_key_for(IsPrivate is_private)
{
    if (is_private == IsPrivate::Yes)
        return PrivateSession {};
    return DefaultSession {};
}

// The session a view browses in, together with the key that names it.
struct ViewSession {
    SessionKey key;
    NonnullRefPtr<BrowsingSession> session;
};

}

namespace IPC {

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::DefaultSession const&);

template<>
WEBVIEW_API ErrorOr<WebView::DefaultSession> decode(Decoder&);

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::PrivateSession const&);

template<>
WEBVIEW_API ErrorOr<WebView::PrivateSession> decode(Decoder&);

template<>
WEBVIEW_API ErrorOr<void> encode(Encoder&, WebView::ContainerId const&);

template<>
WEBVIEW_API ErrorOr<WebView::ContainerId> decode(Decoder&);

}
