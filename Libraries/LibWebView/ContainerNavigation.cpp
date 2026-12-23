/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/Application.h>
#include <LibWebView/ContainerNavigation.h>

namespace WebView {

bool ContainerNavigation::may_change_session(SessionKey const& current, StringView method, bool has_body) const
{
    return !explicit_session && !current.has<PrivateSession>() && !has_body && method.is_one_of("GET"sv, "HEAD"sv);
}

bool ContainerNavigation::may_reopen_in(SessionKey const& target) const
{
    return reopened_in.size() < 5 && !reopened_in.contains_slow(target);
}

static bool keeps_url_by_path(SessionKey const& current, URL::URL const& url)
{
    auto const* id = current.get_pointer<ContainerId>();
    return id && path_assignment_keeps_url(Application::site_assignments(), *id, url);
}

Optional<SiteAssignment> ContainerNavigation::assignment_to_follow(SessionKey const& current, URL::URL const& url, StringView method, bool has_body) const
{
    if (!may_change_session(current, method, has_body))
        return {};

    auto assignment = Application::assignment_for(url);
    if (!assignment.has_value() || current == SessionKey { assignment->container })
        return {};

    if (!may_reopen_in(assignment->container) || keeps_url_by_path(current, url))
        return {};
    return assignment;
}

bool ContainerNavigation::leaves_isolated_container(SessionKey const& current, URL::URL const& url, StringView method, bool has_body) const
{
    auto const* id = current.get_pointer<ContainerId>();
    if (!id || !may_change_session(current, method, has_body) || !may_reopen_in(DefaultSession {}))
        return false;

    // NB: The browser's own pages, such as the one that asks about a site, belong to no site and stay.
    if (!url.scheme().is_one_of("http"sv, "https"sv) || Application::assignment_for(url).has_value())
        return false;
    if (keeps_url_by_path(current, url))
        return false;

    auto containers = Application::containers();
    auto container = containers.first_matching([&](auto const& container) { return container.id == *id; });
    return container.has_value() && container->is_isolated;
}

}
