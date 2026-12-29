/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Queue.h>
#include <Hub/HubClientEndpoint.h>
#include <Hub/HubServerEndpoint.h>
#include <LibIPC/Attachment.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerRegistry.h>
#include <LibWebView/SiteAssignment.h>

// Decodes a message as the endpoint that receives it does, from all of its bytes.
template<typename Endpoint>
static ErrorOr<NonnullOwnPtr<IPC::Message>> receive(IPC::MessageDataType const& data)
{
    Queue<IPC::Attachment> attachments;
    return Endpoint::decode_message(data.span(), attachments);
}

template<typename MessageType, typename Endpoint>
static NonnullOwnPtr<MessageType> receive_as(IPC::MessageDataType const& data)
{
    auto message = MUST(receive<Endpoint>(data));
    VERIFY(message->message_id() == MessageType::static_message_id());
    return adopt_own(static_cast<MessageType&>(*message.leak_ptr()));
}

static IPC::MessageDataType bytes_of(IPC::MessageBuffer buffer)
{
    return buffer.take_data();
}

// The bytes with the first occurrence of one string replaced by another of the same length.
static IPC::MessageDataType with_replaced(IPC::MessageDataType data, StringView from, StringView to)
{
    VERIFY(from.length() == to.length());
    for (size_t offset = 0; offset + from.length() <= data.size(); ++offset) {
        if (data.span().slice(offset, from.length()) == from.bytes()) {
            for (size_t i = 0; i < to.length(); ++i)
                data[offset + i] = to[i];
            return data;
        }
    }
    VERIFY_NOT_REACHED();
}

static WebView::Container test_container()
{
    return { .id = WebView::ContainerId::generate(), .name = "Work"_string, .color = WebView::ContainerColor::Purple, .icon = WebView::ContainerIcon::Briefcase, .is_isolated = true };
}

// NB: That the UI replaces only that tab is checked with real tabs, in TestBrowserUI.
TEST_CASE(hub_ipc_view_replace_tab_names_both_views_and_the_way_back)
{
    using Message = Messages::HubClient::ViewReplaceTab;
    for (auto delta : { Optional<i32> {}, Optional<i32> { -1 }, Optional<i32> { 2 } }) {
        auto message = receive_as<Message, HubClientEndpoint>(bytes_of(MUST(Message::static_encode(17, 42, delta))));
        EXPECT_EQ(message->view_id(), 17u);
        EXPECT_EQ(message->new_view_id(), 42u);
        EXPECT_EQ(message->delta_to_previous_page(), delta);
    }
}

TEST_CASE(hub_ipc_containers_changed_carries_containers_and_sites)
{
    auto containers = WebView::ContainerRegistry::default_containers();
    containers.append(test_container());
    Vector<WebView::SiteAssignment> assignments {
        { .host_key = "work.example.test"_string, .container = containers.last().id, .never_ask = true },
        { .host_key = "[::1]:8080"_string, .container = containers.first().id, .never_ask = false },
        { .host_key = "work.example.test"_string, .container = containers.first().id, .never_ask = false, .path = "/team"_string },
    };

    using Message = Messages::HubClient::ContainersChanged;
    auto message = receive_as<Message, HubClientEndpoint>(bytes_of(MUST(Message::static_encode(containers, assignments, true))));
    EXPECT(message->containers() == containers);
    EXPECT(message->site_assignments() == assignments);
    EXPECT(message->is_read_only());
}

TEST_CASE(hub_ipc_container_changes_reach_the_hub)
{
    using namespace Messages::HubServer;
    auto container = test_container();

    auto created = receive_as<CreateContainer, HubServerEndpoint>(bytes_of(MUST(CreateContainer::static_encode("Shopping"_string, WebView::ContainerColor::Toolbar, WebView::ContainerIcon::Fence, false))));
    EXPECT_EQ(created->name(), "Shopping"sv);
    EXPECT(created->color() == WebView::ContainerColor::Toolbar);
    EXPECT(created->icon() == WebView::ContainerIcon::Fence);
    EXPECT(!created->is_isolated());

    auto updated = receive_as<UpdateContainer, HubServerEndpoint>(bytes_of(MUST(UpdateContainer::static_encode(container))));
    EXPECT(updated->container() == container);

    auto assigned = receive_as<SetSiteAssignment, HubServerEndpoint>(bytes_of(MUST(SetSiteAssignment::static_encode("work.example.test"_string, "/team"_string, container.id, true))));
    EXPECT_EQ(assigned->host_key(), "work.example.test"sv);
    EXPECT_EQ(assigned->path(), "/team"sv);
    EXPECT(assigned->container_id() == container.id);
    EXPECT(assigned->never_ask());

    auto unassigned = receive_as<RemoveSiteAssignment, HubServerEndpoint>(bytes_of(MUST(RemoveSiteAssignment::static_encode("work.example.test"_string, Optional<String> {}))));
    EXPECT_EQ(unassigned->host_key(), "work.example.test"sv);
    EXPECT(!unassigned->path().has_value());
}

TEST_CASE(v34_hub_ipc_temporary_container_round_trip)
{
    auto container = test_container();
    container.is_temporary = true;

    using Response = Messages::HubServer::CreateTemporaryContainerResponse;
    auto created = receive_as<Response, HubServerEndpoint>(bytes_of(MUST(Response::static_encode(Optional<WebView::Container> { container }))));
    EXPECT(created->container() == container);
    auto refused = receive_as<Response, HubServerEndpoint>(bytes_of(MUST(Response::static_encode(Optional<WebView::Container> {}))));
    EXPECT(!refused->container().has_value());

    using Request = Messages::HubServer::RemoveTemporaryContainer;
    auto removed = receive_as<Request, HubServerEndpoint>(bytes_of(MUST(Request::static_encode(container.id))));
    EXPECT(removed->container_id() == container.id);
}

TEST_CASE(hub_ipc_container_removal_closes_tabs_and_reports_back)
{
    auto id = test_container().id;

    {
        using namespace Messages::HubServer;
        auto removed = receive_as<RemoveContainer, HubServerEndpoint>(bytes_of(MUST(RemoveContainer::static_encode(id))));
        EXPECT(removed->container_id() == id);
        auto cleared = receive_as<ClearContainerData, HubServerEndpoint>(bytes_of(MUST(ClearContainerData::static_encode(id))));
        EXPECT(cleared->container_id() == id);
        auto kept_open = receive_as<ContainerTabsKeptOpen, HubServerEndpoint>(bytes_of(MUST(ContainerTabsKeptOpen::static_encode(7))));
        EXPECT_EQ(kept_open->request_id(), 7u);
        auto unloaded = receive_as<AddUnloadedContainerTab, HubServerEndpoint>(bytes_of(MUST(AddUnloadedContainerTab::static_encode(9, id))));
        EXPECT_EQ(unloaded->tab_id(), 9u);
        EXPECT(unloaded->container_id() == id);
        auto gone = receive_as<RemoveUnloadedContainerTab, HubServerEndpoint>(bytes_of(MUST(RemoveUnloadedContainerTab::static_encode(9))));
        EXPECT_EQ(gone->tab_id(), 9u);
    }

    using namespace Messages::HubClient;
    auto close = receive_as<CloseContainerTabs, HubClientEndpoint>(bytes_of(MUST(CloseContainerTabs::static_encode(7, Vector<u64> { 3, 5 }, Vector<u64> { 9 }, true))));
    EXPECT_EQ(close->request_id(), 7u);
    EXPECT(close->view_ids() == Vector<u64> { 3, 5 });
    EXPECT(close->unloaded_tab_ids() == Vector<u64> { 9 });
    EXPECT(close->keep_for_reopening());

    auto failed = receive_as<ContainerRemoved, HubClientEndpoint>(bytes_of(MUST(ContainerRemoved::static_encode(id, Optional<String> { "Container has open tabs"_string }, false))));
    EXPECT(failed->container_id() == id);
    EXPECT_EQ(failed->error(), "Container has open tabs"sv);
    EXPECT(!failed->is_deferred());

    auto deferred = receive_as<ContainerDataCleared, HubClientEndpoint>(bytes_of(MUST(ContainerDataCleared::static_encode(id, Optional<String> {}, true))));
    EXPECT(deferred->container_id() == id);
    EXPECT(!deferred->error().has_value());
    EXPECT(deferred->is_deferred());

    // The UI says which container it has dropped the page state of, after a start has cleared it for an earlier run.
    auto dropped = receive_as<Messages::HubServer::DidDropPendingPageState, HubServerEndpoint>(bytes_of(MUST(Messages::HubServer::DidDropPendingPageState::static_encode(id))));
    EXPECT(dropped->container_id() == id);
    auto state = receive_as<Messages::HubServer::ContainerStateResponse, HubServerEndpoint>(bytes_of(MUST(Messages::HubServer::ContainerStateResponse::static_encode({}, {}, false, Vector { id }))));
    EXPECT_EQ(state->pending_page_state(), Vector { id });

    // A container ID that is not a canonical UUID never reaches the Hub.
    auto removed = bytes_of(MUST(Messages::HubServer::RemoveContainer::static_encode(id)));
    EXPECT(!receive<HubServerEndpoint>(removed).is_error());
    auto id_string = id.to_string();
    auto malformed_id = MUST(String::formatted("{}x{}", id_string.bytes_as_string_view().substring_view(0, 8), id_string.bytes_as_string_view().substring_view(9)));
    EXPECT(receive<HubServerEndpoint>(with_replaced(removed, id_string, malformed_id)).is_error());
}

TEST_CASE(hub_ipc_container_message_with_unknown_value_fails_to_decode)
{
    using namespace Messages::HubServer;
    auto container = test_container();

    auto created = bytes_of(MUST(CreateContainer::static_encode("Shopping"_string, WebView::ContainerColor::Purple, WebView::ContainerIcon::Briefcase, false)));
    auto updated = bytes_of(MUST(UpdateContainer::static_encode(container)));
    auto changed = bytes_of(MUST(Messages::HubClient::ContainersChanged::static_encode(Vector { container }, Vector<WebView::SiteAssignment> { { .host_key = "work.example.test"_string, .container = container.id, .never_ask = false } }, false)));

    // Positive control: the bytes as sent decode.
    EXPECT(!receive<HubServerEndpoint>(created).is_error());
    EXPECT(!receive<HubServerEndpoint>(updated).is_error());
    EXPECT(!receive<HubClientEndpoint>(changed).is_error());

    // A color or an icon that has no name, as a value cast to the enum would be, never reaches the receiver.
    EXPECT(receive<HubServerEndpoint>(with_replaced(created, "purple"sv, "purplx"sv)).is_error());
    EXPECT(receive<HubServerEndpoint>(with_replaced(created, "briefcase"sv, "briefcasx"sv)).is_error());
    EXPECT(receive<HubServerEndpoint>(with_replaced(updated, "purple"sv, "purplx"sv)).is_error());
    EXPECT(receive<HubServerEndpoint>(with_replaced(updated, "briefcase"sv, "briefcasx"sv)).is_error());

    // Nor does a container ID that is not a canonical UUID, nor a host key that is not in its canonical form.
    auto id = container.id.to_string();
    auto malformed_id = MUST(String::formatted("{}x{}", id.bytes_as_string_view().substring_view(0, 8), id.bytes_as_string_view().substring_view(9)));
    EXPECT(receive<HubServerEndpoint>(with_replaced(updated, id, malformed_id)).is_error());
    EXPECT(receive<HubClientEndpoint>(with_replaced(changed, "work.example"sv, "WORK.example"sv)).is_error());
}
