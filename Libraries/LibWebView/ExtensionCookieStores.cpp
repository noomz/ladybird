/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibWebView/Application.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionCookieStores.h>

namespace WebView::ExtensionCookieStores {

static constexpr auto default_store_id = "firefox-default"sv;
static constexpr auto private_store_id = "firefox-private"sv;

// NB: The first 48 bits of a version 4 UUID are all random, and a number of that size is exact in JavaScript, which
//     some extensions read the ID as.
static u64 number_of(ContainerId const& id)
{
    auto uuid = id.to_string().bytes_as_string_view();
    auto high = uuid.substring_view(0, 8).to_number<u32>(TrimWhitespace::No, 16);
    auto low = uuid.substring_view(9, 4).to_number<u16>(TrimWhitespace::No, 16);
    return (static_cast<u64>(*high) << 16) | *low;
}

String id_of(SessionKey const& key)
{
    return key.visit(
        [](DefaultSession) { return MUST(String::from_utf8(default_store_id)); },
        [](PrivateSession) { return MUST(String::from_utf8(private_store_id)); },
        [](ContainerId const& id) { return MUST(String::formatted("firefox-container-{}", number_of(id))); });
}

Optional<SessionKey> key_of(StringView store_id)
{
    if (store_id == default_store_id)
        return SessionKey { DefaultSession {} };
    if (store_id == private_store_id)
        return SessionKey { PrivateSession {} };
    for (auto const& container : Application::containers()) {
        if (id_of(container.id) == store_id)
            return SessionKey { container.id };
    }
    return {};
}

ErrorOr<SessionKey, String> key_named_by(Extension const& extension, SessionKey const& caller, StringView store_id)
{
    auto key = key_of(store_id);
    if (!key.has_value())
        return MUST(String::formatted("No cookie store exists with ID {}", store_id));
    if (key->has<PrivateSession>() && (!extension.may_run_in(IsPrivate::Yes) || caller.has<ContainerId>()))
        return "Extension disallowed access to the private cookies storeId."_string;
    if (key->has<ContainerId>() && caller.has<PrivateSession>())
        return "Contextual identities are not available in private browsing"_string;
    return key.release_value();
}

// NB: What is not of the right type is left to the function, which has an error of its own for it.
bool names_known_stores_only(Extension const& extension, SessionKey const& caller, StringView arguments_json)
{
    auto arguments = JsonValue::from_string(arguments_json);
    if (arguments.is_error() || !arguments.value().is_array() || arguments.value().as_array().is_empty() || !arguments.value().as_array().at(0).is_object())
        return true;
    auto store_ids = arguments.value().as_array().at(0).as_object().get("cookieStoreId"sv);
    if (!store_ids.has_value())
        return true;
    auto is_known = [&](JsonValue const& id) { return !id.is_string() || !key_named_by(extension, caller, id.as_string()).is_error(); };
    if (store_ids->is_array())
        return all_of(store_ids->as_array().values(), is_known);
    return is_known(*store_ids);
}

}
