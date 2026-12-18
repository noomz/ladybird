/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <LibTest/TestCase.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>
#include <LibWebView/SessionKey.h>

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }
};

}

// NB: A headless run disables the database, so the container sessions here keep their data in memory. Where a
//     container keeps its data on disk is tested in TestContainerSessions.
TEST_CASE(v26_application_session_for_follows_the_session_key)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    auto default_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::DefaultSession {}));
    EXPECT_EQ(default_session.ptr(), &WebView::Application::default_session());

    auto private_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::PrivateSession {}));
    EXPECT(private_session->is_private() == WebView::IsPrivate::Yes);

    auto const& containers = WebView::Application::containers();
    EXPECT_EQ(containers.size(), 4u);
    auto first_key = WebView::SessionKey { containers[0].id };
    auto container_session = TRY_OR_FAIL(WebView::Application::session_for(first_key));
    auto container_session_again = TRY_OR_FAIL(WebView::Application::session_for(first_key));
    auto other_container_session = TRY_OR_FAIL(WebView::Application::session_for(WebView::SessionKey { containers[1].id }));

    EXPECT_EQ(container_session.ptr(), container_session_again.ptr());
    EXPECT_NE(container_session.ptr(), default_session.ptr());
    EXPECT_NE(container_session.ptr(), private_session.ptr());
    EXPECT_NE(container_session.ptr(), other_container_session.ptr());
    EXPECT(container_session->is_private() == WebView::IsPrivate::No);
    EXPECT(container_session->permission_manager);

    auto unknown_id = WebView::ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv).release_value();
    EXPECT(WebView::Application::session_for(WebView::SessionKey { unknown_id }).is_error());

    // NB: The application is torn down while the container sessions are alive.
}
