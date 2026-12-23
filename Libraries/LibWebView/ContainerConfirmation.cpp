/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <LibCore/EventLoop.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContainerConfirmation.h>
#include <LibWebView/ViewImplementation.h>

namespace WebView {

static constexpr auto s_page = "container-confirm"sv;
static constexpr auto s_token_parameter = "token="sv;

URL::URL ContainerConfirmations::page_url(StringView token)
{
    auto url = URL::URL::about(s_page);
    auto query = MUST(String::formatted("{}{}", s_token_parameter, token));
    url.set_query(query.bytes_as_string_view());
    return url;
}

Optional<StringView> ContainerConfirmations::token_in(URL::URL const& page_url)
{
    if (page_url.scheme() != "about"sv || page_url.serialize_path() != s_page)
        return {};
    auto query = page_url.query();
    if (!query.has_value() || !query->starts_with(s_token_parameter))
        return {};
    return query->substring_view(s_token_parameter.length());
}

String ContainerConfirmations::add(ContainerConfirmation confirmation)
{
    auto token = generate_random_uuid();
    m_confirmations.set(token, move(confirmation));
    return token;
}

ContainerConfirmation* ContainerConfirmations::find(u64 view_id, URL::URL const& page_url)
{
    auto token = token_in(page_url);
    if (!token.has_value())
        return nullptr;
    auto it = m_confirmations.find(*token);
    if (it == m_confirmations.end() || it->value.view_id != view_id)
        return nullptr;
    return &it->value;
}

void ContainerConfirmations::remove_view(u64 view_id)
{
    m_confirmations.remove_all_matching([&](auto const&, auto const& confirmation) { return confirmation.view_id == view_id; });
}

void ViewImplementation::ask_to_open_in_container(Badge<NavigationParamsCreation>, URL::URL url, SiteAssignment assignment, ContainerNavigation chain, Optional<Utf16String> navigation_id, Web::Bindings::NavigationHistoryBehavior history_handling)
{
    ContainerConfirmation confirmation {
        .view_id = view_id(),
        .session_key = session_key(),
        .url = move(url),
        .assignment = move(assignment),
        .chain = move(chain),
    };

    // NB: The navigation that asks is still ending. Loading the page right away would destroy it while it runs.
    Core::deferred_invoke([weak_this = make_weak_ptr(), confirmation = move(confirmation), navigation_id = move(navigation_id), history_handling] mutable {
        auto* view = weak_this.ptr();
        if (!view)
            return;
        // A navigation that started meanwhile is what the user wants now.
        if (auto navigation = view->traversable().uncommitted_navigation(); navigation && navigation->navigation_id != navigation_id)
            return;
        auto token = Application::the().container_confirmations().add(move(confirmation));
        view->load(view->traversable().prepare_navigation(ContainerConfirmations::page_url(token), {}, history_handling), WebContentPage::UserAgent {});
    });
}

ContainerConfirmation const* ViewImplementation::container_confirmation() const
{
    auto const* confirmation = Application::the().container_confirmations().find(view_id(), url());
    return confirmation && !confirmation->is_answered ? confirmation : nullptr;
}

void ViewImplementation::answer_container_confirmation(Badge<ContainerConfirmUI>, StringView token, ContainerConfirmationAnswer answer, bool remember)
{
    // Apply the answer only to the page the view shows. The site and its container never come from the page.
    if (ContainerConfirmations::token_in(url()) != token)
        return;
    auto* pending = Application::the().container_confirmations().find(view_id(), url());
    if (!pending || pending->is_answered)
        return;
    pending->is_answered = true;
    auto confirmation = *pending;
    auto const& assignment = confirmation.assignment;
    auto& chain = confirmation.chain;

    // NB: The target replaces the page that asked for it, which leaves the history as if nothing had asked.
    auto load_here = [&] {
        load(traversable().prepare_navigation(confirmation.url, {}, Web::Bindings::NavigationHistoryBehavior::Replace), WebContentPage::UserAgent {}, move(chain));
    };

    if (answer == ContainerConfirmationAnswer::OpenInAssignedContainer) {
        // The site may have been given to another container, or to none, while the page was open. Decide again.
        auto current = Application::assignment_for(confirmation.url);
        if (!current.has_value() || current->container != assignment.container || !on_reopen_in_container) {
            load_here();
            return;
        }
        if (remember) {
            // NB: A wildcard covers more than the site the user answered for, so it goes on asking for the others. An
            //     assigned path stays the limit, as the user did not answer for the rest of the host.
            auto host_key = *host_key_for_url(confirmation.url);
            if (auto result = Application::set_assignment(host_key, current->container, true, current->path); result.is_error())
                warnln("Unable to remember to open {} in its container: {}", host_key, result.error());
        }
        chain.reopened_in.append(assignment.container);
        on_reopen_in_container(confirmation.url, assignment.container, move(chain));
        return;
    }

    chain.explicit_session = true;
    chain.declined_assignment = assignment;
    chain.declined_assignment->host_key = *host_key_for_url(confirmation.url);
    if (answer == ContainerConfirmationAnswer::OpenWithoutContainer && !session_key().has<DefaultSession>() && on_reopen_in_container) {
        on_reopen_in_container(confirmation.url, DefaultSession {}, move(chain));
        return;
    }
    load_here();
}

bool ViewImplementation::has_declined(URL::URL const& url, ContainerId const& container) const
{
    auto host_key = host_key_for_url(url);
    if (!host_key.has_value())
        return false;
    auto containers = m_declined_assignments.get(*host_key);
    return containers.has_value() && containers->contains(container);
}

// The URL to save in place of that of a confirm page, whose token means nothing once the tab is restored. Loading the
// target again asks again.
URL::URL ViewImplementation::url_to_restore(URL::URL const& url) const
{
    if (auto const* confirmation = Application::the().container_confirmations().find(view_id(), url))
        return confirmation->url;
    return url;
}

void ViewImplementation::replace_container_confirmations(Vector<Web::HTML::SessionHistoryEntryDescriptor>& entries) const
{
    for (auto& entry : entries) {
        auto url = url_to_restore(entry.url);
        if (url == entry.url)
            continue;
        entry.url = move(url);
        entry.directive_state_value = {};
        // NB: The origin and policies are those of the browser's own page, which the site must not get.
        auto& document_state = entry.document_state;
        Web::HTML::SessionHistoryDocumentStateDescriptor state;
        state.id = document_state.id;
        state.initiator_origin = move(document_state.initiator_origin);
        state.ever_populated = document_state.ever_populated;
        state.navigable_target_name = move(document_state.navigable_target_name);
        document_state = move(state);
    }
}

void ViewImplementation::replace_container_confirmations(TraversableSessionHistory& history) const
{
    for (size_t i = 0; i < history.size(); ++i) {
        auto& entry = *history.entry_at(i);
        auto url = url_to_restore(entry.url);
        if (url == entry.url)
            continue;
        entry.url = move(url);
        entry.directive_state_value = {};
        // NB: As above, the site gets neither the origin nor the policies of the browser's own page.
        auto const& page_state = *entry.document_state;
        auto state = CanonicalDocumentState::create(page_state.id);
        state->initiator_origin = page_state.initiator_origin;
        state->ever_populated = page_state.ever_populated;
        state->navigable_target_name = page_state.navigable_target_name;
        entry.document_state = move(state);
    }
}

}
