/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWebView/SessionKey.h>

namespace IPC {

template<>
ErrorOr<void> encode(Encoder&, WebView::DefaultSession const&)
{
    return {};
}

template<>
ErrorOr<WebView::DefaultSession> decode(Decoder&)
{
    return WebView::DefaultSession {};
}

template<>
ErrorOr<void> encode(Encoder&, WebView::PrivateSession const&)
{
    return {};
}

template<>
ErrorOr<WebView::PrivateSession> decode(Decoder&)
{
    return WebView::PrivateSession {};
}

template<>
ErrorOr<void> encode(Encoder& encoder, WebView::ContainerId const& id)
{
    return encoder.encode(id.to_string());
}

// NB: The ID names a directory of the profile, so one from another process is checked before anything can use it.
template<>
ErrorOr<WebView::ContainerId> decode(Decoder& decoder)
{
    auto value = TRY(decoder.decode<String>());
    auto id = WebView::ContainerId::from_string(value);
    if (!id.has_value())
        return Error::from_string_literal("Malformed container ID");
    return id.release_value();
}

}
