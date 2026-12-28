/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/StringView.h>
#include <AK/Time.h>
#include <LibCore/File.h>

namespace WebView {

// The files that the browsers of a profile share to keep track of its containers.

// Replaces the file by a rename, so that a reader never sees a file that is half written.
ErrorOr<void> replace_container_file(ByteString const& path, StringView contents);

// Holding the returned file holds the lock. The lock is on a file of its own, since a rename replaces the shared one.
ErrorOr<NonnullOwnPtr<Core::File>> take_container_file_lock(ByteString const& lock_path, AK::Duration timeout);

}
