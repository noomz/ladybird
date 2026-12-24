/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Hub/HubClientEndpoint.h>
#include <LibIPC/ReplyScope.h>
#include <LibWebView/Container.h>
#include <LibWebView/CrashReportOutbox.h>
#include <LibWebView/FileDownloader.h>

namespace Hub {

namespace FFI {

struct Service;

}

// The LibWebView observers and callbacks attached to the Rust connection.
class ConnectionFromUI final
    : public WebView::FileDownloaderObserver
    , public WebView::CrashReportOutboxObserver {
    AK_MAKE_NONCOPYABLE(ConnectionFromUI);
    AK_MAKE_NONMOVABLE(ConnectionFromUI);

public:
    explicit ConnectionFromUI(FFI::Service const&);
    virtual ~ConnectionFromUI() override;

    static ConnectionFromUI* the();
    static Vector<DownloadState> downloads();

    // The ID that the UI gave an input event, from the browser data of the event. Input the UI didn't send has none,
    // whether it carries no browser data or someone else's (WebDriver's, e.g.).
    static Optional<u64> input_id_of(Web::BrowserInputData const*);

    template<typename Event, typename... Args>
    void send(Args&&... args)
    {
        post(MUST(Event::static_encode(forward<Args>(args)...)));
    }

    FFI::Service const& service() const { return m_service; }

    static bool can_send(IPC::MessageBuffer const&);

    // Lets what made a request that the generated functions sent cancel it.
    static void did_send_request(FFI::Service const&, u64 call_id, IPC::RequestTerms const&);

    // The requests of the UI about containers, to which generate_bindings.py binds the messages of the same names.
    // NB: These live in ConnectionFromUIContainers.cpp.
    static void create_container(String name, WebView::ContainerColor, WebView::ContainerIcon, bool is_isolated);
    static Optional<WebView::Container> create_temporary_container();
    static void update_container(WebView::Container);
    static void set_site_assignment(String host_key, Optional<String> path, WebView::ContainerId, bool never_ask);
    static void remove_site_assignment(String host_key, Optional<String> path);
    static void remove_container(WebView::ContainerId);
    static void remove_temporary_container(WebView::ContainerId);
    static void clear_container_data(WebView::ContainerId);
    static void container_tabs_kept_open(u64 request_id);
    static void did_drop_pending_page_state(WebView::ContainerId);
    static void did_drop_container_page_state(u64 request_id, bool dropped);
    static void open_context_menu_link_in_container(u64 view_id, u64 context_menu_id, WebView::ContainerId);

private:
    void post(IPC::MessageBuffer);

    // NB: These live in ConnectionFromUIContainers.cpp.
    void observe_containers();
    void stop_observing_containers();

    virtual void crash_reports_changed() override;
    virtual void download_added(WebView::FileDownloader::Download const&) override;
    virtual void download_updated(WebView::FileDownloader::Download const&) override;
    virtual void detached_downloads_changed(bool) override;
    virtual void download_removed(u64 id, WebView::IsPrivate) override;
    virtual void pending_container_download_ended() override;

    FFI::Service const& m_service;
    IPC::ReplyScope m_extension_requests;
};

}
