/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Variant.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>

namespace WebView {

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

}
