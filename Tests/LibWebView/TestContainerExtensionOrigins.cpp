/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ContainerExtensionOrigins.h>

using WebView::ContainerExtensionOrigins;

static auto const first = "moz-extension://6f0c1c9e-6d0a-4c55-9c4f-0f6e5f6d7a11"_string;
static auto const second = "moz-extension://0c8b2c0e-1f4e-4a53-8a52-3a3f0b1d2c33"_string;

static ByteString list_path(Test::TemporaryDirectory const& directory)
{
    return directory.path().append("Extensions/list.json"sv).string();
}

TEST_CASE(v19_list_of_extensions_is_complete_only_after_a_scan)
{
    Test::TemporaryDirectory directory { "TestContainerExtensionOrigins"sv };
    ContainerExtensionOrigins origins { list_path(directory) };
    EXPECT(!origins.complete_list().has_value());

    // An extension that loads before any scan is kept, but does not make the list one to rely on.
    MUST(origins.add(first));
    EXPECT(!origins.complete_list().has_value());
    MUST(origins.did_scan_containers(Vector { second }, {}));
    EXPECT_EQ(origins.complete_list(), (Vector { first, second }));

    // Another browser of the profile sees it, and adds each extension once.
    ContainerExtensionOrigins other { list_path(directory) };
    MUST(other.add(second));
    EXPECT_EQ(other.complete_list(), (Vector { first, second }));

    // Only what a scan did not find is dropped.
    MUST(origins.did_scan_containers(Vector { second }, Vector { first }));
    EXPECT_EQ(origins.complete_list(), (Vector { second }));
}

TEST_CASE(v19_malformed_list_of_extensions_is_not_complete)
{
    Test::TemporaryDirectory directory { "TestContainerExtensionOrigins"sv };
    ContainerExtensionOrigins origins { list_path(directory) };
    MUST(origins.did_scan_containers({}, {}));
    EXPECT(origins.complete_list().has_value());

    for (auto contents : { "{ not json"sv, "{}"sv, R"({"version":2,"complete":true,"origins":[]})"sv, R"({"version":1,"complete":true,"origins":[1]})"sv }) {
        auto file = MUST(Core::File::open(list_path(directory), Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        MUST(file->write_until_depleted(contents));
        file->close();
        EXPECT(!origins.complete_list().has_value());
    }
    MUST(origins.add(first));
    EXPECT(!origins.complete_list().has_value());
}
