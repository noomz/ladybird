/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/Application.h>
#include <LibWebView/ContainerNavigation.h>

namespace WebView {

Optional<SiteAssignment> ContainerNavigation::assignment_to_follow(SessionKey const& current, URL::URL const& url, StringView method, bool has_body) const
{
    if (explicit_session || current.has<PrivateSession>() || has_body || !method.is_one_of("GET"sv, "HEAD"sv))
        return {};

    auto assignment = Application::assignment_for(url);
    if (!assignment.has_value() || current == SessionKey { assignment->container })
        return {};

    if (reopened_in.size() >= 5 || reopened_in.contains_slow(assignment->container))
        return {};
    return assignment;
}

}
