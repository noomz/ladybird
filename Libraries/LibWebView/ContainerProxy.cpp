/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/CharacterTypes.h>
#include <AK/IPv6Address.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContainerProxy.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/WebContentClient.h>

namespace WebView {

static bool is_valid_proxy_host(StringView host)
{
    auto is_name = [](StringView name) {
        return !name.is_empty() && all_of(name, [](char c) { return is_ascii_alphanumeric(c) || c == '.' || c == '-' || c == '_'; });
    };
    if (!host.contains(':'))
        return is_name(host);

    // An IPv6 address may name its zone, whose percent sign is encoded.
    auto zone = host.find("%25"sv);
    if (zone.has_value() && !is_name(host.substring_view(*zone + 3)))
        return false;
    return IPv6Address::from_string(host.substring_view(0, zone.value_or(host.length()))).has_value();
}

ErrorOr<HTTP::Proxy> parse_container_proxy(StringView value)
{
    if (value.contains('@'))
        return Error::from_string_literal("Container proxy has a user name or password");

    // NB: The parser decodes the host, so one that could not be written back and read again is refused here. It would
    //     make the whole containers file malformed otherwise.
    auto proxy = HTTP::Proxy::parse(value);
    if (!proxy.has_value() || !is_valid_proxy_host(proxy->host))
        return Error::from_string_literal("Container proxy is not valid");
    return proxy.release_value();
}

String serialize_container_proxy(HTTP::Proxy const& proxy)
{
    return MUST(String::from_byte_string(proxy.to_curl_url()));
}

HTTP::ProxyConfiguration proxy_configuration_for(BrowsingSession const& session)
{
    if (session.proxy.has_value())
        return HTTP::ProxyConfiguration { session.proxy, session.proxy, {} };
    return Application::request_server_options().proxy_configuration;
}

bool webrtc_may_use_network(BrowsingSession const& session)
{
    return proxy_configuration_for(session).is_empty() && !Application::web_content_options().proxy_autoconfig_url.has_value();
}

void apply_changed_proxy(BrowsingSession& session)
{
    Application::request_server_manager().proxy_changed(session);

    // A WebRTC helper gets its network access when it is launched, so one that runs could go on connecting directly.
    Vector<u64> helpers;
    WebContentClient::for_each_client([&](WebContentClient& client) {
        if (&client.session() != &session)
            return IterationDecision::Continue;
        Application::process_manager().for_each_process([&](Process& process) {
            if (process.type() == ProcessType::WebRTCClient && process.owner_child_id() == client.child_id())
                helpers.append(process.child_id());
        });
        return IterationDecision::Continue;
    });
    for (auto child_id : helpers)
        (void)Application::process_manager().terminate_child(child_id, Core::Process::TerminationMode::Forceful);
}

}
