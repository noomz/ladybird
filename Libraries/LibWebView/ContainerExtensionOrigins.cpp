/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibWebView/ContainerExtensionOrigins.h>
#include <LibWebView/ContainerFile.h>

namespace WebView {

static constexpr i64 file_version = 1;

ContainerExtensionOrigins::ContainerExtensionOrigins(ByteString path)
    : m_path(move(path))
{
}

ErrorOr<ContainerExtensionOrigins::State> ContainerExtensionOrigins::read(ByteString const& path)
{
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::Read));
    auto json = TRY(JsonValue::from_string(TRY(file->read_until_eof())));
    if (!json.is_object())
        return Error::from_string_literal("The list is not a JSON object");
    auto const& object = json.as_object();
    if (object.get_integer<i64>("version"sv) != file_version)
        return Error::from_string_literal("The version of the list is not supported");
    auto is_complete = object.get_bool("complete"sv);
    auto origins = object.get_array("origins"sv);
    if (!is_complete.has_value() || !origins.has_value())
        return Error::from_string_literal("The list lacks a member");

    State state { .is_complete = *is_complete, .origins = {} };
    for (auto const& origin : origins->values()) {
        if (!origin.is_string())
            return Error::from_string_literal("The list has an origin that is not a string");
        state.origins.append(origin.as_string());
    }
    return state;
}

ErrorOr<void> ContainerExtensionOrigins::mutate(Function<void(State&)> const& change)
{
    TRY(Core::Directory::create(LexicalPath::dirname(m_path), Core::Directory::CreateDirectories::Yes));
    auto lock = TRY(take_container_file_lock(ByteString::formatted("{}.lock", m_path), AK::Duration::from_seconds(5)));

    // NB: A list that cannot be read starts anew as one that is not complete, which only costs a scan.
    auto read_state = read(m_path);
    auto state = read_state.is_error() ? State {} : read_state.release_value();
    change(state);

    JsonArray origins;
    for (auto const& origin : state.origins)
        origins.must_append(origin);
    JsonObject object;
    object.set("version"sv, file_version);
    object.set("complete"sv, state.is_complete);
    object.set("origins"sv, move(origins));
    return replace_container_file(m_path, object.serialized());
}

Optional<Vector<String>> ContainerExtensionOrigins::complete_list() const
{
    auto state = read(m_path);
    if (state.is_error() || !state.value().is_complete)
        return {};
    return move(state.value().origins);
}

ErrorOr<void> ContainerExtensionOrigins::add(String const& origin)
{
    // NB: An extension is added each time it loads, and is nearly always there.
    if (auto state = read(m_path); !state.is_error() && state.value().origins.contains_slow(origin))
        return {};
    auto result = mutate([&](State& state) {
        if (!state.origins.contains_slow(origin))
            state.origins.append(origin);
    });
    // NB: A list that lacks the extension must not count as complete, and without a list the next start scans.
    if (result.is_error())
        (void)Core::System::unlink(m_path);
    return result;
}

ErrorOr<void> ContainerExtensionOrigins::did_scan_containers(ReadonlySpan<String> origins_with_data, ReadonlySpan<String> origins_without_data)
{
    return mutate([&](State& state) {
        state.is_complete = true;
        state.origins.remove_all_matching([&](auto const& origin) { return origins_without_data.contains_slow(origin); });
        for (auto const& origin : origins_with_data) {
            if (!state.origins.contains_slow(origin))
                state.origins.append(origin);
        }
    });
}

}
