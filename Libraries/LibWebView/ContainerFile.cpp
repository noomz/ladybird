/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/System.h>
#include <LibWebView/ContainerFile.h>

namespace WebView {

ErrorOr<void> replace_container_file(ByteString const& path, StringView contents)
{
    auto temporary_path = ByteString::formatted("{}.tmp", path);

    auto result = [&]() -> ErrorOr<void> {
        auto file = TRY(Core::File::open(temporary_path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        TRY(file->write_until_depleted(contents.bytes()));
        return {};
    }();
    if (!result.is_error())
        result = Core::System::rename(temporary_path, path);

    if (result.is_error())
        (void)Core::System::unlink(temporary_path);
    return result;
}

ErrorOr<NonnullOwnPtr<Core::File>> take_container_file_lock(ByteString const& lock_path, AK::Duration timeout)
{
    auto lock_file = TRY(Core::File::open(lock_path, Core::File::OpenMode::ReadWrite));
    auto deadline = MonotonicTime::now() + timeout;

    for (;;) {
        if (TRY(lock_file->try_lock_until_closed()))
            return lock_file;
        if (MonotonicTime::now() >= deadline)
            return Error::from_string_literal("Timed out waiting for the containers lock");
        TRY(Core::System::sleep_ms(10));
    }
}

}
