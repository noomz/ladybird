/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Queue.h>
#include <Hub/HubClientEndpoint.h>
#include <Hub/HubServerEndpoint.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibIPC/Attachment.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/SessionKey.h>

static Array<WebView::SessionKey, 3> every_kind_of_session_key()
{
    return { WebView::DefaultSession {}, WebView::PrivateSession {}, WebView::ContainerId::generate() };
}

// Decodes a message as the endpoint that receives it does, from all of its bytes.
template<typename Endpoint>
static ErrorOr<NonnullOwnPtr<IPC::Message>> receive(IPC::MessageBuffer buffer)
{
    Queue<IPC::Attachment> attachments;
    for (auto& attachment : buffer.take_attachments())
        attachments.enqueue(move(attachment));
    auto data = buffer.take_data();
    return Endpoint::decode_message(data.span(), attachments);
}

template<typename MessageType, typename Endpoint>
static NonnullOwnPtr<MessageType> receive_as(IPC::MessageBuffer buffer)
{
    auto message = MUST(receive<Endpoint>(move(buffer)));
    VERIFY(message->message_id() == MessageType::static_message_id());
    return adopt_own(static_cast<MessageType&>(*message.leak_ptr()));
}

static URL::URL test_url()
{
    return *URL::Parser::basic_parse("https://example.com/"sv);
}

TEST_CASE(v6_new_view_request_carries_session_key)
{
    for (auto const& key : every_kind_of_session_key()) {
        Hub::NewViewRequest request {
            .session_key = key,
            .device_pixel_ratio = 2.0,
            .maximum_frames_per_second = 60.0,
            .display_id = {},
            .high_dynamic_range_headroom = {},
            .system_theme = MUST(Core::AnonymousBuffer::create_with_size(16)),
            .screen_rects = {},
            .owner_view_id = {},
            .page_host_id = {},
            .websites_prefer_dark = false,
            .is_tab = true,
        };
        auto message = receive_as<Messages::HubServer::CreateView, HubServerEndpoint>(MUST(Messages::HubServer::CreateView::static_encode(request)));
        EXPECT(message->request().session_key == key);
        EXPECT_EQ(message->request().device_pixel_ratio, 2.0);
    }
}

TEST_CASE(v6_app_open_messages_carry_session_key)
{
    for (auto const& key : every_kind_of_session_key()) {
        using namespace Messages::HubClient;

        auto url_in_new_tab = receive_as<AppOpenUrlInNewTab, HubClientEndpoint>(MUST(AppOpenUrlInNewTab::static_encode(test_url(), Web::HTML::ActivateTab::Yes, 7u, key)));
        EXPECT(url_in_new_tab->session_key() == key);
        EXPECT_EQ(url_in_new_tab->source_view_id(), 7u);

        auto url_in_new_window = receive_as<AppOpenUrlInNewWindow, HubClientEndpoint>(MUST(AppOpenUrlInNewWindow::static_encode(test_url(), key)));
        EXPECT(url_in_new_window->session_key() == key);

        auto view_in_new_tab = receive_as<AppOpenViewInNewTab, HubClientEndpoint>(MUST(AppOpenViewInNewTab::static_encode(3u, {}, key, Web::HTML::ActivateTab::No)));
        EXPECT(view_in_new_tab->session_key() == key);
        EXPECT_EQ(view_in_new_tab->view_id(), 3u);

        auto from_notification = receive_as<AppOpenUrlInNewTabFromNotification, HubClientEndpoint>(MUST(AppOpenUrlInNewTabFromNotification::static_encode(test_url(), {}, key)));
        EXPECT(from_notification->session_key() == key);
    }
}

TEST_CASE(v6_view_open_url_in_new_window_carries_session_key)
{
    for (auto const& key : every_kind_of_session_key()) {
        using Messages::HubServer::ViewOpenUrlInNewWindow;

        auto message = receive_as<ViewOpenUrlInNewWindow, HubServerEndpoint>(MUST(ViewOpenUrlInNewWindow::static_encode(7u, test_url(), key)));
        EXPECT_EQ(message->view_id(), 7u);
        EXPECT(message->session_key() == key);
    }
}

TEST_CASE(v26_hub_message_with_malformed_container_id_fails_to_decode)
{
    auto id = WebView::ContainerId::generate();
    auto buffer = MUST(Messages::HubClient::AppOpenUrlInNewWindow::static_encode(test_url(), id));
    auto data = buffer.take_data();

    // Positive control: the bytes as sent decode.
    Queue<IPC::Attachment> attachments;
    EXPECT(!HubClientEndpoint::decode_message(data.span(), attachments).is_error());

    // A container ID that is not a canonical UUID, here with a hyphen replaced, never reaches the receiver.
    auto id_bytes = id.to_string().bytes();
    Optional<size_t> id_offset;
    for (size_t offset = 0; offset + id_bytes.size() <= data.size(); ++offset) {
        if (data.span().slice(offset, id_bytes.size()) == id_bytes) {
            id_offset = offset;
            break;
        }
    }
    VERIFY(id_offset.has_value());
    data[*id_offset + 8] = 'x';
    EXPECT(HubClientEndpoint::decode_message(data.span(), attachments).is_error());
}
