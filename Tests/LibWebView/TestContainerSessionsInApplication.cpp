/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/LexicalPath.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Container.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/SessionKey.h>
#include <LibWebView/Utilities.h>

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }
};

// NB: A view that opens no page, so that what it says of its session does not depend on the process its page would get.
class ViewWithoutPage final : public WebView::HeadlessWebView {
public:
    static ErrorOr<NonnullOwnPtr<ViewWithoutPage>> create(Core::AnonymousBuffer theme, WebView::SessionKey const& key)
    {
        auto session = TRY(WebView::Application::session_for_new_view(key));
        return adopt_own(*new ViewWithoutPage(move(theme), move(session)));
    }

private:
    ViewWithoutPage(Core::AnonymousBuffer theme, WebView::ViewSession session)
        : HeadlessWebView(move(theme), { 800, 600 }, move(session))
    {
    }
};

ErrorOr<Core::AnonymousBuffer> load_test_theme()
{
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    return Gfx::load_system_theme(theme_path.string());
}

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

TEST_CASE(v5_view_browses_in_the_session_of_its_key)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());
    auto const& containers = WebView::Application::containers();

    WebView::SessionKey const keys[] = { WebView::DefaultSession {}, WebView::PrivateSession {}, containers[0].id, containers[1].id };
    for (auto const& key : keys) {
        auto view = TRY_OR_FAIL(ViewWithoutPage::create(theme, key));
        EXPECT(view->session_key() == key);
        EXPECT_EQ(&view->session(), TRY_OR_FAIL(WebView::Application::session_for(key)).ptr());
        EXPECT(view->is_private() == WebView::is_private(key));
    }

    auto first = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[0].id));
    auto second = TRY_OR_FAIL(ViewWithoutPage::create(theme, containers[1].id));
    EXPECT_NE(&first->session(), &second->session());
    EXPECT_NE(&first->session(), &WebView::Application::default_session());
}

TEST_CASE(v26_view_of_unknown_container_fails_without_falling_back)
{
    Test::HeadlessTestEnvironment environment { "TestContainerSessionsInApplication"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(load_test_theme());

    auto unknown_id = WebView::ContainerId::from_string("7c9e6679-7425-40de-944b-e07fc1f90ae7"sv).release_value();
    EXPECT(WebView::Application::session_for_new_view(unknown_id).is_error());
    EXPECT(WebView::HeadlessWebView::try_create(theme, { 800, 600 }, unknown_id).is_error());
}
