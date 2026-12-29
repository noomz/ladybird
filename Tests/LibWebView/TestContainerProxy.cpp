/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/TCPServer.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>
#include <LibWebView/ContainerProxy.h>
#include <LibWebView/ContainerRegistry.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/Utilities.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

using WebView::Application;

namespace {

// A browser that is itself configured with a proxy, and with a host that is to be reached without it.
class ProxiedApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(ProxiedApplication)

public:
    explicit ProxiedApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions& request_server_options, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        request_server_options.proxy_configuration = { HTTP::Proxy::parse("http://browser.test:1"sv), HTTP::Proxy::parse("http://browser.test:2"sv), { "direct.test"sv } };
    }
};

// NB: The proxy of the machine that runs the tests must not take part in them.
class DirectApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(DirectApplication)

public:
    explicit DirectApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions& request_server_options, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        request_server_options.proxy_configuration = {};
    }
};

Core::AnonymousBuffer load_theme()
{
    return MUST(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
}

HTTP::Proxy proxy_at(Test::PageServer const& server)
{
    return MUST(WebView::parse_container_proxy(ByteString::formatted("http://127.0.0.1:{}", *server.url("127.0.0.1"sv, "/"sv).port())));
}

void set_proxy(WebView::ContainerId const& id, Optional<HTTP::Proxy> proxy)
{
    auto container = *Application::containers().first_matching([&](auto const& container) { return container.id == id; });
    container.proxy = move(proxy);
    MUST(Application::update_container(container));
}

void load(WebView::HeadlessWebView& view, URL::URL const& url)
{
    bool loaded = false;
    view.on_load_finish = [&](URL::URL const& loaded_url) { loaded |= loaded_url == url; };
    view.load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loaded; });
    view.on_load_finish = nullptr;
}

size_t webrtc_helper_count()
{
    size_t count = 0;
    Application::process_manager().for_each_process([&](WebView::Process& process) {
        if (process.type() == WebView::ProcessType::WebRTCClient)
            ++count;
    });
    return count;
}

}

TEST_CASE(v31_proxy_survives_being_written_and_read)
{
    for (auto value : {
             "http://proxy.example:3128"sv,
             "https://proxy.example:443"sv,
             "socks4://127.0.0.1:1080"sv,
             "socks4a://my_proxy:9"sv,
             "socks5://[::1]:1080"sv,
             "socks5h://[fe80::1%25en0]:65535"sv,
         }) {
        auto container = WebView::Container { .id = WebView::ContainerId::generate(), .name = "Work"_string, .proxy = TRY_OR_FAIL(WebView::parse_container_proxy(value)) };
        EXPECT_EQ(WebView::serialize_container_proxy(*container.proxy), value);
        auto json = TRY_OR_FAIL(JsonValue::from_string(JsonValue { container.to_json() }.serialized()));
        EXPECT(TRY_OR_FAIL(WebView::Container::from_json(json.as_object())) == container);
    }

    EXPECT_EQ(WebView::serialize_container_proxy(TRY_OR_FAIL(WebView::parse_container_proxy(" Proxy.Example "sv))), "http://proxy.example:1080"sv);
}

TEST_CASE(v31_unusable_proxy_is_refused)
{
    auto json = WebView::Container { .id = WebView::ContainerId::generate(), .name = "Work"_string }.to_json();
    EXPECT(!json.has("proxy"sv));
    EXPECT(!TRY_OR_FAIL(WebView::Container::from_json(json)).proxy.has_value());

    for (auto value : {
             ""sv,
             "ftp://proxy.example"sv,
             "http://proxy.example:0"sv,
             "http://user:secret@proxy.example:3128"sv,
             "http://user@proxy.example:3128"sv,
             "http://a%40b:3128"sv,
             "http://a%2Fb:3128"sv,
             "http://%256cocalhost:3128"sv,
             "http://a b:3128"sv,
             "http://proxy.example?x:3128"sv,
             "http://pröxy.example:3128"sv,
             "http://[1:2]:3128"sv,
             "http://[::1%25]:3128"sv,
         }) {
        EXPECT(WebView::parse_container_proxy(value).is_error());
        json.set("proxy"sv, MUST(String::from_utf8(value)));
        EXPECT(WebView::Container::from_json(json).is_error());
    }
    json.set("proxy"sv, 7);
    EXPECT(WebView::Container::from_json(json).is_error());
}

TEST_CASE(v31_container_proxy_takes_the_place_of_the_browser_wide_one)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<ProxiedApplication>());
    auto containers = Application::containers();
    auto proxy = TRY_OR_FAIL(WebView::parse_container_proxy("socks5h://container.test:3"sv));

    // One session exists before its container gets the proxy, and the other is created after.
    auto live = TRY_OR_FAIL(Application::session_for(containers[0].id));
    set_proxy(containers[0].id, proxy);
    set_proxy(containers[1].id, proxy);
    auto later = TRY_OR_FAIL(Application::session_for(containers[1].id));
    for (auto const& session : { live, later }) {
        auto configuration = WebView::proxy_configuration_for(*session);
        EXPECT(configuration.http_proxy() == proxy);
        EXPECT(configuration.https_proxy() == proxy);
        EXPECT(configuration.no_proxy().is_empty());
        EXPECT(!WebView::webrtc_may_use_network(*session));
    }

    auto expect_browser_wide = [](WebView::BrowsingSession const& session) {
        auto configuration = WebView::proxy_configuration_for(session);
        EXPECT_EQ(configuration.http_proxy()->port, 1);
        EXPECT_EQ(configuration.https_proxy()->port, 2);
        EXPECT_EQ(configuration.no_proxy().size(), 1u);
        EXPECT(!WebView::webrtc_may_use_network(session));
    };
    expect_browser_wide(Application::default_session());
    expect_browser_wide(*TRY_OR_FAIL(Application::session_for(WebView::PrivateSession {})));
    expect_browser_wide(*TRY_OR_FAIL(Application::session_for(containers[2].id)));

    set_proxy(containers[0].id, {});
    expect_browser_wide(*live);
}

TEST_CASE(v31_proxy_that_another_browser_changed_reaches_the_live_session)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();
    auto session = TRY_OR_FAIL(Application::session_for(containers[0].id));
    EXPECT(WebView::webrtc_may_use_network(*session));

    auto other = WebView::ContainerRegistry::load(app->profile().paths().config);
    auto changed = containers[0];
    changed.proxy = TRY_OR_FAIL(WebView::parse_container_proxy("socks5h://container.test:3"sv));
    TRY_OR_FAIL(other.update_container(changed));

    TRY_OR_FAIL(Application::move_container(containers[1].id, 0));
    EXPECT(session->proxy == changed.proxy);

    // A container that is gone from the file never lets its session connect directly.
    TRY_OR_FAIL(other.remove_container(containers[0].id));
    TRY_OR_FAIL(Application::move_container(containers[1].id, 1));
    EXPECT(session->proxy == changed.proxy);
}

TEST_CASE(v31_only_the_container_connects_through_its_proxy)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();
    auto theme = load_theme();

    Vector<ByteString> direct;
    Vector<ByteString> proxied;
    Test::PageServer origin { [&](StringView path) {
        direct.append(path);
        return Test::PageResponse { .body = "<!DOCTYPE html><title>origin</title><link rel=icon href=data:,>"sv };
    } };
    Test::PageServer proxy { [&](StringView path) {
        proxied.append(path);
        return Test::PageResponse { .body = "<!DOCTYPE html><title>proxy</title><link rel=icon href=data:,>"sv };
    } };

    auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, containers[0].id);
    load(*view, origin.url("127.0.0.1"sv, "/before"sv));
    EXPECT(direct.contains_slow("/before"sv));

    // The change reaches the RequestServers that already run.
    set_proxy(containers[0].id, proxy_at(proxy));
    // NB: This address reaches the server too, but is no loopback one.
    auto during = origin.url("0.0.0.0"sv, "/during"sv);
    load(*view, during);
    EXPECT(proxied.contains_slow(during.to_byte_string()));
    EXPECT(!direct.contains_slow("/during"sv));

    // The proxy would take a loopback host to mean itself.
    load(*view, origin.url("127.0.0.1"sv, "/loopback"sv));
    EXPECT(direct.contains_slow("/loopback"sv));

    // The proxy looks the name up, so one that does not exist loads through it.
    auto nowhere = URL::Parser::basic_parse("http://container-proxy.invalid/page"sv).release_value();
    load(*view, nowhere);
    EXPECT(proxied.contains_slow(nowhere.to_byte_string()));

    auto proxied_so_far = proxied.size();
    for (auto const& key : { WebView::SessionKey { WebView::DefaultSession {} }, WebView::SessionKey { WebView::PrivateSession {} }, WebView::SessionKey { containers[1].id } }) {
        direct.clear();
        auto other = WebView::HeadlessWebView::create(theme, { 800, 600 }, key);
        load(*other, origin.url("0.0.0.0"sv, "/other"sv));
        EXPECT(direct.contains_slow("/other"sv));
    }
    EXPECT_EQ(proxied.size(), proxied_so_far);

    set_proxy(containers[0].id, {});
    load(*view, origin.url("0.0.0.0"sv, "/after"sv));
    EXPECT(direct.contains_slow("/after"sv));
    EXPECT_EQ(proxied.size(), proxied_so_far);
}

// The Hub fetches the script of a shared worker itself, and the worker fetches the rest.
TEST_CASE(v31_shared_worker_and_its_script_go_through_the_proxy_of_the_container)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();
    auto theme = load_theme();

    // The proxy answers with the same pages as the server.
    auto respond = [](StringView path) {
        if (path.ends_with("/worker.js"sv))
            return Test::PageResponse { .content_type = "text/javascript"sv, .body = "const answer = fetch('/data').then(response => response.text()); onconnect = event => answer.then(text => event.ports[0].postMessage(text));"sv };
        if (path.ends_with("/data"sv))
            return Test::PageResponse { .content_type = "text/plain"sv, .body = "answered"sv };
        return Test::PageResponse { .body = "<!DOCTYPE html><link rel=icon href=data:,><script>const worker = new SharedWorker('/worker.js'); worker.port.onmessage = event => { document.title = event.data; }; worker.onerror = () => { document.title = 'failed'; };</script>"sv };
    };
    Vector<ByteString> direct;
    Vector<ByteString> proxied;
    Test::PageServer origin { [&](StringView path) {
        direct.append(path);
        return respond(path);
    } };
    Test::PageServer proxy { [&](StringView path) {
        proxied.append(path);
        return respond(path);
    } };
    set_proxy(containers[0].id, proxy_at(proxy));

    auto load_worker = [&](WebView::SessionKey const& key) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, key);
        // NB: This address reaches the server too, but is no loopback one, which would be reached directly.
        view->load_from_browser_ui(origin.url("0.0.0.0"sv, "/page"sv));
        Core::EventLoop::current().spin_until([&] { return view->title().is_one_of(u"answered"sv, u"failed"sv); });
        EXPECT_EQ(view->title(), u"answered"sv);
    };
    load_worker(containers[0].id);
    for (auto path : { "/page"sv, "/worker.js"sv, "/data"sv })
        EXPECT(proxied.contains_slow(origin.url("0.0.0.0"sv, path).to_byte_string()));
    EXPECT(direct.is_empty());

    auto proxied_so_far = proxied.size();
    load_worker(containers[1].id);
    EXPECT(direct.contains_slow("/worker.js"sv));
    EXPECT_EQ(proxied.size(), proxied_so_far);
}

TEST_CASE(v31_unreachable_proxy_never_falls_back_to_a_direct_connection)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();

    size_t requests = 0;
    Test::PageServer origin { [&](StringView) {
        ++requests;
        return Test::PageResponse { .body = "<!DOCTYPE html><title>origin</title>"sv };
    } };

    u16 closed_port = 0;
    {
        auto server = TRY_OR_FAIL(Core::TCPServer::try_create());
        TRY_OR_FAIL(server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        closed_port = *server->local_port();
    }
    set_proxy(containers[0].id, TRY_OR_FAIL(WebView::parse_container_proxy(ByteString::formatted("http://127.0.0.1:{}", closed_port))));

    auto view = WebView::HeadlessWebView::create(load_theme(), { 800, 600 }, containers[0].id);
    load(*view, origin.url("0.0.0.0"sv, "/"sv));
    EXPECT(view->title() != "origin"sv);
    EXPECT_EQ(requests, 0u);
}

// Whether this machine has an address that WebRTC would tell a page of.
static bool has_address_on_a_network()
{
    ifaddrs* interfaces = nullptr;
    VERIFY(getifaddrs(&interfaces) == 0);
    ScopeGuard free_interfaces = [&] { freeifaddrs(interfaces); };
    for (auto const* interface = interfaces; interface; interface = interface->ifa_next) {
        if (interface->ifa_addr && interface->ifa_addr->sa_family == AF_INET && (interface->ifa_flags & IFF_UP) && !(interface->ifa_flags & IFF_LOOPBACK))
            return true;
    }
    return false;
}

TEST_CASE(v31_webrtc_finds_no_addresses_in_a_container_with_a_proxy)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();
    auto theme = load_theme();

    Test::PageServer server { [](StringView) {
        return Test::PageResponse { .body = R"html(<!DOCTYPE html><script>
            const peer = new RTCPeerConnection();
            let candidates = 0;
            peer.onicecandidate = ({ candidate }) => {
                if (candidate?.candidate) ++candidates;
            };
            peer.onicegatheringstatechange = () => {
                if (peer.iceGatheringState === "complete") document.title = "found " + candidates;
            };
            peer.createDataChannel("v31");
            peer.createOffer().then(offer => peer.setLocalDescription(offer)).catch(error => { document.title = "failed " + error; });
        </script>)html"sv };
    } };
    auto candidates_in = [&](WebView::ContainerId const& id) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, id);
        view->load_from_browser_ui(server.url("127.0.0.1"sv, "/"sv));
        auto deadline = MonotonicTime::now() + AK::Duration::from_seconds(10);
        Core::EventLoop::current().spin_until([&] {
            auto title = view->title().to_byte_string();
            return title.starts_with("found"sv) || title.starts_with("failed"sv) || MonotonicTime::now() > deadline;
        });
        return view->title().to_byte_string();
    };

    auto direct = candidates_in(containers[1].id);
    set_proxy(containers[0].id, proxy_at(server));
    auto proxied = candidates_in(containers[0].id);
    // Without a proxy the page finds the addresses of the machine, if it is on a network at all.
    EXPECT(direct.starts_with("found "sv));
    if (has_address_on_a_network())
        EXPECT_NE(direct, "found 0"sv);
    else
        warnln("This machine is on no network, so nothing shows that the page would find an address without a proxy");
    EXPECT_EQ(proxied, "found 0"sv);
}

TEST_CASE(v31_new_proxy_ends_the_webrtc_helpers_of_its_container_alone)
{
    Test::HeadlessTestEnvironment environment { "TestContainerProxy"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DirectApplication>());
    auto containers = Application::containers();
    auto theme = load_theme();

    Test::PageServer server { [](StringView) {
        return Test::PageResponse { .body = "<!DOCTYPE html><script>window.peer = new RTCPeerConnection(); document.title = 'ready';</script>"sv };
    } };
    auto url = server.url("127.0.0.1"sv, "/"sv);
    auto first = WebView::HeadlessWebView::create(theme, { 800, 600 }, containers[0].id);
    auto second = WebView::HeadlessWebView::create(theme, { 800, 600 }, containers[1].id);
    first->load_from_browser_ui(url);
    second->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return first->title() == "ready"sv && second->title() == "ready"sv; });
    EXPECT_EQ(webrtc_helper_count(), 2u);

    set_proxy(containers[0].id, TRY_OR_FAIL(WebView::parse_container_proxy("socks5h://container.test:3"sv)));
    Core::EventLoop::current().spin_until([] { return webrtc_helper_count() == 1; });
    auto second_child_id = second->page().client().child_id();
    Application::process_manager().for_each_process([&](WebView::Process& process) {
        if (process.type() == WebView::ProcessType::WebRTCClient)
            EXPECT(process.owner_child_id() == second_child_id);
    });
}
