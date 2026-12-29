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

bool ContainerConfirmations::takes_over_a_navigation(CanonicalNavigation const& navigation)
{
    // NB: The user can enter the URL of the page too, or load it again after a stop. Those are navigations of their own.
    auto token = token_in(navigation.url);
    if (!token.has_value())
        return false;
    auto const& confirmations = Application::the().container_confirmations().m_confirmations;
    auto it = confirmations.find(*token);
    return it != confirmations.end() && it->value.navigation_id == navigation.navigation_id;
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

void ViewImplementation::ask_to_open_in_container(Badge<NavigationParamsCreation>, URL::URL url, SiteAssignment assignment, ContainerNavigation chain, Optional<Utf16String> navigation_id, Web::Bindings::NavigationHistoryBehavior history_handling, RefPtr<CanonicalSessionHistoryEntry> traversed_entry)
{
    ContainerConfirmation confirmation {
        .view_id = view_id(),
        .session_key = session_key(),
        .url = move(url),
        .assignment = move(assignment),
        .chain = move(chain),
    };

    // NB: The navigation that asks is still ending. Loading the page right away would destroy it while it runs.
    Core::deferred_invoke([weak_this = make_weak_ptr(), confirmation = move(confirmation), navigation_id = move(navigation_id), history_handling, traversed_entry = move(traversed_entry)] mutable {
        auto* view = weak_this.ptr();
        if (!view)
            return;
        // A navigation that started meanwhile is what the user wants now.
        if (auto navigation = view->traversable().uncommitted_navigation(); navigation && navigation->navigation_id != navigation_id)
            return;
        auto& confirmations = Application::the().container_confirmations();
        auto page_url = ContainerConfirmations::page_url(confirmations.add(move(confirmation)));
        if (traversed_entry) {
            view->traversable().load_in_place_of_canceled_traversal(traversed_entry.release_nonnull(), move(page_url));
            return;
        }
        auto navigation = view->traversable().prepare_navigation(page_url, {}, history_handling);
        confirmations.find(view->view_id(), page_url)->navigation_id = navigation.navigation_id;
        view->load(move(navigation), WebContentPage::UserAgent {});
    });
}

// Loads the URL in a new entry that replaces the one that the traversal was for, and moves the tab to its step. The user
// has let the page go for the traversal already, so this does not ask again.
void CanonicalTraversable::load_in_place_of_canceled_traversal(NonnullRefPtr<CanonicalSessionHistoryEntry> target_entry, URL::URL url)
{
    append_history_queue_steps([this, target_entry = move(target_entry), url = move(url)](NonnullRefPtr<Core::Promise<Empty>> promise) mutable {
        // A navigation or another traversal that came meanwhile is what the user wants now.
        auto is_last_traversal = m_canceled_traversal.has_value() && m_canceled_traversal->target_entry == target_entry
            && m_canceled_traversal->current_step == m_session_history.current_step();
        if (!is_last_traversal || has_uncommitted_navigation()) {
            promise->resolve({});
            return;
        }
        auto target_step = m_canceled_traversal->target_step;
        m_canceled_traversal.clear();

        // NB: The page gets nothing that the site left in its entry.
        auto document_state = CanonicalDocumentState::create(Application::the().allocate_ui_process_cross_process_id());
        document_state->initiator_origin = URL::Origin::create_opaque();
        document_state->user_agent_initiated = Web::HTML::UserAgentInitiated::Yes;
        document_state->navigable_target_name = target_entry->document_state->navigable_target_name;
        auto entry = CanonicalSessionHistoryEntry::create(document_state);
        entry->url = move(url);
        entry->classic_history_api_state = Web::HTML::storage_serialization_record_for_null();
        entry->navigation_api_state = Web::HTML::storage_serialization_record_for_undefined();
        entry->navigation_api_key = Utf16String::from_utf8(generate_random_uuid());
        entry->navigation_api_id = Utf16String::from_utf8(generate_random_uuid());
        entry->directive_state_id = document_state->id;
        if (!m_session_history.replace_session_history_entry(*this, target_entry, entry)) {
            promise->resolve({});
            return;
        }

        set_current_session_history_entry({});
        // NB: The step can be that of a frame, which is still there if another entry shares the document.
        if (!m_session_history.used_steps().contains_slow(target_step))
            target_step = entry->step;
        run_browser_history_traversal_at_queue_position(target_step, false, next_sequence_number(), nullptr, move(promise));
    });
}

// A traversal that was asked for before the one ahead of it was canceled counts from where that one was to lead.
Optional<i32> CanonicalTraversable::step_at_delta(int delta, u64 sequence_number)
{
    if (m_canceled_traversal.has_value() && sequence_number < m_canceled_traversal->sequence_number && m_canceled_traversal->current_step == m_session_history.current_step()) {
        auto step = m_session_history.step_at_delta_from(m_canceled_traversal->target_step, delta);
        if (step.has_value())
            m_canceled_traversal.clear();
        return step;
    }
    return m_session_history.step_at_delta(delta);
}

void ViewImplementation::did_move_to_history_step()
{
    auto const& history = traversable().session_history();
    auto previous_step = exchange(m_last_history_step, history.current_step());
    if (previous_step == m_last_history_step || (previous_step.has_value() && history.top_level_entry_for_step(*previous_step) == &history.current_entry()))
        return;
    if (auto* confirmation = Application::the().container_confirmations().find(view_id(), history.current_entry().url))
        confirmation->previous_step = previous_step;
}

// Where a view that stays goes once the user has answered, as a delta to traverse the history by. That is the page that
// the user came from, or else the one before. There is none if the history holds nothing else.
Optional<i32> ViewImplementation::delta_from_container_confirmation() const
{
    auto const* confirmation = Application::the().container_confirmations().find(view_id(), url());
    if (!confirmation)
        return {};
    auto const& history = traversable().session_history();
    auto index = static_cast<i32>(history.current_used_step_index());
    if (confirmation->previous_step.has_value()) {
        if (auto previous_index = history.used_steps().find_first_index(*confirmation->previous_step); previous_index.has_value())
            return static_cast<i32>(*previous_index) - index;
    }
    // NB: The steps from that of the entry on, which frames can add, show the same page.
    auto index_of_entry = static_cast<i32>(history.used_steps().find_first_index(history.current_entry().step).value_or(index));
    return index_of_entry > 0 ? Optional<i32> { index_of_entry - 1 - index } : Optional<i32> {};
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
