/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "../../LibWebView/PageServer.h"
#include "BrowserTest.h"
#include <AK/AnyOf.h>
#include <AK/ScopeGuard.h>
#include <AK/TemporaryChange.h>
#include <Hub/LaunchArguments.h>
#include <LibCore/File.h>
#include <LibCore/Process.h>
#include <LibCore/Promise.h>
#include <LibDatabase/Database.h>
#include <LibGfx/Bitmap.h>
#include <LibIPC/ThreadSafeMessagePoster.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/BrowserProcess.h>
#include <LibWebView/ContainerConfirmation.h>
#include <LibWebView/ExtensionCookieStores.h>
#include <Tests/LibWebView/PageServer.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/ContainerAppearance.h>
#include <UI/Qt/ContextMenus.h>
#include <UI/Qt/ExtensionInstall.h>
#include <UI/Qt/ExtensionPopover.h>
#include <UI/Qt/ExtensionSidePanel.h>
#include <UI/Qt/ExtensionWindow.h>
#include <UI/Qt/HiddenContainerTabs.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/JavaScriptDialog.h>
#include <UI/Qt/LadybirdButton.h>
#include <UI/Qt/PermissionPromptPopover.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/RemoteContainers.h>
#include <UI/Qt/RemoteDownloads.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TemporaryContainers.h>
#include <UI/Qt/VerticalTextCursor.h>
#include <UI/Qt/WebContentView.h>
#include <UI/Qt/WindowControlButton.h>

#include <QAction>
#include <QBitmap>
#include <QCheckBox>
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDialogButtonBox>
#include <QDir>
#include <QEnterEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPointer>
#include <QPushButton>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QShortcutEvent>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QWindow>
#include <QtCore/qtestsupport_core.h>
#include <QtGui/qtestsupport_gui.h>
#include <QtWidgets/qtestsupport_widgets.h>

using namespace Ladybird;

static void load_html(WebContentView& view, StringView html)
{
    view.load(URL::create_with_data("text/html;charset=utf-8"sv, html));
}

#if defined(AK_OS_MACOS)
void qt_set_sequence_auto_mnemonic(bool);
#endif

static constexpr auto popup_extension_id = "popup@example.test"sv;

// An extension with a popup that titles its toolbar button with the cookie store of the tab that the popup is of, and a
// sidebar that is all one link to a new tab.
static void write_popup_extension(QDir const& directory)
{
    auto write = [&](char const* name, char const* contents) {
        QFile file(directory.filePath(name));
        VERIFY(file.open(QIODevice::WriteOnly));
        VERIFY(file.write(contents) > 0);
    };
    write("manifest.json", R"json({
        "manifest_version": 2,
        "name": "Popup",
        "version": "1.0",
        "browser_specific_settings": { "gecko": { "id": "popup@example.test" } },
        "permissions": ["tabs"],
        "browser_action": { "default_title": "Popup", "default_popup": "popup.html" },
        "sidebar_action": { "default_panel": "sidebar.html", "open_at_install": false }
    })json");
    write("sidebar.html", R"html(<!DOCTYPE html><title>Sidebar</title><a href="popup.html" target="_blank" style="position: fixed; inset: 0">Open</a>)html");
    write("popup.html", R"html(<!DOCTYPE html><p>Popup</p><script src="popup.js"></script>)html");
    write("popup.js", R"js(browser.tabs.query({ active: true, currentWindow: true }).then(([tab]) =>
        browser.browserAction.setTitle({ title: tab.cookieStoreId }));)js");
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    auto slow_popup_path = ak_string_from_qstring(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/slow-popup"));
    auto dialog_path = ak_string_from_qstring(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/dialog-popup"));
    auto large_popup_path = ak_string_from_qstring(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/large-popup"));
    auto new_tab_path = ak_string_from_qstring(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/new-tab"));
    auto commands_path = ak_string_from_qstring(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/shortcuts"));
    QTemporaryDir extension_directory;
    VERIFY(extension_directory.isValid());
    write_popup_extension(QDir { extension_directory.path() });
    auto extension_path = ak_byte_string_from_qstring(extension_directory.path());
    // The first "--" is the value of an option. Only the second separates the URLs from the options.
    Array argument_strings {
        arguments.strings[0],
        "--test-mode"sv,
        "--load-extension"sv,
        slow_popup_path.bytes_as_string_view(),
        "--load-extension"sv,
        commands_path.bytes_as_string_view(),
        "--load-extension"sv,
        dialog_path.bytes_as_string_view(),
        "--load-extension"sv,
        large_popup_path.bytes_as_string_view(),
        "--load-extension"sv,
        new_tab_path.bytes_as_string_view(),
        "--load-extension"sv,
        extension_path.view(),
        "--screenshot-path"sv,
        "--"sv,
        "--"sv,
        "about:blank"sv,
    };
    return Test::run_browser_tests(arguments, argument_strings);
}

TEST_CASE(hub_startup_options_are_not_treated_as_urls_after_double_dash)
{
    auto const& urls = Application::browser_options().raw_urls;
    EXPECT_EQ(urls.size(), 1u);
    if (!urls.is_empty())
        EXPECT_EQ(urls.first(), "about:blank"sv);
}

TEST_CASE(hub_launch_skips_required_option_values)
{
    auto launch = Hub::LaunchArguments::inspect(Array { "--profile"sv, "--"sv, "--headless=text"sv, "about:blank"sv });
    EXPECT(launch.headless);
    EXPECT_EQ(launch.options_end, 4u);

    launch = Hub::LaunchArguments::inspect(Array { "--headless=text"sv, "--profile"sv, "--"sv, "--ui-pid=123"sv, "--"sv, "--ui-pid=456"sv });
    EXPECT(launch.headless);
    EXPECT_EQ(launch.options_end, 4u);
    EXPECT_EQ(launch.ui_process_id.value_or(0), 123);

    launch = Hub::LaunchArguments::inspect(Array { "--load-extension"sv, "--headless"sv, "-C"sv, "--ui-pid=123"sv, "--"sv, "--headless=text"sv });
    EXPECT(!launch.headless);
    EXPECT_EQ(launch.options_end, 4u);
    EXPECT(!launch.ui_process_id.has_value());
}

TEST_CASE(only_a_positive_pid_from_the_last_ui_option_starts_a_watcher)
{
    auto launch = Hub::LaunchArguments::inspect(Array { "--ui-pid=123"sv, "--ui-info=ff"sv, "--ui-pid"sv, "456"sv });
    EXPECT_EQ(launch.ui_process_id.value_or(0), 456);
    for (auto invalid : { "--ui-pid=-1"sv, "--ui-pid=0"sv, "--ui-pid=2147483648"sv, "--ui-pid="sv, "--ui-pid=1foo"sv }) {
        launch = Hub::LaunchArguments::inspect(Array { "--ui-pid=123"sv, invalid });
        EXPECT(!launch.ui_process_id.has_value());
    }
}

TEST_CASE(second_launch_window_selection)
{
    using WebView::BrowserProcess;
    using WebView::NewWindow;

    Vector<ByteString> urls;
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::No), NewWindow::Yes);
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::Yes), NewWindow::Yes);
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::Private), NewWindow::Private);

    urls.append("about:blank");
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::No), NewWindow::No);
    urls.append("about:version");
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::No), NewWindow::No);
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::Yes), NewWindow::Yes);
    EXPECT_EQ(BrowserProcess::window_for_handover(urls, NewWindow::Private), NewWindow::Private);
}

TEST_CASE(resize_cursor_after_releasing_the_right_button)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.setGeometry(20, 20, 650, 500);
    if constexpr (use_native_macos_window_controls())
        window.view().setAttribute(Qt::WA_TransparentForMouseEvents);
    VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow(); }));
    auto edge = window.mapToGlobal(QPoint(1, window.height() / 2));
    QCursor::setPos(edge);
    VERIFY(QTest::qWaitFor([&] { return window.underMouse(); }));
    QtGuiTest::synthesizeMouseEvent(edge, Qt::RightButton, Qt::RightButton, QEvent::MouseButtonPress, Qt::NoModifier);
    edge.ry() += 10;
    QtGuiTest::synthesizeMouseEvent(edge, Qt::RightButton, Qt::NoButton, QEvent::MouseMove, Qt::NoModifier);
    EXPECT_EQ(QApplication::mouseButtons(), Qt::RightButton);
    QtGuiTest::synthesizeMouseEvent(edge, Qt::NoButton, Qt::RightButton, QEvent::MouseButtonRelease, Qt::NoModifier);
    auto* cursor = QApplication::overrideCursor();
    if constexpr (use_native_macos_window_controls())
        EXPECT(!cursor);
    else
        EXPECT(cursor && cursor->shape() == Qt::SizeHorCursor);

    QCursor::setPos(window.mapToGlobal(window.rect().center()));
    window.hide();
}

TEST_CASE(resize_cursor_on_reactivation_with_a_stationary_pointer)
{
    auto& other = Application::the().new_window({ URL::about_blank() });
    other.move(800, 20);
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.setGeometry(20, 20, 650, 500);
    VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow(); }));
    auto edge = window.mapToGlobal(QPoint(1, window.height() / 2));
    QCursor::setPos(edge);
    VERIFY(QTest::qWaitFor([&] { return window.underMouse(); }));

    other.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return other.isActiveWindow(); }));
    EXPECT(!QApplication::overrideCursor());
    window.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow(); }));
    QTest::qWait(100);
    EXPECT_EQ(QCursor::pos(), edge);
    auto* cursor = QApplication::overrideCursor();
    if constexpr (use_native_macos_window_controls())
        EXPECT(!cursor);
    else
        EXPECT(cursor && cursor->shape() == Qt::SizeHorCursor);

    QCursor::setPos(window.mapToGlobal(window.rect().center()));
    window.hide();
    other.hide();
}

#if !defined(AK_OS_MACOS)
// A window checks its resize cursor against the real pointer shortly after it's activated. A test that only sends
// synthetic pointer events keeps the real pointer off its windows, so that the check can't clear the cursor.
static void move_real_pointer_off_windows()
{
    QCursor::setPos(-1000, -1000);
}

static void move_pointer(QWidget& widget, QPoint position)
{
    QMouseEvent move(QEvent::MouseMove, position, widget.mapToGlobal(position), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &move);
    QCoreApplication::processEvents();
}

static void expect_override_cursor(Qt::CursorShape shape)
{
    auto* cursor = QApplication::overrideCursor();
    EXPECT(cursor && cursor->shape() == shape);
}

TEST_CASE(resize_cursor_follows_the_pointer_between_windows)
{
    move_real_pointer_off_windows();
    auto& first = Application::the().new_window({ URL::about_blank() });
    auto& second = Application::the().new_window({ URL::about_blank() });
    first.setMouseTracking(true);
    second.setMouseTracking(true);
    QTest::qWait(100);
    QPoint right { first.width() - 1, first.height() / 2 };
    QPoint left { 1, second.height() / 2 };
    auto& view = second.view();
    auto center = view.rect().center();

    move_pointer(first, right);
    expect_override_cursor(Qt::SizeHorCursor);
    QEnterEvent enter(center, view.mapTo(&second, center), view.mapToGlobal(center));
    QApplication::sendEvent(&view, &enter);
    QCoreApplication::processEvents();
    EXPECT(!QApplication::overrideCursor());

    move_pointer(first, right);
    move_pointer(second, left);
    expect_override_cursor(Qt::SizeHorCursor);
    move_pointer(view, center);
    EXPECT(!QApplication::overrideCursor());

    first.hide();
    second.hide();
}

TEST_CASE(resize_cursor_clears_on_leave_and_stays_clear_after_deactivation)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.setGeometry(20, 20, 650, 500);
    window.setMouseTracking(true);
    QTest::qWait(100);
    QPoint edge { window.width() - 1, window.height() / 2 };
    QCursor::setPos(window.mapToGlobal(edge));
    move_pointer(window, edge);
    expect_override_cursor(Qt::SizeHorCursor);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&window, &leave);
    QCoreApplication::processEvents();
    EXPECT_EQ(window.mapFromGlobal(QCursor::pos()), edge);
    EXPECT(!QApplication::overrideCursor());

    auto& other = Application::the().new_window({ URL::about_blank() });
    other.move(800, 20);
    VERIFY(QTest::qWaitFor([&] { return !window.isActiveWindow(); }));
    QEvent activate(QEvent::WindowActivate);
    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(&window, &activate);
    QApplication::sendEvent(&window, &deactivate);
    QTest::qWait(100);
    EXPECT(!QApplication::overrideCursor());
    QCursor::setPos(other.mapToGlobal(other.rect().center()));
    other.hide();
    window.hide();
}

TEST_CASE(resize_cursor_on_window_edges_and_controls)
{
    move_real_pointer_off_windows();
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.setMouseTracking(true);
    QTest::qWait(100);
    auto rect = window.rect();
    auto center = rect.center();
    move_pointer(window, { center.x(), rect.top() });
    expect_override_cursor(Qt::SizeVerCursor);
    move_pointer(window, { center.x(), rect.bottom() });
    expect_override_cursor(Qt::SizeVerCursor);
    for (auto corner : { rect.topLeft(), rect.bottomRight() }) {
        move_pointer(window, corner);
        expect_override_cursor(Qt::SizeFDiagCursor);
    }
    for (auto corner : { rect.topRight(), rect.bottomLeft() }) {
        move_pointer(window, corner);
        expect_override_cursor(Qt::SizeBDiagCursor);
    }

    WindowControlButton button(ControlButton::Close, {}, { 16, 16 }, { 40, 32 }, &window);
    button.move(window.width() - button.width(), 0);
    move_pointer(button, button.rect().center());
    EXPECT(!QApplication::overrideCursor());
    move_pointer(button, { button.width() - 1, button.height() / 2 });
    expect_override_cursor(Qt::SizeHorCursor);

    window.showMaximized();
    move_pointer(window, { 1, center.y() });
    EXPECT(!QApplication::overrideCursor());
    window.showFullScreen();
    move_pointer(window, { 1, center.y() });
    EXPECT(!QApplication::overrideCursor());
    window.showNormal();
    auto decorations = WebView::ConfigVariableID::UseClientSideWindowDecorations;
    Application::settings().set_config_variable(decorations, false);
    move_pointer(window, { 1, center.y() });
    EXPECT(!QApplication::overrideCursor());
    Application::settings().set_config_variable(decorations, true);
    window.hide();
}

TEST_CASE(resize_cursor_yields_to_grabs_and_drag_cursors)
{
    move_real_pointer_off_windows();
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.setMouseTracking(true);
    QTest::qWait(100);
    QPoint edge { window.width() - 1, window.height() / 2 };
    QWidget drag_region(&window);
    drag_region.setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    drag_region.move(window.rect().center());
    for (auto* target : { static_cast<QWidget*>(&window), &drag_region }) {
        move_pointer(window, edge);
        expect_override_cursor(Qt::SizeHorCursor);
        auto position = target == &window ? edge : drag_region.rect().center();
        QMouseEvent press(QEvent::MouseButtonPress, position, target->mapToGlobal(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &press);
        QCoreApplication::processEvents();
        EXPECT(!QApplication::overrideCursor());
    }

    move_pointer(window, edge);
    expect_override_cursor(Qt::SizeHorCursor);
    QWidget popup(&window, Qt::Popup);
    popup.show();
    QCoreApplication::processEvents();
    EXPECT(!QApplication::overrideCursor());
    popup.hide();

    move_pointer(window, window.rect().center());
    for (auto shape : { Qt::DragMoveCursor, Qt::SizeHorCursor }) {
        QApplication::setOverrideCursor(shape);
        move_pointer(window, edge);
        expect_override_cursor(shape);
        move_pointer(window, window.rect().center());
        expect_override_cursor(shape);
        QApplication::restoreOverrideCursor();
        EXPECT(!QApplication::overrideCursor());
    }
    window.hide();
}
#endif

#if defined(AK_OS_MACOS)
TEST_CASE(second_launch_from_dock)
{
    auto& application = Application::the();
    Vector<QPointer<QWidget>> other_windows;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (is<BrowserWindow>(*widget) && widget->isVisible()) {
            widget->hide();
            other_windows.append(widget);
        }
    }

    QEvent activate(QEvent::ApplicationActivate);
    QApplication::sendEvent(qApp, &activate);
    QPointer<BrowserWindow> first = application.active_window_if_any();
    VERIFY(first);
    EXPECT(first->isVisible());
    EXPECT_EQ(first->tab_count(), 1);

    QPointer<BrowserWindow> second = &application.new_window({ URL::about_blank() });
    second->showMinimized();
    VERIFY(second->isMinimized());
    QApplication::sendEvent(qApp, &activate);
    EXPECT_EQ(application.active_window_if_any(), second.data());
    EXPECT(second->isMinimized());
    EXPECT_EQ(first->tab_count(), 1);

    first->showMinimized();
    VERIFY(first->isMinimized());
    QApplication::sendEvent(qApp, &activate);
    EXPECT_EQ(application.active_window_if_any(), second.data());
    EXPECT(first->isMinimized());
    EXPECT(!second->isMinimized());
    EXPECT_EQ(second->tab_count(), 1);
    EXPECT(QTest::qWaitFor([&] { return first->view().title() == "Extension new tab"_utf16; }));

    first->deleteLater();
    second->deleteLater();
    EXPECT(QTest::qWaitFor([&] { return !first && !second; }));
    for (auto& other : other_windows) {
        if (other)
            other->show();
    }
}
#endif

static BrowserWindow& new_window_with_blank_tabs(size_t count)
{
    auto& window = Application::the().new_window({});
    for (size_t i = 0; i < count; ++i)
        window.create_new_tab(i == 0 ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
    return window;
}

static auto delete_after_test(BrowserWindow& window)
{
    return ScopeGuard([window = QPointer { &window }] { delete window.data(); });
}

static void drag_tab_to_position(BrowserWindow& window, QPoint start, QPoint destination, Function<void()> const& before_release = {})
{
    auto* bar = window.tab_widget().tab_bar();
    QMouseEvent press(QEvent::MouseButtonPress, start, bar->mapToGlobal(start), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(bar, &press);

    // NB: The drag starts at the cursor, which a synthetic mouse move leaves in place.
    auto global_destination = bar->mapToGlobal(destination);
    QCursor::setPos(global_destination);
    QMouseEvent move(QEvent::MouseMove, destination, global_destination, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(bar, &move);
    if (before_release)
        before_release();

    QMouseEvent release(QEvent::MouseButtonRelease, destination, global_destination, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(bar, &release);
}

static void drag_tab(BrowserWindow& window, int index, int target_index, Function<void()> const& before_release = {})
{
    auto* bar = window.tab_widget().tab_bar();
    drag_tab_to_position(window, bar->tabRect(index).center(), bar->tabRect(target_index).center(), before_release);
}

static QAction& tab_menu_action(Tab& tab, QString const& label)
{
    auto& menu = *tab.context_menu();
    menu.aboutToShow();
    for (auto* action : menu.actions()) {
        if (action->text().remove('&') == label)
            return *action;
    }
    warnln("No menu action with the label '{}'", label);
    VERIFY_NOT_REACHED();
}

static void set_new_tab_page(URL::URL const& url)
{
    Application::settings().apply_changes(ByteString::formatted(R"({{"newTabPageURL":"{}"}})", url));
}

TEST_CASE(extension_new_tab_page_at_startup_in_new_windows_and_on_home)
{
    auto& application = Application::the();
    auto& settings = Application::settings();
    auto original = settings.new_tab_page_url();
    ScopeGuard restore([&] { set_new_tab_page(original); });

    auto custom = URL::Parser::basic_parse("data:text/html,<title>Custom</title>"sv).release_value();
    for (auto const& configured : { URL::about_newtab(), custom }) {
        set_new_tab_page(configured);
        auto expected_title = configured == custom ? "Custom"_utf16 : "Extension new tab"_utf16;
        auto check_page = [&](BrowserWindow& window) {
            EXPECT(QTest::qWaitFor([&] { return window.view().title() == expected_title && !window.view().is_loading(); }));
            EXPECT(window.current_tab()->url_is_hidden());
            EXPECT_EQ(window.focusWidget(), &window.current_tab()->location_edit());
        };

        auto& startup = application.new_window({ configured });
        auto close_startup = delete_after_test(startup);
        check_page(startup);

        auto& window = application.open_new_window(WebView::IsPrivate::No);
        auto close_window = delete_after_test(window);
        check_page(window);

        window.view().load(URL::about_blank());
        VERIFY(QTest::qWaitFor([&] { return window.view().url() == URL::about_blank() && !window.view().is_loading(); }));
        application.navigate_home_action()->trigger();
        EXPECT(QTest::qWaitFor([&] { return window.view().title() == expected_title && !window.view().is_loading(); }));

        application.open_startup_tabs(window, { configured });
        check_page(window);
    }

    set_new_tab_page(URL::about_newtab());
    auto& private_window = application.open_new_window(WebView::IsPrivate::Yes);
    auto close_private_window = delete_after_test(private_window);
    EXPECT(QTest::qWaitFor([&] { return private_window.view().url() == URL::about_newtab(); }));
}

TEST_CASE(new_tab_from_tab_menu_focuses_the_address_bar)
{
    auto& window = Application::the().new_window({ URL::about_blank(), URL::about_blank() });
    window.activate_tab(1);

    auto* new_tab_action = window.tab_at(0)->context_menu()->actions().first();
    new_tab_action->trigger();

    EXPECT_EQ(window.tab_count(), 3);
    EXPECT_EQ(window.current_tab(), window.tab_at(1));
    EXPECT_EQ(window.focusWidget(), &window.current_tab()->location_edit());
    EXPECT(window.current_tab()->url_is_hidden());

    // An extension can move the new tab as soon as it opens.
    auto* opened_tab = window.current_tab();
    window.move_tab(1, 2);
    EXPECT_EQ(window.current_tab(), opened_tab);
    EXPECT_EQ(window.focusWidget(), &opened_tab->location_edit());
}

static bool menu_shows(QMenu const& menu, QAction const& application_action)
{
    return any_of(menu.actions(), [&](auto const* action) { return action->text() == application_action.text(); });
}

TEST_CASE(page_menu_shows_copy_for_selected_white_space)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    WebView::ContextMenuRequest request;
    request.has_selection = true;
    auto& menu = create_context_menu(window.view(), request);

    EXPECT(menu_shows(menu, *Application::the().copy_selection_action()));
    EXPECT(!menu_shows(menu, *Application::the().reload_action()));
    menu.deleteLater();
}

static WebView::SessionKey first_container(BrowserWindow const& window)
{
    auto const& containers = window.container_state().containers;
    VERIFY(!containers.is_empty());
    return containers.first().id;
}

// The session the Hub made the view of the tab in, which is what its pages use.
static URL::URL unreachable_url(StringView path)
{
    return URL::Parser::basic_parse(MUST(String::formatted("http://127.0.0.1:1/{}", path))).release_value();
}

static Optional<WebView::SessionKey> session_in_hub(Tab& tab)
{
    VERIFY(tab.is_loaded());
    return HubConnection::the().view_session_key(tab.view().view_id());
}

static QMenu* file_container_menu(BrowserWindow& window)
{
    auto* file_menu = window.menuBar()->actions().first()->menu();
    VERIFY(file_menu);
    for (auto* action : file_menu->actions()) {
        if (action->text().remove('&') == "New Container Tab")
            return action->menu();
    }
    return nullptr;
}

static QMenu* link_container_menu(QMenu& menu)
{
    for (auto* action : menu.actions()) {
        if (action->text() == "Open Link in New Container Tab")
            return action->menu();
    }
    return nullptr;
}

static QAction& action_with_text(QMenu& menu, QString const& text)
{
    for (auto* action : menu.actions()) {
        if (action->text() == text)
            return *action;
    }
    VERIFY_NOT_REACHED();
}

static QList<BrowserWindow*> browser_windows()
{
    QList<BrowserWindow*> windows;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* window = qobject_cast<BrowserWindow*>(widget))
            windows.append(window);
    }
    return windows;
}

// Does what opens a window by way of the Hub, and returns that window.
static BrowserWindow& window_opened_by(Function<void()> open_window)
{
    auto windows_before = browser_windows();
    BrowserWindow* opened = nullptr;
    open_window();
    VERIFY(QTest::qWaitFor([&] {
        for (auto* window : browser_windows()) {
            if (!windows_before.contains(window))
                opened = window;
        }
        return opened != nullptr;
    }));
    return *opened;
}

static BrowserWindow& window_opened_by(QAction& action)
{
    return window_opened_by([&] { action.trigger(); });
}

static QMenu* reopen_in_container_menu(BrowserWindow& window, Tab& tab)
{
    auto* menu = tab.context_menu();
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    for (auto* action : menu->actions()) {
        if (action->text() == "Reopen in Container")
            return action->menu();
    }
    return nullptr;
}

TEST_CASE(v22_extension_popup_opens_over_a_container_tab_and_sees_its_store)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto& tab = window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    auto action = [] {
        return extension_actions().first_matching([](auto const& action) { return action.extension_id == popup_extension_id; });
    };
    // NB: The Hub tells of the toolbar buttons only once the UI showed its first windows, which main() tells it.
    HubConnection::the().async_ui_did_start();
    EXPECT(QTest::qWaitFor([&] { return action().has_value() && !tab.view().is_loading(); }));

    HubConnection::the().async_extension_action_clicked(tab.view().view_id(), MUST(String::from_utf8(popup_extension_id)), false);
    auto popup = [&] { return window.findChild<QWidget*>("LadybirdExtensionPopover"); };
    EXPECT(QTest::qWaitFor([&] { return popup() && popup()->isVisible(); }));
    auto store_id = WebView::ExtensionCookieStores::id_of(container);
    EXPECT(QTest::qWaitFor([&] { return action().has_value() && action()->state.title == store_id; }));
    if (auto* popover = QApplication::activePopupWidget())
        popover->close();
}

TEST_CASE(v11_tab_menu_reopens_http_tab_in_container_with_new_view_and_fresh_history)
{
    auto first_url = URL::Parser::basic_parse("http://127.0.0.1:1/first"sv).release_value();
    auto second_url = URL::Parser::basic_parse("http://127.0.0.1:1/second"sv).release_value();
    auto& window = Application::the().new_window({ first_url });
    auto const& containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == first_url && !window.view().is_loading(); }));

    window.current_tab()->navigate(second_url);
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == second_url && !window.view().is_loading(); }));
    QPointer<Tab> old_tab = window.current_tab();
    VERIFY(old_tab);
    EXPECT(old_tab->view().session_history_snapshot()->entries.size() >= 2);
    auto old_view_id = old_tab->view().view_id();

    auto* submenu = reopen_in_container_menu(window, *old_tab);
    VERIFY(submenu);
    EXPECT(submenu->menuAction()->isVisible());
    auto actions = submenu->actions();
    VERIFY(static_cast<size_t>(actions.size()) == containers.size());
    for (size_t i = 0; i < containers.size(); ++i) {
        EXPECT(unescape_ampersands(actions.at(i)->text()) == qstring_from_ak_string(containers[i].name));
        EXPECT(!actions.at(i)->icon().isNull());
    }

    actions.first()->trigger();
    EXPECT(window.isVisible());
    VERIFY(window.tab_count() == 1);
    auto* new_tab = window.current_tab();
    VERIFY(new_tab);
    EXPECT(new_tab != old_tab.data());
    EXPECT(new_tab->view().view_id() != old_view_id);
    WebView::SessionKey chosen { containers.first().id };
    EXPECT(new_tab->session_key() == chosen);
    EXPECT(session_in_hub(*new_tab) == chosen);
    EXPECT(QTest::qWaitFor([&] { return !old_tab && !RemoteView::find(old_view_id); }));
    EXPECT(QTest::qWaitFor([&] { return new_tab->view().url() == second_url && !new_tab->view().is_loading(); }));
    EXPECT_EQ(new_tab->view().session_history_snapshot()->entries.size(), 1u);

    auto* label = new_tab->location_edit().findChild<QLabel*>("LadybirdLocationContainer");
    VERIFY(label);
    EXPECT(label->isVisible());
    EXPECT(label->text() == qstring_from_ak_string(containers.first().name));
}

TEST_CASE(v11_reopen_in_container_switches_containers_and_back_to_no_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto const& containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);

    auto https_url = URL::Parser::basic_parse("https://127.0.0.1:1/page"sv).release_value();
    auto& container_tab = window.new_tab_from_url(https_url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), containers.first().id);
    EXPECT(QTest::qWaitFor([&] { return container_tab.view().url() == https_url && !container_tab.view().is_loading(); }));
    window.pin_tab(container_tab);
    VERIFY(window.tab_index(&container_tab) == 0);
    auto* other_tab = window.tab_at(1);
    window.activate_tab(1);
    VERIFY(window.current_tab() == other_tab);

    QPointer<Tab> first_tab = &container_tab;
    auto first_view_id = container_tab.view().view_id();
    auto* submenu = reopen_in_container_menu(window, container_tab);
    VERIFY(submenu);
    EXPECT(submenu->menuAction()->isVisible());
    auto actions = submenu->actions();
    // "No Container", separator, and every container other than the tab's current one.
    VERIFY(static_cast<size_t>(actions.size()) == containers.size() + 1);
    EXPECT(actions.at(0)->text() == "No Container");
    EXPECT(actions.at(1)->isSeparator());
    for (size_t i = 1; i < containers.size(); ++i)
        EXPECT(unescape_ampersands(actions.at(static_cast<qsizetype>(i) + 1)->text()) == qstring_from_ak_string(containers[i].name));

    actions.last()->trigger();
    VERIFY(window.tab_count() == 2);
    EXPECT_EQ(window.current_tab(), other_tab);
    auto* switched_tab = window.tab_at(0);
    VERIFY(switched_tab);
    EXPECT(switched_tab != first_tab.data());
    EXPECT(switched_tab->is_pinned());
    WebView::SessionKey second_container { containers.last().id };
    EXPECT(switched_tab->session_key() == second_container);
    EXPECT(session_in_hub(*switched_tab) == second_container);
    EXPECT(QTest::qWaitFor([&] { return !first_tab && !RemoteView::find(first_view_id); }));
    EXPECT(QTest::qWaitFor([&] { return switched_tab->view().url() == https_url; }));

    window.activate_tab(0);
    QPointer<Tab> second_tab = switched_tab;
    auto* back_submenu = reopen_in_container_menu(window, *switched_tab);
    VERIFY(back_submenu);
    EXPECT(back_submenu->menuAction()->isVisible());
    EXPECT(back_submenu->actions().first()->text() == "No Container");
    back_submenu->actions().first()->trigger();
    VERIFY(window.tab_count() == 2);
    auto* default_tab = window.tab_at(0);
    VERIFY(default_tab);
    EXPECT_EQ(window.current_tab(), default_tab);
    EXPECT(default_tab->is_pinned());
    EXPECT(default_tab->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(session_in_hub(*default_tab) == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(!default_tab->location_edit().findChild<QLabel*>("LadybirdLocationContainer"));
    EXPECT(QTest::qWaitFor([&] { return !second_tab; }));

    // A deferred (unloaded) http(s) tab can also be reopened in a container.
    auto deferred_url = URL::Parser::basic_parse("http://127.0.0.1:1/deferred"sv).release_value();
    auto& deferred_tab = window.create_deferred_tab(deferred_url, BrowserWindow::TabLocation::end());
    VERIFY(!deferred_tab.is_loaded());
    QPointer<Tab> old_deferred = &deferred_tab;
    auto* deferred_submenu = reopen_in_container_menu(window, deferred_tab);
    VERIFY(deferred_submenu);
    EXPECT(deferred_submenu->menuAction()->isVisible());
    deferred_submenu->actions().first()->trigger();
    VERIFY(window.tab_count() == 3);
    auto* reopened_deferred = window.tab_at(2);
    VERIFY(reopened_deferred);
    WebView::SessionKey first_container_key { containers.first().id };
    EXPECT(reopened_deferred->session_key() == first_container_key);
    EXPECT(session_in_hub(*reopened_deferred) == first_container_key);
    EXPECT(QTest::qWaitFor([&] { return !old_deferred && reopened_deferred->view().url() == deferred_url; }));
}

TEST_CASE(v11_reopen_in_container_menu_is_http_and_https_only)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto expect_no_reopen = [&](Tab& tab) {
        auto* submenu = reopen_in_container_menu(window, tab);
        VERIFY(submenu);
        EXPECT(!submenu->menuAction()->isVisible());
        EXPECT(submenu->actions().isEmpty());
        auto before_view_id = tab.view().view_id();
        auto before_count = window.tab_count();
        window.reopen_tab_in_session(tab, container);
        EXPECT_EQ(window.tab_count(), before_count);
        EXPECT_EQ(tab.view().view_id(), before_view_id);
    };

    expect_no_reopen(*window.current_tab());

    for (auto url_string : { "about:settings"sv, "data:text/html,NonHttp"sv, "file:///tmp/ladybird-reopen-test.html"sv }) {
        auto url = URL::Parser::basic_parse(url_string).release_value();
        auto& tab = window.new_tab_from_url(url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
        EXPECT(QTest::qWaitFor([&] { return tab.view().url() == url; }));
        expect_no_reopen(tab);
    }

    auto& blank_container_tab = window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    auto* submenu = reopen_in_container_menu(window, blank_container_tab);
    VERIFY(submenu);
    EXPECT(!submenu->menuAction()->isVisible());
    EXPECT(submenu->actions().isEmpty());
}

TEST_CASE(v10_private_tab_context_menu_has_no_reopen_in_container)
{
    auto& normal_window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(normal_window);
    auto url = URL::Parser::basic_parse("http://127.0.0.1:1/private"sv).release_value();
    auto& private_window = Application::the().new_window({ url }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    EXPECT(QTest::qWaitFor([&] { return private_window.view().url() == url; }));

    auto& tab = *private_window.current_tab();
    EXPECT(!reopen_in_container_menu(private_window, tab));
    for (auto* action : tab.context_menu()->actions())
        EXPECT(!action->text().contains("Container"));

    auto view_id = tab.view().view_id();
    private_window.reopen_tab_in_session(tab, container);
    EXPECT_EQ(private_window.tab_count(), 1);
    EXPECT_EQ(private_window.current_tab(), &tab);
    EXPECT_EQ(tab.view().view_id(), view_id);
    EXPECT(session_in_hub(tab) == WebView::SessionKey { WebView::PrivateSession {} });
}

// A menu that shows its items only, as the Hub has no navigation for them.
static QMenu& link_context_menu(BrowserWindow& window, URL::URL const& url)
{
    WebView::ContextMenuRequest request;
    request.kind = WebView::ContextMenuKind::Link;
    request.link_url = url;
    return create_context_menu(window.view(), request);
}

// Loads a page that a link fills in the active tab, and right-clicks the link. The Hub keeps the navigation of the link
// for the menu of the page only, so choosing an item of another menu would open nothing.
static void choose_from_menu_of_link_in_page(BrowserWindow& window, URL::URL const& url, Function<void(QMenu&)> choose)
{
    auto& view = window.view();
    auto page = MUST(String::formatted("data:text/html,<title>Link</title><a href='{}' style='position:fixed;inset:0'>Link</a>", url));
    view.load(URL::Parser::basic_parse(page).release_value());
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Link"_utf16 && !view.is_loading(); }));

    // Showing the menu runs an event loop of its own, so a timer has to choose from it.
    bool did_choose = false;
    QTimer menu_timer;
    QObject::connect(&menu_timer, &QTimer::timeout, [&] {
        QPointer menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu || did_choose)
            return;
        menu->close();
        if (menu->title() != "Link Context Menu")
            return;
        did_choose = true;
        choose(*menu);
    });
    menu_timer.start(10);

    // The page may get its first layout only after it has loaded.
    for (int attempt = 0; attempt < 10 && !did_choose; ++attempt) {
        auto position = QPointF { view.rect().center() };
        QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &release);
        (void)QTest::qWaitFor([&] { return did_choose; }, 1000);
    }
    VERIFY(did_choose);
}

TEST_CASE(v24_link_menu_opens_in_the_chosen_container_in_the_background)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    window.open_new_tab(BrowserWindow::TabLocation::end(), containers.first().id);
    auto* opener = window.current_tab();
    auto url = URL::Parser::basic_parse("http://127.0.0.1:1/link"sv).release_value();
    auto& hub = HubConnection::the();
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = containers.first().id, .never_ask = true };
    hub.async_set_site_assignment(assignment.host_key, {}, assignment.container, true);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.contains_slow(assignment); }));
    WebView::SessionKey chosen { containers.last().id };
    choose_from_menu_of_link_in_page(window, url, [](QMenu& page_menu) {
        auto* menu = link_container_menu(page_menu);
        VERIFY(menu);
        menu->actions().last()->trigger();
    });
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 3; }));
    EXPECT_EQ(window.current_tab(), opener);
    auto& tab = *window.tab_at(2);
    EXPECT(tab.session_key() == chosen);
    window.activate_tab(2);
    EXPECT(session_in_hub(tab) == chosen);
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == url && !window.view().is_loading(); }));
    EXPECT(session_in_hub(*window.current_tab()) == chosen);
    hub.async_remove_site_assignment(assignment.host_key, {});
    EXPECT(QTest::qWaitFor([&] { return !window.container_state().site_assignments.contains_slow(assignment); }));
}

TEST_CASE(v5_selected_url_opens_in_the_chosen_session_in_the_hub)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    WebView::ContextMenuRequest request;
    request.selected_text = "http://127.0.0.1:1/selected"_string;
    auto* menu = link_container_menu(create_context_menu(window.view(), request));
    VERIFY(menu);
    menu->actions().first()->trigger();
    VERIFY(window.tab_count() == 2);
    auto& tab = *window.tab_at(1);
    EXPECT(tab.session_key() == container);
    EXPECT(session_in_hub(tab) == container);
    auto url = URL::Parser::basic_parse(*request.selected_text).release_value();
    EXPECT(QTest::qWaitFor([&] { return tab.view().url() == url; }));
}

TEST_CASE(v6_ordinary_link_menu_inherits_the_opener_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    choose_from_menu_of_link_in_page(window, URL::about_blank(), [](QMenu& menu) {
        VERIFY(menu.actions().first()->text() == "Open Link in New Tab");
        menu.actions().first()->trigger();
    });
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 3; }));
    EXPECT_EQ(window.current_tab(), window.tab_at(1));
    EXPECT(session_in_hub(*window.tab_at(2)) == container);
}

TEST_CASE(v6_link_opened_in_a_new_window_inherits_the_opener_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto url = URL::Parser::basic_parse("http://127.0.0.1:1/window"sv).release_value();

    // A tab of the default session opens windows of the default session.
    auto open_from_link_menu = [&](QString const& text) -> BrowserWindow& {
        return window_opened_by([&] {
            choose_from_menu_of_link_in_page(window, url, [&](QMenu& menu) { action_with_text(menu, text).trigger(); });
        });
    };
    auto& default_window = open_from_link_menu("Open Link in New Window");
    EXPECT(session_in_hub(*default_window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });

    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    auto& container_window = open_from_link_menu("Open Link in New Window");
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT_EQ(container_window.is_private(), WebView::IsPrivate::No);
    VERIFY(container_window.tab_count() == 1);
    EXPECT(container_window.current_tab()->session_key() == container);
    EXPECT(session_in_hub(*container_window.current_tab()) == container);
    EXPECT(QTest::qWaitFor([&] { return container_window.view().url() == url; }));

    // A private window never takes the container along (V10).
    auto& private_window = open_from_link_menu("Open Link in Private Window");
    EXPECT_EQ(private_window.is_private(), WebView::IsPrivate::Yes);
    EXPECT(session_in_hub(*private_window.current_tab()) == WebView::SessionKey { WebView::PrivateSession {} });
}

TEST_CASE(v6_bookmark_opened_in_a_new_window_keeps_the_source_container_after_focus_changes)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    auto& store = Application::bookmark_store();
    auto url = URL::Parser::basic_parse("data:text/html,Window"sv).release_value();
    store.add_bookmark(url, "Window"_string, {});
    auto id = store.find_bookmark_by_url(url)->id;
    auto& menu = Application::bookmarks().create_context_menu(window, window.view(), Bookmarks::ContextMenuType::Bookmark, id);
    Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);

    auto& container_window = window_opened_by([&] { action_with_text(menu, "Open in New Window").trigger(); });
    EXPECT_EQ(container_window.is_private(), WebView::IsPrivate::No);
    VERIFY(container_window.tab_count() == 1);
    EXPECT(session_in_hub(*container_window.current_tab()) == container);
    EXPECT(QTest::qWaitFor([&] { return container_window.view().url() == url; }));
    store.remove_item(id);
}

TEST_CASE(v24_bookmark_menu_opens_in_the_chosen_container_in_the_source_window)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto& store = Application::bookmark_store();
    auto url = URL::Parser::basic_parse("data:text/html,Bookmark"sv).release_value();
    store.add_bookmark(url, "Bookmark"_string, {});
    auto id = store.find_bookmark_by_url(url)->id;
    auto& menu = Application::bookmarks().create_context_menu(window, window.view(), Bookmarks::ContextMenuType::Bookmark, id);
    auto* submenu = link_container_menu(menu);
    VERIFY(submenu);
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    submenu->actions().first()->trigger();
    VERIFY(window.tab_count() == 2);
    EXPECT_EQ(other_window.tab_count(), 1);
    EXPECT_EQ(window.current_tab(), window.tab_at(1));
    EXPECT(session_in_hub(*window.current_tab()) == container);
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == url; }));

    store.remove_item(id);
    submenu->actions().first()->trigger();
    EXPECT_EQ(window.tab_count(), 2);
}

TEST_CASE(v6_ordinary_bookmark_action_keeps_the_source_container_after_focus_changes)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    auto& store = Application::bookmark_store();
    auto url = URL::Parser::basic_parse("data:text/html,Source"sv).release_value();
    store.add_bookmark(url, "Source"_string, {});
    auto id = store.find_bookmark_by_url(url)->id;
    auto& menu = Application::bookmarks().create_context_menu(window, window.view(), Bookmarks::ContextMenuType::Bookmark, id);
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    VERIFY(menu.actions().first()->text() == "Open in New Tab");
    menu.actions().first()->trigger();
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 3; }));
    EXPECT_EQ(other_window.tab_count(), 1);
    EXPECT_EQ(window.current_tab(), window.tab_at(2));
    EXPECT(session_in_hub(*window.current_tab()) == container);
    store.remove_item(id);
}

TEST_CASE(v10_private_link_and_bookmark_menus_have_no_containers)
{
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    Application::the().new_window({ URL::about_blank() });
    auto url = URL::Parser::basic_parse("https://example.test/private"sv).release_value();
    EXPECT(!link_container_menu(link_context_menu(window, url)));
    auto& store = Application::bookmark_store();
    store.add_bookmark(url, "Private"_string, {});
    auto id = store.find_bookmark_by_url(url)->id;
    auto& menu = Application::bookmarks().create_context_menu(window, window.view(), Bookmarks::ContextMenuType::Bookmark, id);
    EXPECT(!link_container_menu(menu));
    store.remove_item(id);
}

TEST_CASE(v13_external_links_have_no_container_menu)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto url = URL::Parser::basic_parse("mailto:test@example.test"sv).release_value();
    EXPECT(!link_container_menu(link_context_menu(window, url)));
}

static QToolButton& new_tab_button(BrowserWindow& window)
{
    auto* button = window.findChild<QToolButton*>("LadybirdNewTabButton");
    VERIFY(button);
    return *button;
}

TEST_CASE(v24_file_menu_opens_the_chosen_container_in_the_same_window)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto const& containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    window.open_new_tab(BrowserWindow::TabLocation::end(), containers.first().id);
    auto* menu = file_container_menu(window);
    VERIFY(menu);
    EXPECT(menu->menuAction()->isVisible());
    menu->popup(window.mapToGlobal(QPoint {}));
    auto actions = menu->actions();
    // The containers, then "New Temporary Container", a separator and "Manage Containers…".
    VERIFY(static_cast<size_t>(actions.size()) == containers.size() + 3);
    for (size_t i = 0; i < containers.size(); ++i) {
        EXPECT(unescape_ampersands(actions.at(i)->text()) == qstring_from_ak_string(containers[i].name));
        EXPECT(!actions.at(i)->icon().isNull());
    }
    EXPECT_EQ(actions.at(static_cast<qsizetype>(containers.size()))->text(), "New Temporary Container");
    EXPECT_EQ(actions.last()->text(), "Manage Containers…");
    menu->hide();
    actions.at(static_cast<qsizetype>(containers.size()) - 1)->trigger();
    EXPECT_EQ(window.tab_count(), 3);
    auto& tab = *window.current_tab();
    WebView::SessionKey chosen { containers.last().id };
    EXPECT(tab.session_key() == chosen);
    EXPECT(session_in_hub(tab) == chosen);
    EXPECT_EQ(window.focusWidget(), &tab.location_edit());
    EXPECT(tab.url_is_hidden());
}

TEST_CASE(v24_new_tab_button_offers_containers_on_right_click_and_long_press)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& button = new_tab_button(window);
    auto* menu = button.menu();
    VERIFY(menu);
    EXPECT_EQ(menu, file_container_menu(window));

    // QToolButton runs a nested event loop until the popup closes.
    int openings = 0;
    QObject observer;
    QObject::connect(menu, &QMenu::aboutToShow, &observer, [&] {
        ++openings;
        QTimer::singleShot(0, menu, &QMenu::hide);
    });
    auto center = button.rect().center();
    QContextMenuEvent context_menu(QContextMenuEvent::Mouse, center, button.mapToGlobal(center));
    QApplication::sendEvent(&button, &context_menu);
    EXPECT_EQ(openings, 1);
    EXPECT_EQ(window.tab_count(), 1);

    QMouseEvent press(QEvent::MouseButtonPress, center, button.mapToGlobal(center), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&button, &press);
    EXPECT(QTest::qWaitFor([&] { return openings == 2; }));
    QMouseEvent release(QEvent::MouseButtonRelease, center, button.mapToGlobal(center), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&button, &release);
    EXPECT_EQ(window.tab_count(), 1);
    menu->actions().first()->trigger();
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == first_container(window));
}

TEST_CASE(v13_new_tab_button_click_still_opens_one_default_tab)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    new_tab_button(window).click();
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
}

static void click_with_mouse(QToolButton& button)
{
    auto center = button.rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, center, button.mapToGlobal(center), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&button, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, center, button.mapToGlobal(center), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&button, &release);
}

TEST_CASE(v33_new_tab_button_click_lets_the_user_choose_a_container)
{
    auto& settings = Application::settings();
    // The window is open before the setting changes, so this also covers a change that reaches open windows.
    auto& window = Application::the().new_window({ URL::about_blank() });
    settings.set_choose_container_for_new_tab(true);
    ScopeGuard reset_setting = [&] { settings.set_choose_container_for_new_tab(false); };

    auto& button = new_tab_button(window);
    auto* menu = button.menu();
    VERIFY(menu);

    // QToolButton runs a nested event loop until the popup closes.
    int openings = 0;
    QString choice;
    QObject observer;
    QObject::connect(menu, &QMenu::aboutToShow, &observer, [&] {
        ++openings;
        QTimer::singleShot(0, menu, [&] {
            menu->hide();
            if (!choice.isEmpty())
                action_with_text(*menu, choice).trigger();
        });
    });

    click_with_mouse(button);
    EXPECT_EQ(openings, 1);
    EXPECT_EQ(window.tab_count(), 1);
    button.click();
    EXPECT_EQ(openings, 2);
    EXPECT_EQ(window.tab_count(), 1);

    auto const& container = window.container_state().containers.first();
    WebView::SessionKey container_key { container.id };
    choice = qstring_from_ak_string(container.name);
    click_with_mouse(button);
    EXPECT_EQ(openings, 3);
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == container_key);

    // "No Container" opens a default tab, even with a container tab selected.
    choice = "No Container";
    click_with_mouse(button);
    EXPECT_EQ(openings, 4);
    EXPECT_EQ(window.tab_count(), 3);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT_EQ(menu->actions().first()->text(), "No Container");
    EXPECT_EQ(window.focusWidget(), &window.current_tab()->location_edit());

    settings.set_choose_container_for_new_tab(false);
    click_with_mouse(button);
    EXPECT_EQ(openings, 4);
    EXPECT_EQ(window.tab_count(), 4);
}

TEST_CASE(v33_other_new_tab_commands_do_not_ask_for_a_container)
{
    auto& settings = Application::settings();
    settings.set_choose_container_for_new_tab(true);
    ScopeGuard reset_setting = [&] { settings.set_choose_container_for_new_tab(false); };

    auto& window = Application::the().new_window({ URL::about_blank() });
    int openings = 0;
    QObject observer;
    QObject::connect(new_tab_button(window).menu(), &QMenu::aboutToShow, &observer, [&] { ++openings; });
    window.activateWindow();
    EXPECT(QTest::qWaitFor([&] { return &Application::the().active_window() == &window; }));

    Application::the().new_tab_action()->trigger();
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
    window.tab_at(0)->context_menu()->actions().first()->trigger();
    EXPECT_EQ(window.tab_count(), 3);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT_EQ(openings, 0);
}

TEST_CASE(v33_private_window_opens_a_private_tab_without_asking)
{
    auto& settings = Application::settings();
    settings.set_choose_container_for_new_tab(true);
    ScopeGuard reset_setting = [&] { settings.set_choose_container_for_new_tab(false); };

    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    window.activateWindow();
    EXPECT(QTest::qWaitFor([&] { return &Application::the().active_window() == &window; }));
    click_with_mouse(new_tab_button(window));
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::PrivateSession {} });
}

TEST_CASE(v10_private_window_has_no_new_container_tab_menu)
{
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    EXPECT(!file_container_menu(window));
    EXPECT(!new_tab_button(window).menu());
}

static bool tab_bar_has_line(BrowserWindow& window, QColor const& color)
{
    auto& bar = *window.tab_widget().tab_bar();
    auto image = bar.grab().toImage();
    auto horizontal = bar.tab_layout() == TabLayout::Horizontal;
    // Look for a continuous stretch of the line, clear of its rounded ends.
    for (int cross = 0; cross < (horizontal ? image.height() : image.width()); ++cross) {
        int length = 0;
        for (int along = 0; along < (horizontal ? image.width() : image.height()); ++along) {
            auto pixel = horizontal ? image.pixelColor(along, cross) : image.pixelColor(cross, along);
            length = pixel == color ? length + 1 : 0;
            if (length >= 6)
                return true;
        }
    }
    return false;
}

TEST_CASE(v17_container_line_and_label_follow_the_tab_and_hub_changes)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto original = window.container_state().containers.first();
    auto* default_tab = window.current_tab();
    auto color = container_color(original.color, window);
    auto& tab = window.create_deferred_tab(URL::about_blank(), BrowserWindow::TabLocation::end(), original.id);
    EXPECT(QTest::qWaitFor([&] { return tab_bar_has_line(window, color); }));
    EXPECT(!tab.is_loaded());
    window.activate_tab(window.tab_index(&tab));
    auto* label = tab.location_edit().findChild<QLabel*>("LadybirdLocationContainer");
    VERIFY(label);
    EXPECT(label->isVisible());
    EXPECT(label->text() == qstring_from_ak_string(original.name));

    auto edited = original;
    edited.name = "Revised"_string;
    edited.color = WebView::ContainerColor::Purple;
    edited.icon = WebView::ContainerIcon::Tree;
    HubConnection::the().async_update_container(edited);
    EXPECT(QTest::qWaitFor([&] { return label->text() == "Revised"; }));
    auto new_color = container_color(edited.color, window);
    EXPECT(tab_bar_has_line(window, new_color));
    EXPECT(!tab_bar_has_line(window, color));
    window.pin_tab(tab);
    window.tab_widget().set_vertical_tabs_enabled(true);
    EXPECT(QTest::qWaitFor([&] { return window.tab_widget().tab_bar()->tab_layout() != TabLayout::Horizontal && tab_bar_has_line(window, new_color); }));
    HubConnection::the().async_update_container(original);
    EXPECT(QTest::qWaitFor([&] { return label->text() == qstring_from_ak_string(original.name); }));
    window.activate_tab(window.tab_index(default_tab));
    EXPECT(!label->isVisible());
}

static QMenu& container_label_menu(Tab& tab)
{
    auto* label = tab.location_edit().findChild<QLabel*>("LadybirdLocationContainer");
    VERIFY(label);
    auto center = label->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, center, label->mapToGlobal(center), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(label, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, center, label->mapToGlobal(center), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(label, &release);
    auto* menu = tab.findChild<QMenu*>("LadybirdContainerMenu");
    VERIFY(menu);
    EXPECT(menu->isVisible());
    menu->hide();
    return *menu;
}

static QAction& container_site_action(Tab& tab)
{
    auto actions = container_label_menu(tab).actions();
    // The site, a separator and "Manage Containers…".
    VERIFY(actions.size() == 3);
    return *actions.first();
}

TEST_CASE(v6_new_tab_from_the_menu_of_a_tab_keeps_its_container)
{
    auto open_beside = [](BrowserWindow& window, Tab& tab) -> Tab& {
        auto* menu = tab.context_menu();
        VERIFY(menu);
        menu->popup(window.mapToGlobal(QPoint {}));
        menu->hide();
        auto actions = menu->actions();
        auto action = AK::find_if(actions.begin(), actions.end(), [](auto const* action) {
            return action->text().remove('&') == "New Tab to the Right" || action->text().remove('&') == "New Tab Below";
        });
        VERIFY(action != actions.end());
        auto tab_count = window.tab_count();
        (*action)->trigger();
        VERIFY(window.tab_count() == tab_count + 1);
        EXPECT_EQ(window.tab_index(window.current_tab()), window.tab_index(&tab) + 1);
        return *window.current_tab();
    };

    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto& ordinary_tab = *window.tab_at(0);
    auto& container_tab = window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end(), container);

    // The clicked tab counts, not the selected one.
    EXPECT_EQ(window.current_tab(), &ordinary_tab);
    auto& beside_container_tab = open_beside(window, container_tab);
    EXPECT(beside_container_tab.session_key() == container);
    EXPECT(session_in_hub(beside_container_tab) == container);

    auto& beside_ordinary_tab = open_beside(window, ordinary_tab);
    EXPECT(session_in_hub(beside_ordinary_tab) == WebView::SessionKey { WebView::DefaultSession {} });

    auto& private_window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    auto& beside_private_tab = open_beside(private_window, *private_window.tab_at(0));
    EXPECT(session_in_hub(beside_private_tab) == WebView::SessionKey { WebView::PrivateSession {} });
}

TEST_CASE(container_menus_lead_to_the_containers_page)
{
    // NB: An extension supplies about:newtab here, so another page of the browser is the new tab page.
    auto original = Application::settings().new_tab_page_url();
    ScopeGuard restore([&] { set_new_tab_page(original); });
    set_new_tab_page(URL::about_version());

    auto& window = Application::the().new_window({ URL::about_blank() });
    window.open_new_tab(BrowserWindow::TabLocation::end(), first_container(window));
    auto& container_tab = *window.current_tab();

    VERIFY(QTest::qWaitFor([&] { return Application::settings().is_builtin_new_tab_page(container_tab.url()) && !container_tab.view().is_loading(); }));

    // The page opens beside the new tab page of the container, which it does not replace.
    auto* from_label = container_label_menu(container_tab).actions().last();
    EXPECT_EQ(from_label->text(), "Manage Containers…");
    from_label->trigger();
    VERIFY(window.tab_count() == 3);
    auto* page = window.current_tab();
    EXPECT(page != &container_tab);
    EXPECT(session_in_hub(*page) == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(QTest::qWaitFor([&] { return page->view().url() == URL::about_containers() && !page->view().is_loading(); }));

    // Once it is open, both menus go to its tab.
    window.activate_tab(window.tab_index(&container_tab));
    container_label_menu(container_tab).actions().last()->trigger();
    EXPECT_EQ(window.current_tab(), page);
    window.activate_tab(0);
    auto* menu = file_container_menu(window);
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    action_with_text(*menu, "Manage Containers…").trigger();
    EXPECT_EQ(window.current_tab(), page);
    EXPECT_EQ(window.tab_count(), 3);
}

TEST_CASE(v12_container_label_menu_assigns_the_site_of_the_page_and_takes_it_back)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    auto& hub = HubConnection::the();
    auto assignments = [&]() -> auto const& { return window.container_state().site_assignments; };
    EXPECT(assignments().is_empty());

    auto edited = containers.first();
    edited.name = "R&D"_string;
    hub.async_update_container(edited);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().containers.first().name == "R&D"sv; }));

    window.open_new_tab(BrowserWindow::TabLocation::end(), edited.id);
    auto& tab = *window.current_tab();
    auto open = [&](StringView url_string) {
        auto url = URL::Parser::basic_parse(url_string).release_value();
        tab.navigate(url);
        VERIFY(QTest::qWaitFor([&] { return tab.view().url() == url && !tab.view().is_loading(); }));
    };

    // A page that is not from a website has no site to assign.
    EXPECT(!container_site_action(tab).isEnabled());

    open("http://127.0.0.1:1/page?query"sv);
    auto& assign = container_site_action(tab);
    EXPECT(assign.text() == "Always Open This Site in R&&D");
    EXPECT(assign.isEnabled());
    EXPECT(assign.isCheckable());
    EXPECT(!assign.isChecked());
    assign.trigger();
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = edited.id, .never_ask = false };
    VERIFY(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    EXPECT(assignments().first() == assignment);
    EXPECT(container_site_action(tab).isChecked());

    // Another port is another site.
    open("http://127.0.0.1:7/page"sv);
    EXPECT(!container_site_action(tab).isChecked());
    open("http://127.0.0.1:1/other"sv);
    auto& unassign = container_site_action(tab);
    EXPECT(unassign.isChecked());
    unassign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().is_empty(); }));
    EXPECT(!container_site_action(tab).isChecked());

    // A site that opens in another container moves to this one. The page is open already, so nothing asks.
    hub.async_set_site_assignment(assignment.host_key, {}, containers.last().id, true);
    VERIFY(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    auto& reassign = container_site_action(tab);
    EXPECT(!reassign.isChecked());
    reassign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().size() == 1 && assignments().first() == assignment; }));

    // Containers that cannot be changed leave nothing to toggle.
    auto state = window.container_state();
    RemoteContainers::the().set_state(state.containers, state.site_assignments, true);
    auto& read_only = container_site_action(tab);
    EXPECT(!read_only.isEnabled());
    EXPECT(read_only.isChecked());
    RemoteContainers::the().set_state(state.containers, state.site_assignments, false);

    hub.async_remove_site_assignment(assignment.host_key, {});
    hub.async_update_container(containers.first());
    EXPECT(QTest::qWaitFor([&] { return assignments().is_empty() && window.container_state().containers == containers; }));
}

TEST_CASE(v12_container_label_menu_names_the_wildcard_that_covers_the_page)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    auto& hub = HubConnection::the();
    auto assignments = [&]() -> auto const& { return window.container_state().site_assignments; };
    EXPECT(assignments().is_empty());

    auto const& container = containers.first();
    window.open_new_tab(BrowserWindow::TabLocation::end(), container.id);
    auto& tab = *window.current_tab();
    auto url = URL::Parser::basic_parse("http://a.site.localhost:1/page"sv).release_value();
    tab.navigate(url);
    VERIFY(QTest::qWaitFor([&] { return tab.view().url() == url && !tab.view().is_loading(); }));

    auto wildcard = "*.site.localhost:1"_string;
    hub.async_set_site_assignment(wildcard, {}, container.id, true);
    VERIFY(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    auto& covered = container_site_action(tab);
    EXPECT(covered.isChecked());
    EXPECT(!covered.isEnabled());
    EXPECT(covered.text() == QString("Opens in %1: *.site.localhost:1").arg(qstring_from_ak_string(container.name)));

    // The wildcard of another container leaves this site free to be assigned here.
    hub.async_set_site_assignment(wildcard, {}, containers.last().id, true);
    VERIFY(QTest::qWaitFor([&] { return assignments().first().container == containers.last().id; }));
    auto& assign = container_site_action(tab);
    EXPECT(!assign.isChecked());
    EXPECT(assign.isEnabled());
    assign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().size() == 2; }));
    EXPECT(assignments().last() == (WebView::SiteAssignment { "a.site.localhost:1"_string, container.id, false }));
    auto& unassign = container_site_action(tab);
    EXPECT(unassign.isChecked());
    EXPECT(unassign.isEnabled());
    unassign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    EXPECT(assignments().first().host_key == wildcard);

    hub.async_remove_site_assignment(wildcard, {});
    EXPECT(QTest::qWaitFor([&] { return assignments().is_empty(); }));
}

TEST_CASE(v12_container_label_menu_names_the_path_that_covers_the_page)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    auto& hub = HubConnection::the();
    auto assignments = [&]() -> auto const& { return window.container_state().site_assignments; };
    EXPECT(assignments().is_empty());

    auto const& container = containers.first();
    window.open_new_tab(BrowserWindow::TabLocation::end(), container.id);
    auto& tab = *window.current_tab();
    auto open = [&](StringView url_string) {
        auto url = URL::Parser::basic_parse(url_string).release_value();
        tab.navigate(url);
        VERIFY(QTest::qWaitFor([&] { return tab.view().url() == url && !tab.view().is_loading(); }));
    };
    auto host_key = "127.0.0.1:1"_string;
    WebView::SiteAssignment whole_site { .host_key = host_key, .container = container.id, .never_ask = false };

    hub.async_set_site_assignment(host_key, "/team/"_string, container.id, true);
    VERIFY(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    open("http://127.0.0.1:1/team/page?query"sv);
    auto& covered = container_site_action(tab);
    EXPECT(covered.isChecked());
    EXPECT(!covered.isEnabled());
    EXPECT(covered.text() == QString("Opens in %1: 127.0.0.1:1/team").arg(qstring_from_ak_string(container.name)));

    // The rest of the site is free to be assigned, which leaves the path alone.
    open("http://127.0.0.1:1/login"sv);
    auto& assign = container_site_action(tab);
    EXPECT(!assign.isChecked());
    EXPECT(assign.isEnabled());
    assign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().size() == 2; }));
    EXPECT(assignments().last() == whole_site);

    // Once another container has the path, the item still shows and removes the assignment of the whole site.
    open("http://127.0.0.1:1/team"sv);
    hub.async_set_site_assignment(host_key, "/team"_string, containers.last().id, true);
    VERIFY(QTest::qWaitFor([&] { return assignments().first().container == containers.last().id; }));
    auto& unassign = container_site_action(tab);
    EXPECT(unassign.isChecked());
    EXPECT(unassign.isEnabled());
    unassign.trigger();
    EXPECT(QTest::qWaitFor([&] { return assignments().size() == 1; }));
    EXPECT(assignments().first().path == "/team"sv);

    hub.async_remove_site_assignment(host_key, "/team"_string);
    EXPECT(QTest::qWaitFor([&] { return assignments().is_empty(); }));
}

TEST_CASE(v13_default_tab_has_no_container_indicators)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    EXPECT(!window.current_tab()->location_edit().findChild<QLabel*>("LadybirdLocationContainer"));
    for (auto const& container : window.container_state().containers)
        EXPECT(!tab_bar_has_line(window, container_color(container.color, window)));
}

TEST_CASE(v10_private_tab_has_no_container_indicators)
{
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    EXPECT(!window.current_tab()->location_edit().findChild<QLabel*>("LadybirdLocationContainer"));
    for (auto const& container : RemoteContainers::the().state_for(WebView::IsPrivate::No).containers)
        EXPECT(!tab_bar_has_line(window, container_color(container.color, window)));
}

TEST_CASE(v10_container_tab_opens_beside_default_tabs_in_a_normal_window)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& default_tab = *window.current_tab();
    auto container = first_container(window);

    Application::the().open_url_in_new_tab(URL::about_blank(), Web::HTML::ActivateTab::No, default_tab.view().view_id(), container);
    EXPECT_EQ(window.tab_count(), 2);
    auto& container_tab = *window.tab_at(1);
    EXPECT(container_tab.session_key() == container);
    EXPECT(session_in_hub(container_tab) == container);
    EXPECT(default_tab.session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(session_in_hub(default_tab) == WebView::SessionKey { WebView::DefaultSession {} });

    // A duplicate stays in the container.
    window.duplicate_tab(container_tab, Web::HTML::ActivateTab::No);
    EXPECT_EQ(window.tab_count(), 3);
    EXPECT(session_in_hub(*window.tab_at(2)) == container);
}

TEST_CASE(v10_container_tab_that_waits_to_load_keeps_its_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);

    // NB: A tab that loads later, as one opened in the background or a discarded one does, has no view until then.
    auto& tab = window.create_deferred_tab(URL::about_blank(), BrowserWindow::TabLocation::end(), container);
    EXPECT(!tab.is_loaded());
    EXPECT(tab.session_key() == container);

    window.activate_tab(window.tab_index(&tab));
    EXPECT(tab.is_loaded());
    EXPECT(session_in_hub(tab) == container);
}

TEST_CASE(v10_container_tab_from_a_private_window_opens_in_a_normal_window)
{
    auto& normal_window = Application::the().new_window({ URL::about_blank() });
    auto& private_window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    auto container = first_container(normal_window);
    auto count_container_views = [&] {
        size_t count = 0;
        RemoteView::for_each([&](RemoteView& view) {
            if (view.session_key() == container && view.is_private() == WebView::IsPrivate::No)
                ++count;
        });
        return count;
    };
    auto container_views = count_container_views();

    Application::the().open_url_in_new_tab(URL::about_blank(), Web::HTML::ActivateTab::No, private_window.current_tab()->view().view_id(), container);
    EXPECT_EQ(private_window.tab_count(), 1);
    EXPECT_EQ(count_container_views(), container_views + 1);
    EXPECT(session_in_hub(*private_window.current_tab()) == WebView::SessionKey { WebView::PrivateSession {} });
}

TEST_CASE(v5_v11_assigned_navigation_reopens_only_the_target_url_in_a_fresh_view)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = window.container_state().containers.first().id;
    auto& hub = HubConnection::the();
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = id, .never_ask = true };
    hub.async_set_site_assignment(assignment.host_key, {}, id, true);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.contains_slow(assignment); }));

    auto first = URL::Parser::basic_parse("http://127.0.0.1:7/first"sv).release_value();
    auto target = URL::Parser::basic_parse("http://127.0.0.1:1/assigned?query#fragment"sv).release_value();
    window.current_tab()->navigate(first);
    VERIFY(QTest::qWaitFor([&] { return window.view().url() == first && !window.view().is_loading(); }));
    QPointer<Tab> old_tab = window.current_tab();
    auto old_view_id = old_tab->view().view_id();
    old_tab->navigate(target);
    VERIFY(QTest::qWaitFor([&] { return !old_tab && window.view().url() == target && !window.view().is_loading(); }));
    EXPECT_EQ(window.tab_count(), 1);
    EXPECT(!RemoteView::find(old_view_id));
    EXPECT(window.view().view_id() != old_view_id);
    EXPECT(window.current_tab()->session_key() == WebView::SessionKey { id });
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { id });
    EXPECT_EQ(window.view().session_history_snapshot()->entries.size(), 1u);

    // An explicit reopen wins for that navigation. A later navigation in the same tab consults the assignment again.
    window.reopen_tab_in_session(*window.current_tab(), WebView::DefaultSession {});
    VERIFY(QTest::qWaitFor([&] { return window.view().url() == target && !window.view().is_loading(); }));
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
    auto next = URL::Parser::basic_parse("http://127.0.0.1:1/next"sv).release_value();
    window.current_tab()->navigate(next);
    VERIFY(QTest::qWaitFor([&] { return window.view().url() == next && !window.view().is_loading(); }));
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { id });

    hub.async_remove_site_assignment(assignment.host_key, {});
    EXPECT(QTest::qWaitFor([&] { return !window.container_state().site_assignments.contains_slow(assignment); }));
}

TEST_CASE(v11_v24_isolated_container_tab_opens_other_sites_without_a_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto original = window.container_state().containers.first();
    auto isolated = original;
    isolated.is_isolated = true;
    auto& hub = HubConnection::the();
    hub.async_update_container(isolated);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().containers.first().is_isolated; }));
    WebView::SessionKey container { original.id };

    // The browser's own page stays in the container.
    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    auto tab_count = window.tab_count();
    QPointer<Tab> old_tab = window.current_tab();
    VERIFY(QTest::qWaitFor([&] { return old_tab && !old_tab->view().is_loading(); }));
    EXPECT(session_in_hub(*old_tab) == container);

    auto target = URL::Parser::basic_parse("http://127.0.0.1:1/unassigned"sv).release_value();
    old_tab->navigate(target);
    VERIFY(QTest::qWaitFor([&] { return !old_tab && window.view().url() == target && !window.view().is_loading(); }));
    EXPECT_EQ(window.tab_count(), tab_count);
    EXPECT(window.current_tab()->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });

    // The user may still pick the container for the site.
    window.reopen_tab_in_session(*window.current_tab(), container);
    VERIFY(QTest::qWaitFor([&] { return window.view().url() == target && !window.view().is_loading(); }));
    EXPECT(session_in_hub(*window.current_tab()) == container);

    hub.async_update_container(original);
    EXPECT(QTest::qWaitFor([&] { return !window.container_state().containers.first().is_isolated; }));
}

TEST_CASE(v20_v24_confirm_page_replaces_the_tab_only_with_the_answer)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    auto& hub = HubConnection::the();
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = containers.first().id, .never_ask = false };
    hub.async_set_site_assignment(assignment.host_key, {}, assignment.container, false);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.contains_slow(assignment); }));

    auto target = URL::Parser::basic_parse("http://127.0.0.1:1/confirmed?query"sv).release_value();
    auto open_and_answer = [&](WebView::SessionKey const& opened_in, StringView button) {
        window.open_new_tab(BrowserWindow::TabLocation::end(), opened_in);
        QPointer<Tab> asking_tab = window.current_tab();
        auto tab_count = window.tab_count();
        asking_tab->navigate(target);
        VERIFY(QTest::qWaitFor([&] { return asking_tab && asking_tab->title() == "Open in Container" && !asking_tab->view().is_loading(); }));
        EXPECT(!asking_tab->view().url().serialize().contains("127.0.0.1"sv));
        EXPECT(session_in_hub(*asking_tab) == opened_in);
        auto history = asking_tab->view().session_history_snapshot().release_value();
        for (auto const& entry : history.entries)
            EXPECT(!entry.url.serialize().contains("container-confirm"sv));

        auto script = MUST(String::formatted("javascript:void setInterval(() => {{ if (!document.querySelector('main').hidden) document.querySelector('%23{}').click(); }}, 10)", button));
        asking_tab->view().load(URL::Parser::basic_parse(script).release_value());
        VERIFY(QTest::qWaitFor([&] { return !asking_tab && window.view().url() == target && !window.view().is_loading(); }));
        EXPECT_EQ(window.tab_count(), tab_count);
    };

    // A tab discarded while it asks stands for the site, and asks again once it is loaded.
    window.new_tab_from_url(target, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
    auto index = window.tab_count() - 1;
    auto asks = [&] { return window.tab_at(index)->is_loaded() && window.tab_at(index)->title() == "Open in Container" && !window.tab_at(index)->view().is_loading(); };
    VERIFY(QTest::qWaitFor(asks));
    auto page_url = window.current_tab()->view().url();
    EXPECT(window.current_tab()->url_to_reopen() == target);
    window.activate_tab(0);
    window.tab_at(index)->view().unload_by_user();
    VERIFY(QTest::qWaitFor([&] { return !window.tab_at(index)->is_loaded(); }));
    EXPECT(window.tab_at(index)->url() == target);
    window.activate_tab(index);
    VERIFY(QTest::qWaitFor([&] { return asks() && window.current_tab()->view().url() != page_url; }));

    open_and_answer(WebView::DefaultSession {}, "assigned"sv);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { containers.first().id });
    open_and_answer(containers.last().id, "none"sv);
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(window.container_state().site_assignments.contains_slow(assignment));

    hub.async_remove_site_assignment(assignment.host_key, {});
    EXPECT(QTest::qWaitFor([&] { return !window.container_state().site_assignments.contains_slow(assignment); }));
}

TEST_CASE(v10_private_tabs_stay_private_when_a_site_is_assigned)
{
    auto& regular = Application::the().new_window({ URL::about_blank() });
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    auto id = regular.container_state().containers.first().id;
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = id, .never_ask = true };
    auto& hub = HubConnection::the();
    hub.async_set_site_assignment(assignment.host_key, {}, assignment.container, assignment.never_ask);
    EXPECT(QTest::qWaitFor([&] { return regular.container_state().site_assignments.contains_slow(assignment); }));
    EXPECT(window.container_state().containers.is_empty());
    EXPECT(window.container_state().site_assignments.is_empty());
    for (auto* menu : window.findChildren<QMenu*>()) {
        for (auto* action : menu->actions()) {
            if (action->isVisible() && action->text().contains("Container"))
                FAIL(ByteString::formatted("Private window offers '{}'", ak_byte_string_from_qstring(action->text())));
        }
    }

    // Use a blocked port so this navigation needs no server.
    auto url = URL::Parser::basic_parse("http://127.0.0.1:1/"sv).release_value();
    auto& tab = window.create_deferred_tab(url, BrowserWindow::TabLocation::end());
    WebView::SessionKey private_session { WebView::PrivateSession {} };
    EXPECT(tab.session_key() == private_session);
    window.activate_tab(window.tab_index(&tab));
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == url && !window.view().is_loading(); }));
    EXPECT_EQ(regular.tab_count(), 1);
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT(session_in_hub(*window.current_tab()) == private_session);
    window.duplicate_tab(*window.current_tab(), Web::HTML::ActivateTab::Yes);
    EXPECT(session_in_hub(*window.current_tab()) == private_session);

    hub.async_remove_site_assignment(assignment.host_key, {});
    EXPECT(QTest::qWaitFor([&] { return !regular.container_state().site_assignments.contains_slow(assignment); }));
}

static QShortcut* find_container_shortcut(BrowserWindow& window, Qt::Key key)
{
    auto sequence = QKeySequence(Qt::ControlModifier | Qt::ShiftModifier | key);
    for (auto* shortcut : window.findChildren<QShortcut*>(Qt::FindDirectChildrenOnly)) {
        if (shortcut->key() == sequence)
            return shortcut;
    }
    return nullptr;
}

static void trigger_shortcut(QShortcut& shortcut)
{
    QShortcutEvent event(shortcut.key(), &shortcut);
    QApplication::sendEvent(&shortcut, &event);
}

TEST_CASE(v24_container_shortcuts_open_tabs_in_numbered_containers)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto initial_containers = window.container_state().containers;
    VERIFY(initial_containers.size() >= 4);

    // Start in container 1 so pressing Ctrl+Shift+2 proves the shortcut overrides the current container.
    window.open_new_tab(BrowserWindow::TabLocation::end(), initial_containers[0].id);
    EXPECT_EQ(window.tab_count(), 2);

    auto* shortcut_2 = find_container_shortcut(window, Qt::Key_2);
    VERIFY(shortcut_2);
    EXPECT(shortcut_2->isEnabled());
    trigger_shortcut(*shortcut_2);
    VERIFY(window.tab_count() == 3);
    auto& tab_2 = *window.current_tab();
    WebView::SessionKey expected_2 { initial_containers[1].id };
    EXPECT(tab_2.session_key() == expected_2);
    EXPECT(session_in_hub(tab_2) == expected_2);
    EXPECT_EQ(window.focusWidget(), &tab_2.location_edit());
    EXPECT(tab_2.url_is_hidden());

    for (size_t i = 0; i < CONTAINER_SHORTCUT_KEYS.size(); ++i) {
        auto* shortcut = find_container_shortcut(window, CONTAINER_SHORTCUT_KEYS[i]);
        VERIFY(shortcut);
        EXPECT_EQ(shortcut->isEnabled(), i < initial_containers.size());
    }

    // Triggering a disabled slot beyond the current container count opens no tab.
    auto* shortcut_0 = find_container_shortcut(window, Qt::Key_0);
    VERIFY(shortcut_0);
    EXPECT(!shortcut_0->isEnabled());
    trigger_shortcut(*shortcut_0);
    EXPECT_EQ(window.tab_count(), 3);

    // Add containers up to 10 so Ctrl+Shift+0 targets the 10th container, then clean them up.
    auto& hub = HubConnection::the();
    auto needed = 10 - initial_containers.size();
    for (size_t i = 0; i < needed; ++i) {
        hub.async_create_container(
            MUST(String::formatted("Extra {}", i + 1)),
            WebView::ContainerColor::Purple,
            WebView::ContainerIcon::Circle,
            false);
    }
    EXPECT(QTest::qWaitFor([&] { return window.container_state().containers.size() == 10; }));

    EXPECT(shortcut_0->isEnabled());
    auto tenth_id = window.container_state().containers[9].id;
    trigger_shortcut(*shortcut_0);
    VERIFY(window.tab_count() == 4);
    auto& tab_10 = *window.current_tab();
    WebView::SessionKey expected_10 { tenth_id };
    EXPECT(tab_10.session_key() == expected_10);
    EXPECT(session_in_hub(tab_10) == expected_10);

    Vector<WebView::ContainerId> extra_ids;
    for (size_t i = initial_containers.size(); i < window.container_state().containers.size(); ++i)
        extra_ids.append(window.container_state().containers[i].id);
    for (auto const& id : extra_ids)
        hub.async_remove_container(id);
    EXPECT(QTest::qWaitFor([&] { return window.container_state().containers.size() == initial_containers.size(); }));
    EXPECT(!shortcut_0->isEnabled());
}

TEST_CASE(v24_web_content_does_not_override_active_container_shortcuts)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto count = window.container_state().containers.size();
    VERIFY(count >= 4 && count < CONTAINER_SHORTCUT_KEYS.size());
    // NB: A page claims no shortcut while its view has no focus.
    window.view().setFocus();
    VERIFY(QTest::qWaitFor([&] { return window.view().hasFocus(); }));

    for (size_t i = 0; i < CONTAINER_SHORTCUT_KEYS.size(); ++i) {
        QKeyEvent shortcut(QEvent::ShortcutOverride, CONTAINER_SHORTCUT_KEYS[i], Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(&window.view(), &shortcut);
        if (i < count) {
            if (shortcut.isAccepted())
                FAIL(ByteString::formatted("Web content overrode active container shortcut {}", i + 1));
        } else {
            EXPECT(shortcut.isAccepted());
        }
    }
}

TEST_CASE(v10_private_window_has_no_container_shortcuts)
{
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    window.view().setFocus();
    VERIFY(QTest::qWaitFor([&] { return window.view().hasFocus(); }));
    for (auto key : CONTAINER_SHORTCUT_KEYS) {
        EXPECT(!find_container_shortcut(window, key));
        QKeyEvent shortcut(QEvent::ShortcutOverride, key, Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(&window.view(), &shortcut);
        EXPECT(shortcut.isAccepted());
    }
}

TEST_CASE(web_content_does_not_override_tab_selection_shortcuts)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    window.view().setFocus();
    VERIFY(window.view().hasFocus());

    QKeyEvent escape(QEvent::ShortcutOverride, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&window.view(), &escape);
    EXPECT(escape.isAccepted());

    auto check_shortcuts = [&](Qt::KeyboardModifier modifier) {
        for (int key = Qt::Key_1; key <= Qt::Key_9; ++key) {
            QKeyEvent shortcut(QEvent::ShortcutOverride, key, modifier);
            QApplication::sendEvent(&window.view(), &shortcut);
            if (shortcut.isAccepted())
                FAIL(ByteString::formatted("Web content overrode {}", QKeySequence(shortcut.keyCombination()).toString()));
        }
    };
    check_shortcuts(Qt::ControlModifier);
#if !defined(AK_OS_MACOS) && !defined(AK_OS_WINDOWS)
    check_shortcuts(Qt::AltModifier);
#endif
}

static void press_key_in_focused_widget(Qt::Key key)
{
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    auto* focus = QApplication::focusWidget();
    VERIFY(focus);
    QApplication::sendEvent(focus, &press);
}

TEST_CASE(escape_dismisses_javascript_dialogs_and_returns_to_the_page)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& view = window.view();
    load_html(view, R"~~~(
        <script>
            const confirmed = confirm("Continue?");
            const answer = prompt("Name?", "default");
            document.title = confirmed + ":" + answer;
            addEventListener("keydown", event => document.title = event.key);
        </script>
    )~~~"sv);

    auto* buttons = view.findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    auto* prompt = view.findChild<QLineEdit*>("LadybirdJavaScriptDialogPrompt");
    VERIFY(buttons && prompt);
    VERIFY(QTest::qWaitFor([&] { return buttons->isVisible(); }));
    EXPECT_EQ(QApplication::focusWidget(), buttons->button(QDialogButtonBox::Ok));
    press_key_in_focused_widget(Qt::Key_Escape);
    if (!QTest::qWaitFor([&] { return prompt->hasFocus(); })) {
        FAIL("Expected the prompt after pressing Escape in the confirmation dialog");
        return;
    }

    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return view.title() == "false:null"_utf16 && !view.is_loading(); }));

    view.setFocus();
    EXPECT(view.hasFocus());
    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return view.title() == "Escape"_utf16; }));
}

TEST_CASE(return_clicks_reload_on_the_crash_screen)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    window.view().on_crash_overlay_state_change(true);
    auto* reload = qobject_cast<QPushButton*>(QApplication::focusWidget());
    VERIFY(reload && window.view().isAncestorOf(reload));
    EXPECT(reload->text() == "Reload");
    bool clicked = false;
    auto connection = QObject::connect(reload, &QPushButton::clicked, [&] { clicked = true; });
    press_key_in_focused_widget(Qt::Key_Return);
    QObject::disconnect(connection);
    EXPECT(clicked);
}

TEST_CASE(extension_shortcuts_yield_to_browser_actions_and_shortcuts)
{
    HubConnection::the().async_ui_did_start();
    VERIFY(QTest::qWaitFor([] { return !HubConnection::the().extension_shortcuts(false).is_empty(); }));
    auto const& keys = HubConnection::the().extension_shortcuts(false);
    EXPECT_EQ(keys.size(), 4u);
    EXPECT(keys.contains_slow("Alt+Shift+P"sv));
    EXPECT(keys.contains_slow("Alt+Shift+S"sv));
    EXPECT(keys.contains_slow("Alt+Shift+U"sv));
    EXPECT(keys.contains_slow("Alt+Shift+Z"sv));

    BrowserWindow window({ URL::about_blank() });
    auto count = [&](QKeySequence const& key) {
        int matches = 0;
        for (auto* shortcut : window.findChildren<QShortcut*>()) {
            if (shortcut->keys().contains(key))
                ++matches;
        }
        return matches;
    };
    QKeySequence first(Qt::ALT | Qt::SHIFT | Qt::Key_P);
    QKeySequence second(Qt::ALT | Qt::SHIFT | Qt::Key_S);
    QKeySequence third(Qt::ALT | Qt::SHIFT | Qt::Key_Z);
    EXPECT_EQ(count(first), 1);
    EXPECT_EQ(count(second), 1);
    QAction action(&window);
    action.setShortcuts({ QKeySequence(Qt::Key_F2), first });
    window.addAction(&action);
    QShortcut shortcut(second, &window);
    window.update_extension_shortcuts();
    EXPECT_EQ(count(first), 0);
    EXPECT_EQ(count(second), 1);
    EXPECT_EQ(count(third), 1);
}

TEST_CASE(deleting_several_bookmarks_asks_in_the_page)
{
    auto& store = Application::bookmark_store();
    Vector<String> default_bookmarks;
    for (auto const& item : store.root_items())
        default_bookmarks.append(item.id);
    store.remove_items(default_bookmarks);
    store.add_bookmark(URL::about_blank(), "Blank"_string, {});
    store.add_folder("Folder"_string);

    auto& window = Application::the().new_window({ URL::about_bookmarks() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    auto& view = window.view();
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Bookmarks"_utf16 && !view.is_loading(); }));
    view.setFocus();

    // Showing the menu runs an event loop of its own, so a timer has to choose from it.
    bool chose_delete = false;
    QTimer menu_timer;
    QObject::connect(&menu_timer, &QTimer::timeout, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu)
            return;
        auto actions = menu->actions();
        menu->close();
        if (actions.first()->text() != "Open All in Tabs (1)")
            return;
        EXPECT(actions.last()->text() == "Delete");
        chose_delete = true;
        actions.last()->trigger();
    });
    menu_timer.start(10);

    // The page has nothing to select until it is sent the bookmarks, which can be after it has loaded.
    for (int attempt = 0; attempt < 10 && !chose_delete; ++attempt) {
        QKeyEvent select_all(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier, "a");
        QApplication::sendEvent(&view, &select_all);

        QPointF first_row { 400, 90 };
        QMouseEvent press(QEvent::MouseButtonPress, first_row, view.mapToGlobal(first_row), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, first_row, view.mapToGlobal(first_row), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &release);
        (void)QTest::qWaitFor([&] { return chose_delete; }, 1000);
    }
    VERIFY(chose_delete);

    auto* buttons = view.findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    auto* message = view.findChild<QLabel*>("LadybirdJavaScriptDialogMessage");
    VERIFY(buttons && message);
    VERIFY(QTest::qWaitFor([&] { return buttons->isVisible(); }));
    EXPECT(message->text() == "Delete 2 items? Deleting a folder also deletes everything in it.");

    // With no window manager, the window does not become active again by itself once the menu has closed.
    window.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return QApplication::focusWidget() == buttons->button(QDialogButtonBox::Ok); }));
    press_key_in_focused_widget(Qt::Key_Escape);
    VERIFY(QTest::qWaitFor([&] { return !buttons->isVisible() && view.hasFocus(); }));

    // The page only learns that the user cancelled after the dialog has closed, but has done so once it asks again.
    press_key_in_focused_widget(Qt::Key_Delete);
    VERIFY(QTest::qWaitFor([&] { return buttons->isVisible(); }));
    EXPECT_EQ(store.root_items().size(), 2u);
    buttons->button(QDialogButtonBox::Ok)->click();
    EXPECT(QTest::qWaitFor([&] { return store.root_items().is_empty(); }));
}

TEST_CASE(context_menu_of_a_bookmark_opens_between_two_pixels)
{
    auto& store = Application::bookmark_store();
    if (store.root_items().is_empty())
        store.add_bookmark(URL::about_blank(), "Blank"_string, {});

    auto& window = Application::the().new_window({ URL::about_bookmarks() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    auto& view = window.view();
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Bookmarks"_utf16 && !view.is_loading(); }));

    view.set_device_pixel_ratio(2);

    // Showing the menu runs an event loop of its own, so a timer has to close it.
    QString shown_menu;
    QTimer menu_timer;
    QObject::connect(&menu_timer, &QTimer::timeout, [&] {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
            shown_menu = menu->title();
            menu->close();
        }
    });
    menu_timer.start(10);

    auto menu_opens_at = [&](QPointF position, QString const& title) {
        shown_menu.clear();
        QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &release);
        return QTest::qWaitFor([&] { return shown_menu == title; }, 1000);
    };

    // The page has no rows until it is sent the bookmarks, which can be after it has loaded.
    bool shows_rows = false;
    for (int attempt = 0; attempt < 10 && !shows_rows; ++attempt)
        shows_rows = menu_opens_at({ 400, 90 }, "Bookmark Context Menu");
    VERIFY(shows_rows);

    // The pointer can be between two CSS pixels on a screen with a high pixel density.
    EXPECT(menu_opens_at({ 400.5, 90 }, "Bookmark Context Menu"));
    EXPECT(menu_opens_at({ 400, 90.5 }, "Bookmark Context Menu"));
    EXPECT(menu_opens_at({ 400.5, 300.5 }, "Bookmarks Bar Context Menu"));
}

TEST_CASE(bookmark_dialog_only_saves_when_accepted)
{
    auto& store = Application::bookmark_store();
    auto folder = store.add_folder("Folder"_string);
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));

    QWidget menu_parent;
    auto open_dialog = [&] {
        auto& menu = Application::bookmarks().create_context_menu(menu_parent, window.view(), Bookmarks::ContextMenuType::Folder, folder, folder);
        for (auto* action : menu.actions()) {
            if (action->text().startsWith("Edit Folder"))
                action->trigger();
        }
        VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
        QPointer<QWidget> dialog = QApplication::activeModalWidget();
        EXPECT(dialog->windowFlags().testFlag(Qt::FramelessWindowHint));

        auto* title = dialog->findChild<QLineEdit*>("LadybirdBookmarkDialogTitle");
        VERIFY(title);
        VERIFY(QTest::qWaitFor([&] { return QApplication::focusWidget() == title; }));
        title->setText("Renamed");
        return dialog;
    };
    auto folder_title = [&] { return store.find_item_by_id(folder)->folder().title; };

    auto dialog = open_dialog();
    press_key_in_focused_widget(Qt::Key_Escape);
    VERIFY(QTest::qWaitFor([&] { return !dialog; }));
    EXPECT_EQ(folder_title(), "Folder"_string);

    dialog = open_dialog();
    auto* cancel = dialog->findChild<QPushButton*>("LadybirdCardDialogDismissButton");
    VERIFY(cancel);
    cancel->setFocus();
    press_key_in_focused_widget(Qt::Key_Return);
    VERIFY(QTest::qWaitFor([&] { return !dialog; }));
    EXPECT_EQ(folder_title(), "Folder"_string);

    dialog = open_dialog();
    press_key_in_focused_widget(Qt::Key_Return);
    VERIFY(QTest::qWaitFor([&] { return !dialog; }));
    EXPECT_EQ(folder_title(), "Renamed"_string);

    store.remove_item(folder);
}

TEST_CASE(menu_for_several_bookmarks_also_opens_the_ones_in_folders)
{
    auto& store = Application::bookmark_store();
    auto folder = store.add_folder("Folder"_string);
    auto nested_folder = store.add_folder("Nested folder"_string, folder);
    auto empty_folder = store.add_folder("Empty folder"_string);
    store.add_bookmark(URL::about_blank(), "In the folder"_string, {}, folder);
    store.add_bookmark(URL::about_blank(), "In the nested folder"_string, {}, nested_folder);
    auto bookmark_in_folder = store.find_item_by_id(folder)->folder().children.last().id;

    QWidget parent;
    auto first_action = [&](std::initializer_list<String> ids) {
        auto& menu = Application::bookmarks().create_context_menu_for_items(parent, Vector<String> { ids }, [] { }, [] { });
        return menu.actions().first();
    };
    EXPECT(first_action({ folder, empty_folder })->text() == "Open All in Tabs (1)");
    EXPECT(first_action({ folder, bookmark_in_folder })->text() == "Open All in Tabs (1)");
    EXPECT(first_action({ empty_folder, nested_folder })->text() == "Open All in Tabs (1)");
    EXPECT(!first_action({ empty_folder })->text().startsWith("Open"));

    // A bookmark that is deleted while the menu is open does not open anymore.
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto* open_all = first_action({ folder, nested_folder });
    EXPECT(open_all->text() == "Open All in Tabs (2)");
    store.remove_item(nested_folder);
    open_all->trigger();
    EXPECT_EQ(window.tab_count(), 2);

    store.remove_items(Array { folder, empty_folder });
}

TEST_CASE(bookmarks_bar_on_the_extension_new_tab_page)
{
    auto& settings = Application::settings();
    auto appearance = settings.appearance();
    auto configured = settings.new_tab_page_url();
    ScopeGuard restore([&] {
        set_new_tab_page(configured);
        settings.set_appearance(appearance);
    });
    settings.set_appearance({ .show_bookmarks_bar = WebView::ShowBookmarksBar::OnNewTabPage });
    set_new_tab_page(URL::about_newtab());
    auto& window = Application::the().open_new_window(WebView::IsPrivate::No);
    auto close_window = delete_after_test(window);
    auto& view = window.view();
    auto& bar = window.bookmarks_bar();
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Extension new tab"_utf16 && !view.is_loading(); }));
    EXPECT(bar.isVisible());

    auto page = view.url();
    HubClientStub& hub = HubConnection::the();
    hub.new_tab_page_override_changed({});
    EXPECT(!bar.isVisible());
    hub.new_tab_page_override_changed(page);
    EXPECT(bar.isVisible());

    set_new_tab_page(URL::about_blank());
    EXPECT(!bar.isVisible());
    set_new_tab_page(URL::about_newtab());
    EXPECT(bar.isVisible());

    auto fragment = page;
    fragment.set_fragment("section"sv);
    view.load(fragment);
    VERIFY(QTest::qWaitFor([&] { return view.url() == fragment; }));
    EXPECT(bar.isVisible());

    auto query = page;
    query.set_query("other"sv);
    view.load(query);
    VERIFY(QTest::qWaitFor([&] { return view.url() == query && !view.is_loading(); }));
    EXPECT(!bar.isVisible());

    view.traverse_the_history_by_delta(-1);
    VERIFY(QTest::qWaitFor([&] { return view.url() == fragment && !view.is_loading(); }));
    EXPECT(bar.isVisible());

    fragment.set_fragment("move"sv);
    view.load(fragment);
    auto other = URL::Parser::basic_parse("other.html?state"sv, page).release_value();
    VERIFY(QTest::qWaitFor([&] { return view.url() == other; }));
    EXPECT(bar.isVisible());
    set_new_tab_page(page);
    EXPECT(bar.isVisible());
    set_new_tab_page(URL::about_newtab());

    view.reload(WebView::BypassCache::No);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Other page"_utf16 && !view.is_loading(); }));
    EXPECT(!bar.isVisible());

    set_new_tab_page(other);
    EXPECT(bar.isVisible());
    set_new_tab_page(URL::about_newtab());
    EXPECT(!bar.isVisible());

    other.set_fragment("disguise"sv);
    view.load(other);
    VERIFY(QTest::qWaitFor([&] { return view.url() == page; }));
    EXPECT(!bar.isVisible());
    set_new_tab_page(page);
    EXPECT(!bar.isVisible());
    set_new_tab_page(URL::about_newtab());

    view.load(URL::about_newtab());
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Extension new tab"_utf16 && !view.is_loading(); }));
    EXPECT(bar.isVisible());

    // The fragment of any other page may be what tells two of its views apart.
    auto custom = URL::Parser::basic_parse("data:text/html,Custom#home"sv).release_value();
    set_new_tab_page(custom);
    view.load(custom);
    VERIFY(QTest::qWaitFor([&] { return view.url() == custom && !view.is_loading(); }));
    EXPECT(bar.isVisible());
    custom.set_fragment("editor"sv);
    view.load(custom);
    VERIFY(QTest::qWaitFor([&] { return view.url() == custom; }));
    EXPECT(!bar.isVisible());
    set_new_tab_page(URL::about_newtab());

    auto& private_window = Application::the().open_new_window(WebView::IsPrivate::Yes);
    auto close_private_window = delete_after_test(private_window);
    VERIFY(QTest::qWaitFor([&] { return private_window.view().url() == URL::about_newtab(); }));
    EXPECT(private_window.bookmarks_bar().isVisible());
}

static void expect_new_tabs_in_session(BrowserWindow& window, int new_tab_count, WebView::SessionKey const& session_key)
{
    EXPECT_EQ(window.tab_count(), 1 + new_tab_count);
    for (int i = 1; i < window.tab_count(); ++i)
        EXPECT(window.tab_at(i)->session_key() == session_key);
}

TEST_CASE(v6_bookmarks_opened_at_once_stay_in_the_container_of_the_tab)
{
    auto& store = Application::bookmark_store();
    auto folder = store.add_folder("Folder"_string);
    store.add_bookmark(unreachable_url("one"sv), "One"_string, {}, folder);
    store.add_bookmark(unreachable_url("two"sv), "Two"_string, {}, folder);
    Vector<String> bookmarks;
    for (auto const& child : store.find_item_by_id(folder)->folder().children)
        bookmarks.append(child.id);
    QWidget parent;

    // The one menu is that of the folder, and the other that of the bookmarks selected in it.
    for (auto opens_folder : { true, false }) {
        auto open_all = [&] {
            auto& menu = opens_folder ? Application::bookmarks().create_folder_menu(parent, *store.find_item_by_id(folder)) : Application::bookmarks().create_context_menu_for_items(parent, bookmarks, [] { }, [] { });
            for (auto* action : menu.actions()) {
                if (action->text() == "Open All in Tabs (2)")
                    return action->trigger();
            }
            VERIFY_NOT_REACHED();
        };
        auto& window = Application::the().new_window({ URL::about_blank() });
        auto container = first_container(window);
        window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
        window.close_tab_without_keeping_it(0);
        VERIFY(Application::the().active_window_if_any() == &window);
        open_all();
        expect_new_tabs_in_session(window, 2, container);
        window.close();

        auto& private_window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
        VERIFY(Application::the().active_window_if_any() == &private_window);
        open_all();
        expect_new_tabs_in_session(private_window, 2, WebView::PrivateSession {});
        private_window.close();
    }
    store.remove_item(folder);
}

TEST_CASE(v6_links_dropped_on_a_container_tab_stay_in_its_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    window.close_tab_without_keeping_it(0);
    emit window.view().urls_dropped({ QUrl("http://127.0.0.1:1/one"), QUrl("http://127.0.0.1:1/two"), QUrl("http://127.0.0.1:1/three") });
    expect_new_tabs_in_session(window, 2, container);
    EXPECT(window.tab_at(0)->session_key() == container);
}

TEST_CASE(all_site_settings_of_a_container_tab_are_on_the_containers_page)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto open_all_site_settings = [&](Tab& tab) {
        VERIFY(QTest::qWaitFor([&] { return !tab.view().is_loading(); }));
        window.activate_tab(window.tab_index(&tab));
        tab.location_edit().on_site_settings_requested();
        for (auto* link : tab.findChildren<QPushButton*>("LadybirdPopoverLink")) {
            if (link->text() == "All site settings" && link->isVisible()) {
                link->click();
                break;
            }
        }
        VERIFY(window.current_tab() != &tab);
        return window.current_tab();
    };
    auto* settings = open_all_site_settings(*window.tab_at(0));
    EXPECT(settings->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(QTest::qWaitFor([&] { return settings->url().serialize() == "about:settings#permissions"sv; }));

    auto& container_tab = window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), first_container(window));
    auto* containers = open_all_site_settings(container_tab);
    EXPECT(containers->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(QTest::qWaitFor([&] { return containers->url().serialize() == "about:containers"sv; }));
}

TEST_CASE(middle_click_opens_a_bookmark_in_the_clicked_window)
{
    Application::settings().set_appearance({ .show_bookmarks_bar = WebView::ShowBookmarksBar::Always });
    Application::bookmark_store().add_bookmark(URL::about_blank(), "Example"_string, {});

    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    VERIFY(Application::the().active_window_if_any() == &other_window);

    auto& bar = window.bookmarks_bar();
    auto* button = bar.widgetForAction(bar.actions().last());
    VERIFY(button);

    auto center = button->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, center, button->mapToGlobal(center), Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(button, &press);
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() + other_window.tab_count() == 3; }));
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT_EQ(other_window.tab_count(), 1);
}

static QPointer<MessagePopover> show_popover(BrowserWindow& window)
{
    QPointer popover = new MessagePopover(&window, 400, "Title", "Body", {}, { "Accept", {} });
    popover->show();
    return popover;
}

// Qt activates the window of a popup once the popup closes, so a popup has to be gone before another window is
// activated, or its window would come back in front of that one.
TEST_CASE(new_window_closes_the_popups_of_other_windows)
{
    auto& window = Application::the().new_window({ URL::about_blank() });

    auto open_popover = show_popover(window);
    EXPECT_EQ(QApplication::activePopupWidget(), open_popover.data());
    Application::the().new_window({ URL::about_blank() });
    EXPECT(!open_popover->isVisible());
    EXPECT_EQ(QApplication::activePopupWidget(), nullptr);

    auto closing_popover = show_popover(window);
    closing_popover->close();
    Application::the().new_window({ URL::about_blank() });
    EXPECT(!closing_popover->isVisible());
    EXPECT_EQ(QApplication::activePopupWidget(), nullptr);

    QMenu menu(&window);
    menu.addAction("Item");
    menu.popup({});
    EXPECT_EQ(QApplication::activePopupWidget(), &menu);
    Application::the().new_window({ URL::about_blank() });
    EXPECT(!menu.isVisible());
    EXPECT_EQ(QApplication::activePopupWidget(), nullptr);
}

TEST_CASE(window_brought_to_front_closes_only_the_popups_of_other_windows)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& other_window = Application::the().new_window({ URL::about_blank() });

    auto popover = show_popover(window);
    window.bring_to_front();
    EXPECT(popover->isVisible());
    other_window.bring_to_front();
    EXPECT(!popover->isVisible());
}

TEST_CASE(passkey_prompt_waits_for_its_window_while_another_window_is_in_front)
{
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));

    auto is_answered = false;
    window.view().on_request_passkey_choice(WebView::PasskeyChoiceKind::Account, "example.com"_string, { "Passkey"_utf16 }, [&](auto) { is_answered = true; });
    QPointer prompt = QApplication::activePopupWidget();
    VERIFY(prompt);

    close_popups_of_other_windows(other_window);
    EXPECT(!prompt->isVisible());
    QTest::qWait(50);
    EXPECT(!is_answered);
    window.view().on_dismiss_passkey_prompt();
}

TEST_CASE(permission_prompt_waits_for_its_window_while_another_window_is_in_front)
{
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));

    WebView::PermissionPromptRequest request { Web::Permissions::PermissionName::Geolocation, URL::about_blank().origin() };
    auto is_answered = false;
    window.view().on_request_permission(request, [&](auto) { is_answered = true; });
    QPointer prompt = QApplication::activePopupWidget();
    VERIFY(prompt);

    // A window manager can take a while to activate the other window, and the prompt must not be dismissed until then.
    close_popups_of_other_windows(other_window);
    EXPECT(!prompt->isVisible());
    QTest::qWait(50);
    EXPECT(!is_answered);

    other_window.bring_to_front();
    EXPECT(QTest::qWaitFor([&] { return QApplication::activeWindow() == &other_window; }));
    QTest::qWait(50);
    EXPECT(!is_answered);
    window.view().on_cancel_permission_prompt(request);
}

static Optional<String> do_window_request(WebView::WindowRequest const& request, Optional<u64>* new_window_key = nullptr)
{
    Optional<String> error;
    auto is_done = false;
    Application::the().do_window_request(request, [&](Optional<String> request_error, Optional<u64> window_key) {
        error = move(request_error);
        if (new_window_key)
            *new_window_key = window_key;
        is_done = true;
    });
    VERIFY(QTest::qWaitFor([&] { return is_done; }));
    return error;
}

static WebView::WindowRequest request_for_popup_window(StringView url)
{
    WebView::WindowRequest request;
    request.kind = WebView::WindowRequest::Kind::OpenWindow;
    request.urls.append(URL::Parser::basic_parse(url).release_value());
    request.extension_name = "Extension"_string;
    request.is_popup = true;
    return request;
}

static HubWindow* open_popup_window(WebView::WindowRequest const& request)
{
    Optional<u64> key;
    EXPECT(!do_window_request(request, &key).has_value());
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* window = as_if<HubWindow>(widget); window && window->hub_window_key() == key)
            return window;
    }
    return nullptr;
}

class UpdateOfferObserver final : public QObject {
public:
    UpdateOfferObserver()
    {
        qApp->installEventFilter(this);
    }

    bool application_active { false };
    QPointer<QWidget> alerted;
    QPointer<QWidget> raised;

private:
    TemporaryChange<Function<bool()>> m_active { Application::the().is_active, [this] { return application_active; } };
    TemporaryChange<Function<void(QWidget&)>> m_alert { Application::the().alert, [this](QWidget& window) { alerted = &window; } };

    virtual bool eventFilter(QObject* object, QEvent* event) override
    {
        auto* widget = qobject_cast<QWidget*>(object);
        if (event->type() == QEvent::ZOrderChange && widget && widget->isWindow())
            raised = widget;
        return false;
    }
};

TEST_CASE(background_focus_update_offers)
{
    auto& application = Application::the();
    QPointer window = &application.new_window({});
    VERIFY(QTest::qWaitFor([&] { return window->isActiveWindow(); }));
    auto check_offer = [&](auto offer) {
        UpdateOfferObserver observer;
        offer();
        EXPECT(application.update_button_label().has_value());
        EXPECT(!QApplication::activePopupWidget());
        EXPECT(!observer.raised);
        EXPECT(observer.alerted == window);
        observer.alerted = nullptr;
        observer.application_active = true;
        offer();
        auto* popup = as_if<MessagePopover>(QApplication::activePopupWidget());
        VERIFY(popup);
        EXPECT(popup->isVisible());
        EXPECT(observer.raised == popup);
        EXPECT(!observer.alerted);
        popup->close_immediately();
        VERIFY(QTest::qWaitFor([&] { return window->isActiveWindow(); }));
    };
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    check_offer([] {
        HubClientStub& ui = HubConnection::the();
        ui.app_display_update_check_result(WebView::UpdateCheckResult::Kind::UpdateAvailable, "1.2.3"_string, {}, WebView::InstallMethod::Source, WebView::UpdateCheckTrigger::Automatic);
    });
#endif
    check_offer([&] { application.offer_restart_after_update(WebView::UpdateCheckTrigger::Automatic); });
    window->close();
    VERIFY(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(unsigned_extension_install_requires_opt_in_and_confirmation)
{
    auto& settings = Application::settings();
    constexpr auto allow_unsigned = WebView::ConfigVariableID::AllowUnsignedExtensions;
    EXPECT(!settings.config_variable_as_bool(allow_unsigned));

    auto path = QFileInfo(__FILE__).dir().absoluteFilePath("../../LibWeb/Extensions/packed.xpi");
    VERIFY(QFileInfo::exists(path));
    auto ask_to_install = [&] {
        HubConnection::the().async_install_extension_from_file(ak_byte_string_from_qstring(path));
        VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
        return QPointer<QDialog>(qobject_cast<QDialog*>(QApplication::activeModalWidget()));
    };

    auto notice = ask_to_install();
    VERIFY(notice);
    auto* message = notice->findChild<QLabel*>("LadybirdCardDialogText");
    VERIFY(message);
    EXPECT(message->text().contains("Allow unsigned extensions"));
    auto* dismiss_notice = notice->findChild<QPushButton*>("LadybirdCardDialogDismissButton");
    VERIFY(dismiss_notice);
    dismiss_notice->click();
    VERIFY(QTest::qWaitFor([&] { return !notice; }));

    settings.set_config_variable(allow_unsigned, true);
    auto prompt = ask_to_install();
    VERIFY(prompt);
    auto* confirmation = prompt->findChild<QCheckBox*>();
    auto* cancel = prompt->findChild<QPushButton*>("LadybirdCardDialogDismissButton");
    auto* accept = prompt->findChild<QPushButton*>("LadybirdCardDialogAcceptButton");
    VERIFY(confirmation && cancel && accept);
    EXPECT(cancel->isDefault());
    EXPECT(!confirmation->isChecked());
    EXPECT(!accept->isEnabled());
    confirmation->click();
    EXPECT(accept->isEnabled());
    EXPECT(cancel->isDefault());
    // Enter only presses the accept button while that has the focus.
    accept->setFocus();
    EXPECT(QTest::qWaitFor([&] { return accept->isDefault() && !cancel->isDefault(); }));
    confirmation->setFocus();
    EXPECT(QTest::qWaitFor([&] { return cancel->isDefault() && !accept->isDefault(); }));
    confirmation->click();
    EXPECT(!accept->isEnabled());
    prompt->reject();
    VERIFY(QTest::qWaitFor([&] { return !prompt; }));
    settings.set_config_variable(allow_unsigned, false);
}

TEST_CASE(extension_install_prompt_fits_on_a_screen_that_is_too_short_for_all_permissions)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));

    Hub::ExtensionInstallPrompt prompt;
    prompt.title = "Add Extension?"_string;
    prompt.version_line = "Version 1.0"_string;
    prompt.intro = "It will be able to:"_string;
    prompt.groups.append({ "Websites"_string, {} });
    for (int i = 0; i < 50; ++i)
        prompt.groups.last().lines.append(MUST(String::formatted("Read and change data on site {}", i)));
    // This is long enough that the prompt would be taller than the screen if the list did not give way.
    prompt.notice = MUST(String::repeated("This text takes up some of the height. "_string, 20));
    show_extension_install_prompt(prompt, [](bool) { FAIL("Prompt was closed without acceptance"); });

    VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* list = dialog->findChild<QScrollArea*>("LadybirdExtensionDialogList");
    auto* accept = dialog->findChild<QPushButton*>("LadybirdCardDialogAcceptButton");
    VERIFY(list && accept);
    EXPECT(dialog->height() <= window.screen()->availableGeometry().height());
    EXPECT(dialog->rect().contains(QRect(accept->mapTo(dialog, QPoint {}), accept->size())));
    EXPECT(list->verticalScrollBar()->maximum() > 0);

    dialog->close();
    VERIFY(QTest::qWaitFor([&] { return !dialog; }));
}

static constexpr auto slow_popup_extension_id = "slow-popup@extensions.tests.ladybird.org"sv;

// Puts the button of the extension in the toolbar of the window, and returns it once it is there.
static QToolButton* button_of_extension(BrowserWindow& window, StringView extension_id)
{
    auto find_button = [&]() -> QToolButton* {
        for (auto* button : window.findChildren<QToolButton*>()) {
            if (button->property("extensionId").toString() == qstring_from_ak_string(extension_id))
                return button;
        }
        return nullptr;
    };
    // The Hub tells of the buttons of extensions once the UI has started, which the main function of the browser tells it.
    HubConnection::the().async_ui_did_start();
    if (!QTest::qWaitFor([] { return !extension_actions().is_empty(); }))
        return nullptr;
    HubConnection::the().async_set_extension_pinned(MUST(String::from_utf8(extension_id)), true);
    if (!QTest::qWaitFor([&] { return find_button() != nullptr; }))
        return nullptr;
    return find_button();
}

static QToolButton* button_of_slow_popup(BrowserWindow& window)
{
    return button_of_extension(window, slow_popup_extension_id);
}

static ExtensionPopover* extension_popover(BrowserWindow& window)
{
    for (auto* widget : window.findChildren<QWidget*>()) {
        if (auto* popover = as_if<ExtensionPopover>(widget))
            return popover;
    }
    return nullptr;
}

static QPointer<ExtensionPopover> open_popup_from_button(BrowserWindow& window, QToolButton& button)
{
    button.click();
    VERIFY(QTest::qWaitFor([&] { return extension_popover(window) != nullptr; }));
    return extension_popover(window);
}

TEST_CASE(extension_popup_is_at_its_button_as_it_is_shown)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    // NB: The activation of a window closes the popovers of the others.
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    auto* button = button_of_slow_popup(window);
    VERIFY(button);

    auto popover = open_popup_from_button(window, *button);
    Optional<QPoint> position_as_shown;
    popover->on_visibility_change = [&](bool visible) {
        if (visible)
            position_as_shown = popover->pos();
    };
    VERIFY(QTest::qWaitFor([&] { return popover && popover->isVisible(); }));
    EXPECT(position_as_shown == popover->pos());

    popover->dismiss();
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
}

TEST_CASE(extension_popup_is_shown_once_its_page_has_content_at_its_final_size)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto* button = button_of_slow_popup(window);
    VERIFY(button);

    auto popover = open_popup_from_button(window, *button);
    EXPECT(popover->is_open());
    EXPECT(!popover->isVisible());
    EXPECT(button->isChecked());

    Vector<QSize> sizes;
    popover->on_size_change = [&] {
        if (popover->isVisible())
            sizes.append(popover->card().size());
    };
    VERIFY(QTest::qWaitFor([&] { return popover->isVisible(); }));
    EXPECT(button->isChecked());
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);
    EXPECT(view->on_request_alert);
    EXPECT(view->on_request_confirm);
    EXPECT(view->on_request_prompt);
    EXPECT(view->on_request_color_picker);
    EXPECT(view->on_request_date_picker);
    EXPECT(view->on_request_file_picker);
    EXPECT_EQ(view->size(), QSize(240, 100));
#ifndef LADYBIRD_QT_USE_IOSURFACE_LAYER
    // The page was painted before the popover was shown, so its first frame has the content. Qt does not paint the page
    // of a view that shows it in a layer of its own.
    EXPECT_EQ(view->grab().toImage().pixelColor(200, 80), QColor(Qt::green));
#endif
    QTest::qWait(100);
    EXPECT(sizes.is_empty());

    popover->dismiss();
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
    EXPECT(!button->isChecked());
}

TEST_CASE(extension_popup_waits_for_a_frame_at_the_latest_size)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto* button = button_of_slow_popup(window);
    VERIFY(button);
    auto popover = open_popup_from_button(window, *button);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);

    HubClientStub& hub = HubConnection::the();
    popover->on_size_change = [&] {
        if (view->size() != QSize(240, 100))
            return;
        hub.extension_popup_show(popover->view_id());
        EXPECT(!popover->isVisible());
        hub.extension_popup_resize(popover->view_id(), { 250, 110 });
    };

    QEventLoop loop;
    popover->on_visibility_change = [&](bool visible) {
        if (!visible)
            return;
        EXPECT_EQ(view->size(), QSize(250, 110));
        auto frame = view->backing_stores().displayed_frame();
        EXPECT(frame.has_value());
        if (frame.has_value()) {
            auto scale = view->device_pixel_ratio();
            EXPECT_EQ(frame->size, Gfx::IntSize(static_cast<int>(250 * scale), static_cast<int>(110 * scale)));
        }
        loop.quit();
    };
    bool timed_out = false;
    QTimer::singleShot(10'000, &loop, [&] {
        timed_out = true;
        loop.quit();
    });
    loop.exec();
    EXPECT(!timed_out);
    popover->dismiss();
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
}

TEST_CASE(extension_popup_opens_even_if_no_frame_matches_its_viewport)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto* button = button_of_slow_popup(window);
    VERIFY(button);
    auto popover = open_popup_from_button(window, *button);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);

    HubClientStub& hub = HubConnection::the();
    bool requested_show = false;
    popover->on_size_change = [&] {
        if (view->size() != QSize(240, 100))
            return;
        view->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
        hub.extension_popup_resize(popover->view_id(), { 250, 110 });
        hub.extension_popup_show(popover->view_id());
        EXPECT(!popover->isVisible());
        requested_show = true;
    };
    VERIFY(QTest::qWaitFor([&] { return requested_show; }));
    EXPECT(QTest::qWaitFor([&] { return popover && popover->isVisible(); }, 2000));

    VERIFY(popover);
    popover->dismiss();
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
    EXPECT(!button->isChecked());
}

// QApplication::sendEvent() marks an event as one that did not come from the system, which input from the user does.
// QEvent lets this class, which QtTest uses for the same, mark an event as such.
class QSpontaneKeyEvent {
public:
    static void set_spontaneous(QEvent& event) { event.setSpontaneous(); }
};

static void send_input_from_user(QWidget& widget, QEvent& event)
{
    QSpontaneKeyEvent::set_spontaneous(event);
    QApplication::instance()->notify(&widget, &event);
}

TEST_CASE(extension_popup_scrolls_to_the_end_at_default_and_per_site_zoom)
{
    auto& settings = Application::settings();
    auto check_popup = [&](double default_zoom, double tab_zoom) {
        settings.apply_changes(ByteString::formatted(R"({{"content":{{"defaultZoomLevelFactor":{},"zoomPerHost":{{"blank":{}}}}}}})", default_zoom, tab_zoom));

        auto& window = Application::the().new_window({ URL::about_blank() });
        window.resize(560, 420);
        window.move(0, 0);
        auto* button = button_of_extension(window, "large-popup@extensions.tests.ladybird.org"sv);
        VERIFY(button);
        VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow() && window.view().zoom_level() == tab_zoom; }));

        button->click();
        VERIFY(QTest::qWaitFor([&] { return extension_popover(window) != nullptr; }));
        QPointer popover = extension_popover(window);
        // The popover can show a picture of the card while it fades in. Qt sends the whole wheel gesture to the
        // widget under the pointer when it starts.
        VERIFY(QTest::qWaitFor([&] { return popover && popover->card().isVisible(); }));
        auto* view = popover->findChild<WebContentView*>();
        VERIFY(view);
        auto& card = popover->card();
        EXPECT(button->screen()->availableGeometry().contains(QRect(card.mapToGlobal(QPoint()), card.size())));
        EXPECT(view->width() <= 800);
        EXPECT_EQ(view->height(), 600);
        EXPECT_EQ(view->zoom_level(), 1.0);

        auto send_wheel = [&](Qt::ScrollPhase phase, QPoint pixel_delta) {
            auto global = view->mapToGlobal(view->rect().center());
            QWheelEvent wheel(window.windowHandle()->mapFromGlobal(global), global, pixel_delta, {}, Qt::NoButton, Qt::NoModifier, phase, false);
            QSpontaneKeyEvent::set_spontaneous(wheel);
            static_cast<QObject*>(window.windowHandle())->event(&wheel);
        };
        QTimer scroll;
        QObject::connect(&scroll, &QTimer::timeout, view, [&] { send_wheel(Qt::ScrollUpdate, { 0, -400 }); });
        send_wheel(Qt::ScrollBegin, {});
        scroll.start(100);
        EXPECT(QTest::qWaitFor([&] { return popover && view->title() == "Reached end"_utf16; }));
        scroll.stop();
        send_wheel(Qt::ScrollEnd, {});
        popover->dismiss();
        VERIFY(QTest::qWaitFor([&] { return !popover; }));
    };
    check_popup(1.0, 1.0);
    check_popup(1.0, 1.3);
    check_popup(1.3, 1.3);
    settings.apply_changes(R"({"content":{"defaultZoomLevelFactor":1,"zoomPerHost":{"blank":null}}})"sv);
}

TEST_CASE(link_menu_shows_copy_for_selected_link_text)
{
    auto& view = Application::the().new_window({ URL::about_blank() }).view();
    load_html(view, "<title>Selected link</title><a href=\"https://example.com/\" style=\"font-size: 64px\">link</a><script>getSelection().selectAllChildren(document.querySelector(\"a\"))</script>"sv);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Selected link"_utf16 && !view.is_loading(); }));

    // The menu runs a nested event loop, which the timer runs in.
    bool is_link_menu = false;
    bool shows_copy = false;
    QTimer find_menu;
    QObject::connect(&find_menu, &QTimer::timeout, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu)
            return;
        find_menu.stop();
        is_link_menu = menu->title() == "Link Context Menu";
        shows_copy = menu_shows(*menu, *Application::the().copy_selection_action());
        menu->close();
    });
    find_menu.start(10);

    QPoint position { 40, 40 };
    QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    send_input_from_user(view, press);
    QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
    send_input_from_user(view, release);
    VERIFY(QTest::qWaitFor([&] { return !find_menu.isActive(); }));
    EXPECT(is_link_menu);
    EXPECT(shows_copy);
}

TEST_CASE(vertical_text_cursor)
{
    auto x11_fallback = draw_vertical_text_cursor(2, true);
    EXPECT(x11_fallback.pixmap().size() == QSize(48, 48));
    EXPECT(x11_fallback.hotSpot() == QPoint(24, 24));
    EXPECT(draw_vertical_text_cursor(2, false).hotSpot() == QPoint(12, 12));
#if defined(AK_OS_LINUX) && !defined(AK_OS_ANDROID)
    if (auto native = system_vertical_text_cursor(1, true, 24); native.has_value()) {
        auto scaled = system_vertical_text_cursor(2, true, 24);
        VERIFY(scaled.has_value());
        EXPECT(scaled->pixmap().size() == native->pixmap().size());
        EXPECT(scaled->hotSpot() == native->hotSpot());
        EXPECT_EQ(scaled->pixmap().devicePixelRatio(), 2);
    }
#endif

    auto& view = Application::the().new_window({ URL::about_blank() }).view();
    load_html(view, "<title>Vertical cursor</title><style>html { cursor: vertical-text }</style>"sv);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Vertical cursor"_utf16 && !view.is_loading(); }));

    auto position = view.rect().center();
    QMouseEvent move(QEvent::MouseMove, position, view.mapToGlobal(position), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    send_input_from_user(view, move);
    if (!QTest::qWaitFor([&] { return view.cursor().shape() == Qt::BitmapCursor; })) {
        FAIL("Expected a bitmap cursor for vertical text");
        return;
    }
    auto cursor = view.cursor();
    auto pixmap = cursor.pixmap();
    EXPECT_EQ(pixmap.devicePixelRatio(), view.devicePixelRatioF());
#ifdef AK_OS_MACOS
    Test::check_vertical_text_cursor(cursor);
#else
    EXPECT(QRectF(QPointF(), pixmap.deviceIndependentSize()).contains(cursor.hotSpot()));
#endif
    auto bounds = QRegion(pixmap.mask()).boundingRect();
    EXPECT(bounds.width() > bounds.height());

    auto scale = view.device_pixel_ratio() == 1 ? 2 : 1;
    view.set_device_pixel_ratio(scale);
    EXPECT_EQ(view.cursor().pixmap().devicePixelRatio(), scale);
#ifdef AK_OS_MACOS
    Test::check_vertical_text_cursor(view.cursor());
#else
    VERIFY(QTest::qWaitFor([&] { return view.hasFocus(); }));
    view.on_pointer_lock_change(true, "example.com"_string);
    view.set_device_pixel_ratio(pixmap.devicePixelRatio());
    EXPECT_EQ(view.cursor().shape(), Qt::BlankCursor);
    view.on_pointer_lock_change(false, {});
    EXPECT_EQ(view.cursor().pixmap().devicePixelRatio(), pixmap.devicePixelRatio());

    view.on_pointer_lock_change(true, "example.com"_string);
    view.on_cursor_change(Gfx::StandardCursor::Hand);
    view.set_device_pixel_ratio(scale);
    view.on_pointer_lock_change(false, {});
    EXPECT_EQ(view.cursor().shape(), Qt::PointingHandCursor);
#endif

    for (auto zoom : { Gfx::StandardCursor::ZoomIn, Gfx::StandardCursor::ZoomOut }) {
        view.on_cursor_change(zoom);
        EXPECT_EQ(view.cursor().pixmap().devicePixelRatio(), view.device_pixel_ratio());
        auto new_scale = view.device_pixel_ratio() == 1 ? 2 : 1;
        view.set_device_pixel_ratio(new_scale);
        EXPECT_EQ(view.cursor().pixmap().devicePixelRatio(), new_scale);
    }
}

static void send_mouse_event(QWidget& widget, QEvent::Type type, Qt::MouseButtons buttons)
{
    auto position = widget.rect().center();
    QMouseEvent event(type, position, widget.mapToGlobal(position), Qt::LeftButton, buttons, Qt::NoModifier);
    send_input_from_user(widget, event);
}

static void send_key_event(QWidget& widget, QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, QString const& text = {})
{
    QKeyEvent event(type, key, modifiers, text);
    send_input_from_user(widget, event);
}

TEST_CASE(javascript_dialogs_identify_a_cross_origin_frame)
{
    Test::PageServer server([](StringView path) {
        if (path == "/frame"sv)
            return Test::PageResponse { .body = R"(<script>alert("Alert"); confirm("Confirm"); prompt("Prompt");</script>)"sv };
        return Test::PageResponse { .body = R"(
            <iframe></iframe>
            <script>
                frames[0].location = "http://127.0.0.1:" + location.port + "/frame";
                onload = () => {
                    alert("Top");
                    document.querySelector("iframe").src = "data:text/html,<script>alert('Opaque')<\/script>";
                };
            </script>
        )"sv };
    });
    auto& window = Application::the().new_window({ server.url("localhost"sv, "/"sv) });
    auto& view = window.view();
    auto* title = view.findChild<QLabel*>("LadybirdJavaScriptDialogTitle");
    auto* message = view.findChild<QLabel*>("LadybirdJavaScriptDialogMessage");
    auto* buttons = view.findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(title && message && buttons);
    auto origin = qstring_from_ak_string(server.url("127.0.0.1"sv, "/frame"sv).origin().serialize());
    auto check_dialog = [&](QString const& text, QString const& expected_title) {
        VERIFY(QTest::qWaitFor([&] { return buttons->isVisible() && message->text() == text; }));
        EXPECT_EQ(title->text(), expected_title);
        buttons->button(QDialogButtonBox::Ok)->click();
    };
    for (auto text : { "Alert", "Confirm", "Prompt" })
        check_dialog(text, "Frame from " + origin + " says");
    check_dialog("Top", "localhost says");
    check_dialog("Opaque", "This document says");
}

struct OpenExtensionPopup {
    QPointer<ExtensionPopover> popover;
    QToolButton* button;
};

static OpenExtensionPopup open_extension_popup(BrowserWindow& window)
{
    window.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow(); }));
    auto* button = button_of_slow_popup(window);
    VERIFY(button);
    auto popover = open_popup_from_button(window, *button);
    VERIFY(QTest::qWaitFor([&] { return popover && popover->isVisible(); }));
    return { popover, button };
}

TEST_CASE(extension_popup_dialog_fits_a_short_page)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);
    auto* title = view->findChild<QLabel*>("LadybirdJavaScriptDialogTitle");
    auto* label = view->findChild<QLabel*>("LadybirdJavaScriptDialogMessage");
    auto* area = view->findChild<QScrollArea*>("LadybirdJavaScriptDialogMessageArea");
    auto* buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(title && label && area && buttons);
    auto fits = [&](QWidget& widget) {
        return widget.isVisible() && !widget.size().isEmpty() && view->rect().contains(QRect(widget.mapTo(view, QPoint {}), widget.size()));
    };

    HubClientStub& ui = HubConnection::the();
    popover->set_page_size({ 100, 40 });
    auto message = QString("A question about this choice.\n").repeated(60);
    EXPECT(!MUST(ui.handle(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), view->url().origin(), utf16_string_from_qstring(message)))));
    EXPECT(QTest::qWaitFor([&] { return area->viewport()->height() >= 3 * label->fontMetrics().lineSpacing(); }));
    popover->set_page_size({ 25, 25 });
    EXPECT(QTest::qWaitFor([&] { return fits(*title) && fits(*area) && fits(*buttons); }));
    EXPECT(label->isVisible() && label->height() > 0 && label->text() == message);
    EXPECT(area->viewport()->height() >= 3 * label->fontMetrics().lineSpacing());
    EXPECT(area->verticalScrollBar()->maximum() > 0);
    EXPECT(view->screen()->availableGeometry().contains(QRect(view->mapToGlobal(QPoint {}), view->size())));
    for (auto* choice : buttons->buttons())
        EXPECT(fits(*choice));
    buttons->button(QDialogButtonBox::Cancel)->click();
    EXPECT(view->size() == QSize(25, 25));

    EXPECT(!MUST(ui.handle(make<Messages::HubClient::ViewRequestPrompt>(popover->view_id(), view->url().origin(), "Name?"_utf16, "Default"_utf16))));
    auto* prompt = view->findChild<QLineEdit*>("LadybirdJavaScriptDialogPrompt");
    auto* block = view->findChild<QCheckBox*>("LadybirdJavaScriptDialogBlockFurtherDialogs");
    VERIFY(prompt && block);
    EXPECT(QTest::qWaitFor([&] { return fits(*title) && fits(*label) && fits(*prompt) && fits(*block) && fits(*buttons); }));
    EXPECT(label->text() == "Name?" && area->viewport()->height() >= label->fontMetrics().height());
    buttons->button(QDialogButtonBox::Ok)->click();
    EXPECT(view->size() == QSize(25, 25));
}

TEST_CASE(extension_popup_dialog_ignores_input_when_first_shown)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);
    popover->set_page_size({ 520, 400 });
    HubClientStub& ui = HubConnection::the();
    EXPECT(!MUST(ui.handle(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), view->url().origin(), "Continue?"_utf16))));
    auto* buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(buttons && buttons->isVisible());
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    VERIFY(ok && ok->isVisible() && !ok->size().isEmpty());
    send_mouse_event(*ok, QEvent::MouseButtonPress, Qt::LeftButton);
    send_mouse_event(*ok, QEvent::MouseButtonRelease, Qt::NoButton);
    EXPECT(buttons->isVisible());
    send_key_event(*ok, QEvent::KeyPress, Qt::Key_Return);
    EXPECT(buttons->isVisible());
}

TEST_CASE(extension_popup_dialog_during_load)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return window.isActiveWindow(); }));
    auto* button = button_of_extension(window, "dialog-popup@extensions.tests.ladybird.org"sv);
    VERIFY(button);
    auto popover = open_popup_from_button(window, *button);
    QPointer view = popover->findChild<WebContentView*>();
    VERIFY(view);
    QPointer buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(buttons);
    VERIFY(QTest::qWaitFor([&] { return buttons && buttons->button(QDialogButtonBox::Ok); }));
    EXPECT(popover && popover->isVisible() && buttons->isVisible());
    auto click_ok = [&] {
        auto* ok = buttons->button(QDialogButtonBox::Ok);
        send_mouse_event(*ok, QEvent::MouseButtonPress, Qt::LeftButton);
        send_mouse_event(*ok, QEvent::MouseButtonRelease, Qt::NoButton);
    };
    click_ok();
    EXPECT(buttons && buttons->isVisible());
    EXPECT(QTest::qWaitFor([&] {
        if (buttons && buttons->isVisible())
            click_ok();
        return view && view->title() == "Accepted"_utf16 && !view->is_loading() && view->size() == QSize(100, 40);
    }));
}

template<typename Request>
static void expect_canceled_popup_request(NonnullOwnPtr<Request> request, auto is_canceled)
{
    auto pair = TRY_OR_FAIL(IPC::Transport::create_paired());
    auto receiver = TRY_OR_FAIL(pair.remote_handle.create_transport());
    request->set_request_id(1);
    request->set_reply_poster(IPC::ThreadSafeMessagePoster::create(*pair.local));
    HubClientStub& ui = HubConnection::the();
    EXPECT(!MUST(ui.handle(AK::move(request))));
    pair.local->flush();
    receiver->wait_until_incoming_is_current();
    size_t replies = 0;
    receiver->read_as_many_messages_as_possible_without_blocking([&](auto&& message) {
        using Response = typename Request::ResponseType;
        auto reply = MUST(HubClientEndpoint::decode_message(message.bytes.bytes(), message.attachments));
        VERIFY(reply->message_id() == Response::static_message_id());
        EXPECT(is_canceled(static_cast<Response&>(*reply)));
        ++replies;
    });
    EXPECT_EQ(replies, 1u);
}

TEST_CASE(extension_popup_dialog_in_an_inactive_window_is_canceled)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto* button = button_of_slow_popup(window);
    VERIFY(button);
    auto& other = Application::the().new_window({ URL::about_blank() });
    other.activateWindow();
    VERIFY(QTest::qWaitFor([&] { return other.isActiveWindow(); }));
    auto popover = open_popup_from_button(window, *button);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view && !window.isActiveWindow());
    VERIFY(QTest::qWaitFor([&] { return popover && view->size() == QSize(400, 300); }));
    expect_canceled_popup_request(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), view->url().origin(), "Continue?"_utf16), [](auto& reply) { return !reply.accepted(); });
    EXPECT(!popover->is_open() && !popover->isVisible());
}

TEST_CASE(extension_popup_dialog_requests_after_dismissal_are_canceled)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);
    auto id = popover->view_id();
    popover->dismiss();
    VERIFY(popover && !popover->is_open());

    Optional<bool> answer;
    auto url = URL::Parser::basic_parse("web+test:example"sv).release_value();
    view->on_request_external_url_confirmation(url, view->url().origin(), "Test App"_string, [&](bool accepted) { answer = accepted; });
    EXPECT(answer.has_value() && !*answer);
    EXPECT(popover->windowType() == Qt::Popup);
    expect_canceled_popup_request(make<Messages::HubClient::ViewRequestFilePicker>(id, Web::HTML::FileFilter {}, Web::HTML::AllowMultipleFiles::No), [](auto& reply) { return reply.selected_files().is_empty(); });
    expect_canceled_popup_request(make<Messages::HubClient::ViewRequestDatePicker>(id, "date"_utf16, Utf16String {}, Utf16String {}, Utf16String {}), [](auto& reply) { return !reply.picked_value().has_value(); });
    expect_canceled_popup_request(make<Messages::HubClient::ViewRequestConfirm>(id, view->url().origin(), "Continue?"_utf16), [](auto& reply) { return !reply.accepted(); });
    view->on_request_color_picker(1, Color::Black);
    EXPECT(!view->findChild<QDialog*>());
    EXPECT(view->findChild<QWidget*>("LadybirdJavaScriptDialogOverlay")->isHidden());
    EXPECT(popover->windowType() == Qt::Popup);
}

TEST_CASE(extension_popup_stays_open_for_external_url_confirmation)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view && view->on_request_external_url_confirmation);
    Optional<bool> answer;
    auto url = URL::Parser::basic_parse("web+test:example"sv).release_value();
    view->on_request_external_url_confirmation(url, view->url().origin(), "Test App"_string, [&](bool accepted) { answer = accepted; });
    QPointer dialog = view->findChild<QMessageBox*>();
    VERIFY(dialog && QTest::qWaitForWindowExposed(dialog));
    VERIFY(popover && popover->isVisible() && button->isChecked() && dialog);
    EXPECT(dialog->text().contains("Slow popup"));
    EXPECT(popover->windowType() == Qt::Tool);
    for (auto* choice : dialog->buttons()) {
        if (dialog->buttonRole(choice) == QMessageBox::AcceptRole) {
            choice->click();
            break;
        }
    }
    EXPECT(answer.value_or(false));
    EXPECT(popover && QApplication::activePopupWidget() == popover);
}

TEST_CASE(destroying_an_extension_popup_finishes_each_open_request_once)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    HubClientStub& ui = HubConnection::the();
    for (bool file_picker : { false, true }) {
        auto [popover, button] = open_extension_popup(window);
        auto* view = popover->findChild<WebContentView*>();
        VERIFY(view);
        auto pair = TRY_OR_FAIL(IPC::Transport::create_paired());
        auto receiver = TRY_OR_FAIL(pair.remote_handle.create_transport());
        auto send = [&](NonnullOwnPtr<IPC::Message> request) {
            request->set_request_id(1);
            request->set_reply_poster(IPC::ThreadSafeMessagePoster::create(*pair.local));
            EXPECT(!MUST(ui.handle(AK::move(request))));
        };
        if (file_picker) {
            send(make<Messages::HubClient::ViewRequestFilePicker>(popover->view_id(), Web::HTML::FileFilter {}, Web::HTML::AllowMultipleFiles::No));
            auto* picker = view->findChild<QFileDialog*>();
            VERIFY(picker && QTest::qWaitForWindowExposed(picker));
        } else {
            send(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), view->url().origin(), "Continue?"_utf16));
            auto* buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
            VERIFY(buttons && buttons->isVisible());
        }
        VERIFY(popover);
        popover->dismiss();
        VERIFY(QTest::qWaitFor([&] { return !popover; }));
        EXPECT(!button->isChecked());

        pair.local->flush();
        receiver->wait_until_incoming_is_current();
        size_t replies = 0;
        receiver->read_as_many_messages_as_possible_without_blocking([&](auto&& message) {
            auto header = IPC::MessageHeader::read(message.bytes.bytes());
            EXPECT(header.has_value() && header->request_id == 1);
            ++replies;
        });
        EXPECT_EQ(replies, 1u);
    }
}

TEST_CASE(extension_popup_stays_open_when_the_page_that_asked_is_gone)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    auto* view = popover->findChild<WebContentView*>();
    VERIFY(view);
    popover->set_page_size({ 100, 40 });
    HubClientStub& ui = HubConnection::the();

    auto expect_withdrawn_picker = [&](NonnullOwnPtr<IPC::Message> request, Function<void()> const& withdraw) {
        EXPECT(!MUST(ui.handle(AK::move(request))));
        QPointer picker = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        VERIFY(picker && QTest::qWaitForWindowExposed(picker));
        VERIFY(popover && popover->isVisible() && button->isChecked());
        EXPECT(popover->windowType() == Qt::Tool);
        withdraw();
        EXPECT(QTest::qWaitFor([&] { return !picker || !picker->isVisible(); }));
        VERIFY(popover && popover->is_open());
        EXPECT(QApplication::activePopupWidget() == popover && button->isChecked());
        EXPECT(view->size() == QSize(100, 40));
    };
    expect_withdrawn_picker(make<Messages::HubClient::ViewRequestFilePicker>(popover->view_id(), Web::HTML::FileFilter {}, Web::HTML::AllowMultipleFiles::No), view->on_withdraw_file_picker);
    expect_withdrawn_picker(make<Messages::HubClient::ViewRequestDatePicker>(popover->view_id(), "date"_utf16, ""_utf16, ""_utf16, ""_utf16), view->on_withdraw_date_picker);

    EXPECT(!MUST(ui.handle(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), view->url().origin(), "Continue?"_utf16))));
    auto* buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(buttons && buttons->isVisible());
    EXPECT(view->height() > 40);
    view->on_withdraw_dialog();
    EXPECT(!buttons->isVisible());
    EXPECT(popover && popover->is_open() && view->size() == QSize(100, 40));
}

TEST_CASE(extension_popup_stays_dismissed_when_a_picker_finishes)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    QPointer view = popover->findChild<WebContentView*>();
    VERIFY(view && view->on_request_date_picker);
    QTest::qWait(500);
    VERIFY(view);
    send_key_event(*view, QEvent::KeyPress, Qt::Key_D, Qt::NoModifier, "d");
    VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
    QPointer picker = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    VERIFY(picker && QTest::qWaitForWindowExposed(picker));
    VERIFY(popover && view);
    auto size = view->size();
    popover->set_page_size({ 280, 120 });
    popover->dismiss();
    EXPECT(!popover->is_open());
    VERIFY(picker);
    picker->reject();
    EXPECT(popover && popover->windowType() == Qt::Tool);
    EXPECT(view && view->size() == size);
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
    EXPECT(!button->isChecked());
}

TEST_CASE(extension_popup_receives_the_file_after_an_unhandled_picker_request)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto [popover, button] = open_extension_popup(window);
    QPointer view = popover->findChild<WebContentView*>();
    VERIFY(view);
    auto click_input = [&] {
        send_mouse_event(*view, QEvent::MouseButtonPress, Qt::LeftButton);
        send_mouse_event(*view, QEvent::MouseButtonRelease, Qt::NoButton);
    };

    auto show_picker = AK::move(view->on_request_file_picker);
    // The popup ignores input for the first 400ms after it's shown.
    QTest::qWait(500);
    VERIFY(view);
    click_input();
    VERIFY(QTest::qWaitFor([&] { return view && view->title() == "Canceled 1"_utf16; }));

    view->on_request_file_picker = AK::move(show_picker);
    auto open_picker = [&] {
        click_input();
        VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
        auto* picker = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        // The offscreen plugin queues focus before exposure. Closing the picker before focus arrives closes the popup.
        VERIFY(picker && QTest::qWaitForWindowExposed(picker));
        VERIFY(popover && popover->isVisible() && button->isChecked());
        return picker;
    };
    auto* picker = open_picker();
    auto picker_parent_geometry = popover->geometry();
    popover->set_page_size({ 280, 120 });
    popover->set_page_size({ 260, 110 });
    EXPECT(popover->geometry() == picker_parent_geometry);
    picker->reject();
    VERIFY(view && popover);
    EXPECT_EQ(view->size(), QSize(260, 110));
    auto resized_geometry = popover->geometry();
    popover->set_page_size({ 260, 110 });
    EXPECT(popover->geometry() == resized_geometry);
    VERIFY(QTest::qWaitFor([&] { return view && view->title() == "Canceled 2"_utf16; }));

    auto popup_geometry = popover->geometry();
    picker = open_picker();
    popover->move(popover->pos() - QPoint(50, 0));
    VERIFY(popover->geometry() != popup_geometry);
    // QFileDialog::selectFile() leaves the file name alone while its field has focus.
    picker->setFocus();
    picker->selectFile(QFileInfo(__FILE__).dir().absoluteFilePath("Extensions/slow-popup/manifest.json"));
    VERIFY(!picker->selectedFiles().isEmpty());
    static_cast<QDialog&>(*picker).accept();
    EXPECT(popover && popover->geometry() == popup_geometry);
    VERIFY(view);
    QPointer buttons = view->findChild<QDialogButtonBox*>("LadybirdJavaScriptDialogButtons");
    VERIFY(QTest::qWaitFor([&] { return buttons && buttons->isVisible(); }));
    auto* title = view->findChild<QLabel*>("LadybirdJavaScriptDialogTitle");
    EXPECT(title && title->text() == "Slow popup says");
    buttons->button(QDialogButtonBox::Ok)->click();
    EXPECT(QTest::qWaitFor([&] { return view && view->title() == "manifest.json"_utf16; }));
    VERIFY(popover && popover->isVisible() && button->isChecked());
    EXPECT_EQ(QApplication::activePopupWidget(), popover.data());
    send_key_event(*view, QEvent::KeyPress, Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
}

TEST_CASE(escape_closes_find_in_page_after_clicking_the_page)
{
    Test::PageServer server([](StringView path) {
        if (path == "/slow"sv)
            return Test::PageResponse { .hold = true };
        return Test::PageResponse { .body = R"~~~(
            <title>Ready</title>
            one one
            <img src="/slow">
            <script>
                addEventListener("keydown", event => {
                    if (event.key === "Escape" && document.title === "Ready") {
                        event.preventDefault();
                        document.title = "Canceled";
                    }
                });
            </script>
        )~~~"sv };
    });
    auto& window = Application::the().new_window({ server.url("127.0.0.1"sv, "/"sv) });
    auto& view = window.view();
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Ready"_utf16 && !server.held_requests_were_cancelled(); }));
    view.setFocus();
    VERIFY(view.hasFocus());

    send_key_event(view, QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier, "f");
    VERIFY(QTest::qWaitFor([&] { return window.findChild<FindInPageWidget*>(); }));
    auto* bar = window.findChild<FindInPageWidget*>();
    auto* field = bar->findChild<QLineEdit*>();
    VERIFY(field && field->hasFocus());
    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(!bar->isVisible());
    EXPECT(view.hasFocus());

    send_key_event(view, QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier, "f");
    VERIFY(QTest::qWaitFor([&] { return field->hasFocus(); }));
    auto* result = bar->findChild<QLabel*>("LadybirdFindInPageResult");
    VERIFY(result);
    send_key_event(*field, QEvent::KeyPress, Qt::Key_O, Qt::NoModifier, "o");
    VERIFY(QTest::qWaitFor([&] { return result->text() == "1 of 2"; }));
    press_key_in_focused_widget(Qt::Key_Return);
    VERIFY(QTest::qWaitFor([&] { return result->text() == "2 of 2"; }));
    EXPECT(field->hasFocus());

    send_mouse_event(view, QEvent::MouseButtonPress, Qt::LeftButton);
    send_mouse_event(view, QEvent::MouseButtonRelease, Qt::NoButton);
    VERIFY(view.hasFocus());
    VERIFY(view.is_loading());
    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return view.title() == "Canceled"_utf16; }));
    EXPECT(bar->isVisible());

    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return !bar->isVisible(); }));
    EXPECT(view.hasFocus());
    EXPECT(view.is_loading());
    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return !view.is_loading(); }));
}

TEST_CASE(escape_does_not_close_a_find_bar_opened_after_keydown)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& view = window.view();
    load_html(view, R"~~~(
        <title>Ready</title>
        <script>
            let escapes = 0;
            addEventListener("keydown", event => {
                if (event.key === "Escape") {
                    const end = performance.now() + 100;
                    while (performance.now() < end);
                    ++escapes;
                }
            });
            addEventListener("keyup", event => {
                if (event.key === "Escape")
                    document.title = String(escapes);
            });
        </script>
    )~~~"sv);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Ready"_utf16 && !view.is_loading(); }));
    view.setFocus();
    VERIFY(view.hasFocus());

    auto open_find_bar_and_click_page = [&] {
        window.show_find_in_page();
        auto* bar = window.findChild<FindInPageWidget*>();
        VERIFY(bar && bar->isVisible());
        send_mouse_event(view, QEvent::MouseButtonPress, Qt::LeftButton);
        send_mouse_event(view, QEvent::MouseButtonRelease, Qt::NoButton);
        VERIFY(view.hasFocus());
        return bar;
    };

    auto* bar = open_find_bar_and_click_page();
    press_key_in_focused_widget(Qt::Key_Escape);
    bar->close_bar();
    open_find_bar_and_click_page();
    send_key_event(view, QEvent::KeyRelease, Qt::Key_Escape);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "1"_utf16; }));
    EXPECT(bar->isVisible());

    bar->close_bar();
    press_key_in_focused_widget(Qt::Key_Escape);
    open_find_bar_and_click_page();
    send_key_event(view, QEvent::KeyRelease, Qt::Key_Escape);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "2"_utf16; }));
    EXPECT(bar->isVisible());
}

TEST_CASE(page_does_not_get_the_rest_of_a_key_press_that_closed_a_dialog)
{
    auto& store = Application::bookmark_store();
    auto folder = store.add_folder("Folder"_string);
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& view = window.view();
    load_html(view, R"~~~(
        <title>Ready</title>
        <script>
            let events = [];
            for (const type of ["keydown", "keyup"]) {
                addEventListener(type, event => {
                    event.preventDefault();
                    events.push(`${type} ${event.key}`);
                    if (type === "keyup" && event.key === "a")
                        document.title = events.splice(0).join(", ");
                });
            }
        </script>
    )~~~"sv);
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Ready"_utf16 && !view.is_loading(); }));
    window.activateWindow();
    view.setFocus();
    VERIFY(QTest::qWaitFor([&] { return view.hasFocus(); }));

    auto press_and_release_a_in_page = [&] {
        send_key_event(view, QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, "a");
        send_key_event(view, QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, "a");
    };

    QWidget menu_parent;
    auto& menu = Application::bookmarks().create_context_menu(menu_parent, window.view(), Bookmarks::ContextMenuType::Folder, folder, folder);
    for (auto* action : menu.actions()) {
        if (action->text().startsWith("Edit Folder"))
            action->trigger();
    }
    VERIFY(QTest::qWaitFor([] { return QApplication::activeModalWidget(); }));
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* title = dialog->findChild<QLineEdit*>("LadybirdBookmarkDialogTitle");
    VERIFY(QTest::qWaitFor([&] { return QApplication::focusWidget() == title; }));

    // Return closes the dialog as it is pressed, so the page has the focus as it repeats and once it is released.
    send_key_event(*title, QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
    VERIFY(QTest::qWaitFor([&] { return !dialog; }));
    window.activateWindow();
    view.setFocus();
    VERIFY(QTest::qWaitFor([&] { return view.hasFocus(); }));
    QKeyEvent repeated_press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r", true);
    send_input_from_user(view, repeated_press);
    send_key_event(view, QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, "\r");
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keydown a, keyup a"_utf16; }));

    // The next press is the page's own.
    send_key_event(view, QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
    send_key_event(view, QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, "\r");
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keydown Enter, keyup Enter, keydown a, keyup a"_utf16; }));

    // An input method can take a press for itself and leave the release to the page.
    send_key_event(view, QEvent::KeyRelease, Qt::Key_B, Qt::NoModifier, "b");
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keyup b, keydown a, keyup a"_utf16; }));

    // Tab moves the focus into the page, and goes on through it while it is held.
    send_key_event(window, QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, "\t");
    view.setFocus();
    QKeyEvent repeated_tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, "\t", true);
    send_input_from_user(view, repeated_tab);
    send_key_event(view, QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, "\t");
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keydown Tab, keyup Tab, keydown a, keyup a"_utf16; }));

    // A key can type something else once it is released than when it was pressed, if Shift changed in between.
    auto send_digit_key = [](QWidget& widget, QEvent::Type type, bool with_shift) {
        static constexpr u32 scan_code = 10;
        static constexpr u32 virtual_key = 18;
        QKeyEvent event(type, with_shift ? Qt::Key_Exclam : Qt::Key_1, with_shift ? Qt::ShiftModifier : Qt::NoModifier, scan_code, virtual_key, 0, with_shift ? "!" : "1");
        send_input_from_user(widget, event);
    };
    send_digit_key(window, QEvent::KeyPress, true);
    send_digit_key(view, QEvent::KeyRelease, false);
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keydown a, keyup a"_utf16; }));

    send_digit_key(window, QEvent::KeyPress, true);
    send_digit_key(window, QEvent::KeyRelease, false);
    send_digit_key(view, QEvent::KeyPress, false);
    send_digit_key(view, QEvent::KeyRelease, true);
    press_and_release_a_in_page();
    EXPECT(QTest::qWaitFor([&] { return view.title() == "keydown 1, keyup !, keydown a, keyup a"_utf16; }));

    store.remove_item(folder);
}

TEST_CASE(unhandled_external_address_without_search_keeps_the_current_page)
{
    auto& application = Application::the();
    application.external_url_handler_resolver_for_testing = [](URL::URL const&, auto callback) { callback(nullptr); };
    ScopeGuard restore_resolver = [&] { application.external_url_handler_resolver_for_testing = nullptr; };
    auto url = URL::Parser::basic_parse("data:text/html,<title>Ready</title>"sv).release_value();
    auto& window = application.new_window({ url });
    VERIFY(QTest::qWaitFor([&] { return window.view().title() == "Ready"_utf16 && !window.view().is_loading(); }));
    auto& tab = *window.current_tab();
    auto input = "ladybird-test-unhandled:<b>value</b>"_string;
    tab.location_edit().on_navigation(input, WebView::resolve_omnibox_destination(input, WebView::OmniboxDestinationKind::URL, {}, WebView::AppendTLD::No));

    auto notification = [&] { return tab.findChild<QWidget*>("LadybirdNotificationBar"); };
    VERIFY(QTest::qWaitFor([&] { return notification() && notification()->isVisible(); }));
    EXPECT_EQ(window.view().url(), url);
    auto* label = notification()->findChild<QLabel*>();
    VERIFY(label);
    EXPECT_EQ(label->textFormat(), Qt::PlainText);
    EXPECT(label->text().contains("ladybird-test-unhandled:<b>value</b>"));
    auto* button = notification()->findChild<QPushButton*>();
    VERIFY(button);
    button->click();
    EXPECT(QTest::qWaitFor([&] { return window.view().url().serialize() == "about:settings#search"sv; }));
    EXPECT(!notification() || !notification()->isVisible());
    window.close();
}

TEST_CASE(going_back_within_a_document_dismisses_the_address_bar_error)
{
    auto& application = Application::the();
    application.external_url_handler_resolver_for_testing = [](URL::URL const&, auto callback) { callback(nullptr); };
    ScopeGuard restore_resolver = [&] { application.external_url_handler_resolver_for_testing = nullptr; };

    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<title>Ready</title>"sv }; } };
    auto url = server.url("127.0.0.1"sv, "/"sv);
    auto& window = application.new_window({ url });
    auto& view = window.view();
    auto& tab = *window.current_tab();
    VERIFY(QTest::qWaitFor([&] { return view.title() == "Ready"_utf16 && !view.is_loading(); }));

    auto url_with_fragment = url;
    url_with_fragment.set_fragment("fragment"sv);
    tab.navigate(url_with_fragment);
    VERIFY(QTest::qWaitFor([&] { return view.url() == url_with_fragment && !view.is_loading() && view.navigate_back_action().isEnabled(); }));

    tab.location_edit().on_navigation("ladybird-test-unhandled:value"_string, WebView::OmniboxExternalURL { *URL::Parser::basic_parse("ladybird-test-unhandled:value"sv), {} });
    auto shows_error = [&] {
        auto* notification = tab.findChild<QWidget*>("LadybirdNotificationBar");
        return notification && notification->isVisible();
    };
    VERIFY(QTest::qWaitFor(shows_error));

    // The document stays, so nothing is loaded.
    view.navigate_back_action().trigger();
    VERIFY(QTest::qWaitFor([&] { return view.url() == url; }));
    EXPECT(QTest::qWaitFor([&] { return !shows_error(); }));
    window.close();
}

TEST_CASE(navigating_cancels_an_external_address_whose_application_is_looked_up)
{
    auto& application = Application::the();
    Vector<WebView::ExternalURLHandlerCallback> lookups;
    application.external_url_handler_resolver_for_testing = [&](URL::URL const&, auto callback) { lookups.append(move(callback)); };
    ScopeGuard restore_resolver = [&] { application.external_url_handler_resolver_for_testing = nullptr; };

    ByteString page;
    Test::PageServer server { [&](StringView path) {
        page = ByteString::formatted("<title>{}</title><script>onclick = () => location.href = '/second'</script>", path);
        return Test::PageResponse { .body = page };
    } };
    auto& window = application.new_window({ server.url("127.0.0.1"sv, "/first"sv) });
    auto& view = window.view();
    auto& tab = *window.current_tab();
    auto wait_for = [&](StringView path) {
        VERIFY(QTest::qWaitFor([&] { return view.url().serialize_path() == path && view.title() == Utf16String::from_utf8(path) && !view.is_loading(); }));
    };
    wait_for("/first"sv);
    auto go_to_second = [&] {
        tab.navigate(server.url("127.0.0.1"sv, "/second"sv));
        wait_for("/second"sv);
    };

    auto submit_address = [&] {
        tab.location_edit().on_navigation("example:address"_string, WebView::OmniboxExternalURL { *URL::Parser::basic_parse("example:address"sv), {} });
        VERIFY(lookups.size() == 1);
    };
    // Without an application or a search to fall back to, a request that is still wanted shows an error.
    auto shows_error_after_lookup = [&] {
        lookups.take_first()(nullptr);
        auto* notification = tab.findChild<QWidget*>("LadybirdNotificationBar");
        return notification && notification->isVisible();
    };

    go_to_second();
    submit_address();
    view.navigate_back_action().trigger();
    EXPECT(!shows_error_after_lookup());
    wait_for("/first"sv);

    submit_address();
    view.navigate_forward_action().trigger();
    EXPECT(!shows_error_after_lookup());
    wait_for("/second"sv);

    submit_address();
    application.reload_action()->trigger();
    EXPECT(!shows_error_after_lookup());
    wait_for("/second"sv);

    auto click = [&](Web::UIEvents::MouseButton button) {
        for (auto type : { Web::MouseEvent::Type::MouseDown, Web::MouseEvent::Type::MouseUp })
            view.enqueue_input_event(Web::MouseEvent { .type = type, .position = { 10, 10 }, .screen_position = {}, .button = button, .buttons = type == Web::MouseEvent::Type::MouseDown ? button : Web::UIEvents::MouseButton::None, .click_count = 1 });
    };
    submit_address();
    click(Web::UIEvents::MouseButton::Backward);
    wait_for("/first"sv);
    EXPECT(!shows_error_after_lookup());

    submit_address();
    click(Web::UIEvents::MouseButton::Primary);
    wait_for("/second"sv);
    EXPECT(shows_error_after_lookup());

    // The address is newer than the button press that the page has yet to answer.
    click(Web::UIEvents::MouseButton::Backward);
    submit_address();
    wait_for("/first"sv);
    EXPECT(shows_error_after_lookup());
    window.close();
}

TEST_CASE(alt_mnemonics_in_open_menus)
{
#if defined(AK_OS_MACOS)
    qt_set_sequence_auto_mnemonic(true);
#endif
    auto const previous_style = QApplication::style()->name();
    ChromeStyle::install_application_style();
    QPointer window = &Application::the().new_window({ URL::about_blank() });
    load_html(window->view(), "<title>Ready</title>"sv);
    VERIFY(QTest::qWaitFor([&] { return window->view().title() == "Ready"_utf16 && !window->view().is_loading(); }));
    auto* menu = window->ladybird_button().menu();
    VERIFY(menu);
    auto* bookmarks = Application::the().bookmarks_menu();

    for (auto modifier : { Qt::NoModifier, Qt::AltModifier }) {
        QTimer::singleShot(0, menu, [menu, bookmarks, modifier] {
            VERIFY(QApplication::activePopupWidget() == menu);
            if (modifier == Qt::AltModifier) {
                send_key_event(*menu, QEvent::KeyPress, Qt::Key_Alt);
                EXPECT_EQ(QApplication::activePopupWidget(), menu);
            }
            send_key_event(*menu, QEvent::KeyPress, Qt::Key_B, modifier, "b");
            EXPECT_EQ(QApplication::activePopupWidget(), bookmarks);
            if (modifier == Qt::NoModifier) {
                send_key_event(*bookmarks, QEvent::KeyPress, Qt::Key_Alt);
                EXPECT_EQ(QApplication::activePopupWidget(), bookmarks);
                send_key_event(*bookmarks, QEvent::KeyRelease, Qt::Key_Alt, Qt::AltModifier);

                auto* new_tab = Application::the().new_tab_action();
                auto global_position = menu->mapToGlobal(menu->actionGeometry(new_tab).center());
                QMouseEvent move(QEvent::MouseMove, bookmarks->mapFromGlobal(global_position), global_position, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                send_input_from_user(*bookmarks, move);
                EXPECT_EQ(menu->activeAction(), new_tab);
                EXPECT_EQ(QApplication::activePopupWidget(), bookmarks);
                send_key_event(*bookmarks, QEvent::KeyPress, Qt::Key_Alt);
                EXPECT_EQ(QApplication::activePopupWidget(), bookmarks);
            }
            bookmarks->close();
            menu->close();
        });
        send_mouse_event(window->ladybird_button(), QEvent::MouseButtonPress, Qt::LeftButton);
    }

    auto* bar = window->menuBar();
#if defined(AK_OS_MACOS)
    bar->show();
#endif
    window->activateWindow();
    VERIFY(QTest::qWaitFor([&] { return window->isActiveWindow(); }));
    send_key_event(*window, QEvent::ShortcutOverride, Qt::Key_Alt);
    send_key_event(*window, QEvent::KeyPress, Qt::Key_Alt);
    send_key_event(*window, QEvent::KeyRelease, Qt::Key_Alt, Qt::AltModifier);
    EXPECT(bar->hasFocus());

    auto expect_alt_to_close = [](QMenu& popup) {
        VERIFY(QApplication::activePopupWidget() == &popup);
        send_key_event(popup, QEvent::KeyPress, Qt::Key_Alt);
        EXPECT(!popup.isVisible());
        popup.close();
    };

    auto* file = bar->actions().first()->menu();
    send_key_event(*bar, QEvent::KeyPress, Qt::Key_Down);
    expect_alt_to_close(*file);

    bar->setActiveAction(bookmarks->menuAction());
    expect_alt_to_close(*bookmarks);

    QMenu context_menu;
    context_menu.addAction("Copy");
    context_menu.popup(window->pos());
    expect_alt_to_close(context_menu);

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
    VERIFY(QApplication::setStyle(previous_style));
#if defined(AK_OS_MACOS)
    qt_set_sequence_auto_mnemonic(false);
#endif
}

TEST_CASE(location_bar_drag_after_double_click_selects_whole_words)
{
    auto& window = Application::the().new_window({ URL::Parser::basic_parse("data:text/html,<title>Ready</title>"sv).release_value() });
    window.resize(1200, 720);
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window && window.view().title() == "Ready"_utf16 && !window.view().is_loading(); }));
    auto& field = window.current_tab()->location_edit();
    window.view().setFocus();
    field.set_url(URL::Parser::basic_parse("https://github.com/LadybirdBrowser/ladybird/issues/19210"sv).release_value());
    send_mouse_event(field, QEvent::MouseButtonPress, Qt::LeftButton);
    send_mouse_event(field, QEvent::MouseButtonRelease, Qt::NoButton);
    EXPECT(field.selectedText() == "https://github.com/LadybirdBrowser/ladybird/issues/19210");

    auto mouse = [&](QEvent::Type type, QString const& word, int offset) {
        auto index = field.text().indexOf(word);
        VERIFY(index >= 0);
        QPoint position { 0, field.rect().center().y() };
        while (position.x() < field.width() && field.cursorPositionAt(position) != index + offset)
            position.rx()++;
        VERIFY(position.x() < field.width());
        auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, position, field.mapToGlobal(position), button, buttons, Qt::NoModifier);
        send_input_from_user(field, event);
    };

    mouse(QEvent::MouseButtonDblClick, "ladybird", 4);
    EXPECT(field.selectedText() == "ladybird");
    mouse(QEvent::MouseMove, "/issues", 0);
    EXPECT(field.selectedText() == "ladybird/");
    mouse(QEvent::MouseMove, "issues", 2);
    EXPECT(field.selectedText() == "ladybird/issues");
    mouse(QEvent::MouseMove, "19210", 2);
    EXPECT(field.selectedText() == "ladybird/issues/19210");
    mouse(QEvent::MouseMove, "issues", 4);
    EXPECT(field.selectedText() == "ladybird/issues");
    mouse(QEvent::MouseMove, "github", 3);
    EXPECT(field.selectedText() == "github.com/LadybirdBrowser/ladybird");
    EXPECT_EQ(field.cursorPosition(), field.selectionStart());
    mouse(QEvent::MouseMove, "://", 1);
    EXPECT(field.selectedText() == "://github.com/LadybirdBrowser/ladybird");
    mouse(QEvent::MouseMove, "ladybird", 2);
    EXPECT(field.selectedText() == "ladybird");
    mouse(QEvent::MouseButtonRelease, "ladybird", 2);
    EXPECT(field.selectedText() == "ladybird");

    mouse(QEvent::MouseButtonPress, "github", 2);
    mouse(QEvent::MouseMove, "github", 5);
    mouse(QEvent::MouseButtonRelease, "github", 5);
    EXPECT(field.selectedText() == "thu");

    field.setText("one two three");
    mouse(QEvent::MouseButtonDblClick, "two", 1);
    mouse(QEvent::MouseButtonRelease, "two", 1);
    EXPECT(field.selectedText() == "two");
    mouse(QEvent::MouseButtonDblClick, "one", 1);
    mouse(QEvent::MouseMove, "two", 1);
    EXPECT(field.selectedText() == "one two");

    mouse(QEvent::MouseButtonPress, "three", 1);
    mouse(QEvent::MouseMove, "three", 4);
    mouse(QEvent::MouseButtonRelease, "three", 4);
    EXPECT(field.selectedText() == "hre");
}

TEST_CASE(extension_popup_that_is_not_shown_yet_closes_once_the_user_goes_on)
{
    auto& window = Application::the().new_window({ URL::about_blank(), URL::about_blank() });
    auto* button = button_of_slow_popup(window);
    VERIFY(button);

    auto open_popup = [&] {
        button->click();
        VERIFY(QTest::qWaitFor([&] { return extension_popover(window) != nullptr; }));
        QPointer popover = extension_popover(window);
        EXPECT(!popover->isVisible());
        EXPECT(button->isChecked());
        return popover;
    };

    auto popover = open_popup();
    button->click();
    EXPECT(!button->isChecked());
    // The Hub may tell that the popup is ready just as the user dismisses it.
    VERIFY(popover);
    popover->on_ready_to_show();
    EXPECT(!popover->isVisible());
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    // A press on the button does not close the popup before the click does, which would open it again.
    popover = open_popup();
    send_mouse_event(*button, QEvent::MouseButtonPress, Qt::LeftButton);
    VERIFY(popover);
    EXPECT(popover->is_open());
    send_mouse_event(*button, QEvent::MouseButtonRelease, Qt::NoButton);
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
    EXPECT(!extension_popover(window));

    popover = open_popup();
    window.activate_tab(window.current_tab() == window.tab_at(0) ? 1 : 0);
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    // The popup would take the keyboard from the page that the user clicks or types in.
    auto& page = window.current_tab()->view();
    popover = open_popup();
    send_mouse_event(page, QEvent::MouseButtonPress, Qt::LeftButton);
    send_mouse_event(page, QEvent::MouseButtonRelease, Qt::NoButton);
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    popover = open_popup();
    send_key_event(page, QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, "a");
    VERIFY(popover);
    expect_canceled_popup_request(make<Messages::HubClient::ViewRequestConfirm>(popover->view_id(), page.url().origin(), "Continue?"_utf16), [](auto& reply) { return !reply.accepted(); });
    EXPECT(!popover->isVisible());
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    // So does a shortcut that moves the focus, but not a modifier on its own.
    popover = open_popup();
    send_key_event(page, QEvent::ShortcutOverride, Qt::Key_F6);
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    popover = open_popup();
    send_key_event(page, QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    VERIFY(popover);
    EXPECT(popover->is_open());
    // Nor does a key that the browser passes on again, as it does those that the page does not handle.
    QKeyEvent passed_on(QEvent::KeyPress, Qt::Key_B, Qt::NoModifier, "b");
    QApplication::sendEvent(page.parentWidget(), &passed_on);
    EXPECT(popover->is_open());
    button->click();
    EXPECT(QTest::qWaitFor([&] { return !popover; }));

    // The user may go on in another window, and come back to this one before the popup is ready.
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    window.bring_to_front();
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == &window; }));
    popover = open_popup();
    send_mouse_event(other_window.current_tab()->view(), QEvent::MouseButtonPress, Qt::LeftButton);
    send_mouse_event(other_window.current_tab()->view(), QEvent::MouseButtonRelease, Qt::NoButton);
    EXPECT(!button->isChecked());
    EXPECT(QTest::qWaitFor([&] { return !popover; }));
}

TEST_CASE(v6_v22_extension_sidebar_and_the_tabs_it_opens_are_in_the_default_session_over_a_container_tab)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.resize(1100, 720);
    auto container = first_container(window);
    auto& tab = window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    HubConnection::the().async_ui_did_start();
    VERIFY(QTest::qWaitFor([&] {
        return !tab.view().is_loading() && any_of(extension_actions(), [](auto const& action) { return action.extension_id == popup_extension_id && action.is_sidebar; });
    }));

    HubConnection::the().async_extension_action_clicked(tab.view().view_id(), MUST(String::from_utf8(popup_extension_id)), true);
    auto panel = [&] { return window.tab_widget().extension_side_panel(); };
    VERIFY(QTest::qWaitFor([&] { return panel() && panel()->view().title() == u"Sidebar"sv; }));
    auto& sidebar = panel()->view();
    EXPECT(HubConnection::the().view_session_key(sidebar.view_id()) == Optional<WebView::SessionKey> { WebView::DefaultSession {} });
    EXPECT(sidebar.session_key() == WebView::SessionKey { WebView::DefaultSession {} });

    auto tab_count = window.tab_count();
    EXPECT(QTest::qWaitFor([&] {
        send_mouse_event(sidebar, QEvent::MouseButtonPress, Qt::LeftButton);
        send_mouse_event(sidebar, QEvent::MouseButtonRelease, Qt::NoButton);
        return QTest::qWaitFor([&] { return window.tab_count() > tab_count; }, 500);
    }));
    VERIFY(window.current_tab() != &tab);
    EXPECT(session_in_hub(*window.current_tab()) == Optional<WebView::SessionKey> { WebView::DefaultSession {} });
    EXPECT(window.current_tab()->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(session_in_hub(tab) == Optional<WebView::SessionKey> { container });
    window.close_extension_side_panel(*panel());
}

static QPointer<ExtensionWindow> open_extension_window()
{
    return as_if<ExtensionWindow>(open_popup_window(request_for_popup_window("moz-extension://4b1d5a0e-5a3c-4a52-8e4c-1d1f0f3f8a11/page.html"sv)));
}

// Qt can move a window while it's being made: On macOS, making its view creates its native window, and when that
// lands on another screen, the move arrives before the window has its view.
TEST_CASE(an_extension_window_moved_before_it_has_its_view_opens)
{
    class MoveWhileMakingWindow final : public QObject {
    public:
        bool eventFilter(QObject* object, QEvent* event) override
        {
            auto* window = as_if<ExtensionWindow>(object);
            if (!window || event->type() != QEvent::ChildAdded || m_has_moved)
                return false;
            m_has_moved = true;
            QMoveEvent move_event({ 40, 40 }, window->pos());
            QApplication::sendEvent(window, &move_event);
            QResizeEvent resize_event({ 500, 400 }, window->size());
            QApplication::sendEvent(window, &resize_event);
            return false;
        }

        bool m_has_moved { false };
    };

    MoveWhileMakingWindow filter;
    qApp->installEventFilter(&filter);
    auto window = open_extension_window();
    qApp->removeEventFilter(&filter);
    EXPECT(filter.m_has_moved);
    VERIFY(window);
    EXPECT(window->isVisible());

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(background_focus_user_initiated_update_offers)
{
    auto& application = Application::the();
    auto& browser = application.new_window({ URL::about_blank() });
    VERIFY(QTest::qWaitFor([&] { return browser.isActiveWindow(); }));
    UpdateOfferObserver observer;
    auto simulate_restart = [&] {
        for (auto* action : application.debug_menu()->actions()) {
            if (action->text() == "Simulate Restart After Update")
                action->trigger();
        }
    };
    auto check_offer = [&](auto offer) {
        observer.alerted = nullptr;
        offer();
        auto* popup = as_if<MessagePopover>(QApplication::activePopupWidget());
        EXPECT(popup && popup->isVisible());
        EXPECT(!observer.alerted);
        if (popup) {
            EXPECT_EQ(popup->parentWidget()->window(), &browser);
            popup->close_immediately();
        }
    };
    auto user_request = [&] { application.offer_restart_after_update(WebView::UpdateCheckTrigger::UserInitiated); };
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    check_offer([] {
        HubClientStub& ui = HubConnection::the();
        ui.app_display_update_check_result(WebView::UpdateCheckResult::Kind::UpdateAvailable, "1.2.3"_string, {}, WebView::InstallMethod::Source, WebView::UpdateCheckTrigger::UserInitiated);
    });
#endif
    check_offer(user_request);
    check_offer(simulate_restart);

    observer.application_active = true;
    auto extension = open_extension_window();
    VERIFY(extension);
    VERIFY(QTest::qWaitFor([&] { return extension->isActiveWindow(); }));
    check_offer(user_request);
    check_offer(simulate_restart);
    extension->close();
    browser.close();
}

TEST_CASE(only_the_popup_of_an_extension_page_opens_without_a_browser_window)
{
    auto window = open_extension_window();
    VERIFY(window);
    EXPECT(window->isVisible());
    EXPECT(window->windowTitle().endsWith("Extension"));

    EXPECT(is<BrowserWindow>(open_popup_window(request_for_popup_window("about:blank"sv))));

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(popup_window_without_a_url_is_not_named_after_the_extension_that_opened_it)
{
    auto& settings = Application::settings();
    auto new_tab_page_url = settings.new_tab_page_url();
    settings.apply_changes(R"({"newTabPageURL":"moz-extension://9c0f1e52-7f0b-4c55-a3f7-2f6f3d1b6c22/new-tab.html"})"sv);

    auto request = request_for_popup_window("about:blank"sv);
    request.urls.clear();
    EXPECT(is<BrowserWindow>(open_popup_window(request)));

    settings.apply_changes(ByteString::formatted(R"({{"newTabPageURL":"{}"}})", new_tab_page_url));
}

TEST_CASE(extensions_change_and_close_the_window_of_their_page)
{
    auto& browser_window = Application::the().new_window({ URL::about_blank() });
    auto window = open_extension_window();
    VERIFY(window);

    auto request_of_kind = [](WebView::WindowRequest::Kind kind) {
        WebView::WindowRequest request;
        request.kind = kind;
        return request;
    };
    auto activate = request_of_kind(WebView::WindowRequest::Kind::ActivateTab);
    activate.view_id = window->view().view_id();
    EXPECT(!do_window_request(activate).has_value());

    auto pin = request_of_kind(WebView::WindowRequest::Kind::SetTabPinned);
    pin.view_id = window->view().view_id();
    pin.pinned = true;
    EXPECT(do_window_request(pin).has_value());

    auto move_out = request_of_kind(WebView::WindowRequest::Kind::MoveTabs);
    move_out.moves.append({ window->view().view_id(), browser_window.hub_window_key(), 0 });
    EXPECT(do_window_request(move_out).has_value());

    auto move_in = request_of_kind(WebView::WindowRequest::Kind::MoveTabs);
    move_in.moves.append({ browser_window.view().view_id(), window->hub_window_key(), 0 });
    EXPECT(do_window_request(move_in).has_value());
    EXPECT_EQ(browser_window.tab_count(), 1);

    auto resize = request_of_kind(WebView::WindowRequest::Kind::ChangeWindow);
    resize.window_key = window->hub_window_key();
    resize.width = 432;
    resize.height = 321;
    EXPECT(!do_window_request(resize).has_value());
    EXPECT_EQ(window->frameGeometry().width(), 432);
    EXPECT_EQ(window->frameGeometry().height(), 321);

    auto remove = request_of_kind(WebView::WindowRequest::Kind::RemoveWindow);
    remove.window_key = window->hub_window_key();
    EXPECT(!do_window_request(remove).has_value());
    EXPECT(QTest::qWaitFor([&] { return !window; }));
    EXPECT(browser_window.isVisible());
}

TEST_CASE(extension_window_names_the_site_once_its_page_leaves_the_extension)
{
    auto window = open_extension_window();
    VERIFY(window);
    auto* site_label = window->findChild<QLabel*>({}, Qt::FindDirectChildrenOnly);
    VERIFY(site_label);
    EXPECT(!site_label->isVisible());

    window->view().load(URL::Parser::basic_parse("data:text/html,Site"sv).release_value());
    EXPECT(QTest::qWaitFor([&] { return site_label->isVisible(); }));
    EXPECT_EQ(site_label->text(), "data:");
    // The label names the page as soon as it starts to load, but a load that starts before the page commits can be lost.
    EXPECT(QTest::qWaitFor([&] { return window->view().url().scheme() == "data"sv; }));

    // A site can write into the about:blank that it goes on to, so that one is not the extension either.
    window->view().load(URL::about_blank());
    EXPECT(QTest::qWaitFor([&] { return site_label->text() == "about:"; }));
    EXPECT(site_label->isVisible());

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(v11_v12_extension_window_opens_an_assigned_site_in_a_tab)
{
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>kept</title>"sv }; } };
    auto& browser_window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(browser_window);
    auto& hub = HubConnection::the();
    auto assign = [&](bool never_ask) {
        WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = container.get<WebView::ContainerId>(), .never_ask = never_ask };
        hub.async_set_site_assignment(assignment.host_key, {}, assignment.container, never_ask);
        VERIFY(QTest::qWaitFor([&] { return browser_window.container_state().site_assignments.contains_slow(assignment); }));
    };
    auto run = [](ExtensionWindow& window, String const& script) {
        window.view().load(URL::Parser::basic_parse(MUST(String::formatted("javascript:void {}", script))).release_value());
    };
    auto shows_kept_page = [&](ExtensionWindow& window) {
        return window.view().url() == server.url("127.0.0.1"sv, "/"sv) && window.view().title() == u"kept"sv && !window.view().is_loading();
    };
    auto open_window_with_page = [&] {
        auto window = open_extension_window();
        VERIFY(window);
        VERIFY(QTest::qWaitFor([&] { return !window->view().is_loading(); }));
        window->view().load(server.url("127.0.0.1"sv, "/"sv));
        VERIFY(QTest::qWaitFor([&] { return shows_kept_page(*window); }));
        return window;
    };
    auto answer_confirm_page = [&](ExtensionWindow& window) {
        VERIFY(QTest::qWaitFor([&] { return WebView::ContainerConfirmations::token_in(window.view().url()).has_value() && !window.view().is_loading(); }));
        run(window, "setInterval(() => { if (!document.querySelector('main').hidden) document.querySelector('%23assigned').click(); }, 10)"_string);
    };
    // The tab is in a browser window, which comes to the front with it.
    auto expect_new_tab = [&](StringView path) {
        auto tab_count = browser_window.tab_count();
        EXPECT(QTest::qWaitFor([&] { return browser_window.tab_count() == tab_count + 1; }));
        auto& tab = *browser_window.current_tab();
        EXPECT(session_in_hub(tab) == container);
        EXPECT(tab.session_key() == container);
        EXPECT(QTest::qWaitFor([&] { return tab.view().url() == unreachable_url(path); }));
        EXPECT(QTest::qWaitFor([&] { return browser_window.isActiveWindow(); }));
    };

    assign(true);
    auto window = open_window_with_page();
    run(*window, "(location.href = 'http://127.0.0.1:1/at-once')"_string);
    expect_new_tab("at-once"sv);
    VERIFY(window);
    EXPECT(QTest::qWaitFor([&] { return shows_kept_page(*window); }));

    // The page that asks goes away with its answer, and the page that was there before comes back.
    assign(false);
    run(*window, "(location.href = 'http://127.0.0.1:1/confirmed')"_string);
    answer_confirm_page(*window);
    expect_new_tab("confirmed"sv);
    VERIFY(window);
    EXPECT(QTest::qWaitFor([&] { return shows_kept_page(*window); }));
    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));

    // Without a page to go back to, nothing is left to show.
    window = open_extension_window();
    VERIFY(window);
    VERIFY(QTest::qWaitFor([&] { return !window->view().is_loading(); }));
    EXPECT(!window->view().can_navigate_back());
    run(*window, "location.replace('http://127.0.0.1:1/replaced')"_string);
    answer_confirm_page(*window);
    expect_new_tab("replaced"sv);
    EXPECT(QTest::qWaitFor([&] { return !window; }));

    hub.async_remove_site_assignment("127.0.0.1:1"_string, {});
    EXPECT(QTest::qWaitFor([&] { return browser_window.container_state().site_assignments.is_empty(); }));
}

TEST_CASE(v11_v24_going_back_to_an_assigned_site_replaces_the_tab_but_no_extension_window)
{
    auto respond = [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>page</title>"sv }; };
    Test::PageServer assigned { [&](StringView path) { return respond(path); } };
    Test::PageServer other { [&](StringView path) { return respond(path); } };
    auto target = assigned.url("127.0.0.1"sv, "/target"sv);
    auto page = other.url("127.0.0.1"sv, "/page"sv);
    auto host_key = *WebView::host_key_for_url(target);
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto& hub = HubConnection::the();
    auto assign = [&](bool never_ask) {
        WebView::SiteAssignment assignment { .host_key = host_key, .container = container.get<WebView::ContainerId>(), .never_ask = never_ask };
        hub.async_set_site_assignment(host_key, {}, assignment.container, never_ask);
        VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.contains_slow(assignment); }));
    };
    auto unassign = [&] {
        hub.async_remove_site_assignment(host_key, {});
        VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.is_empty(); }));
    };
    auto shows = [](auto& view, URL::URL const& url) { return view.url() == url && view.title() == u"page"sv && !view.is_loading(); };
    auto load_both = [&](auto& view) {
        for (auto const& url : { target, page }) {
            view.load(url);
            VERIFY(QTest::qWaitFor([&] { return shows(view, url); }));
        }
    };

    auto answer_with_assigned = URL::Parser::basic_parse("javascript:void setInterval(() => { if (!document.querySelector('main').hidden) document.querySelector('%23assigned').click(); }, 10)"sv).release_value();
    for (auto never_ask : { true, false }) {
        // The tabs on both sides show the page too, so the one that goes back is the only one to be replaced.
        window.open_new_tab(BrowserWindow::TabLocation::end(), WebView::DefaultSession {});
        QPointer<Tab> tab_before = window.current_tab();
        load_both(tab_before->view());
        window.open_new_tab(BrowserWindow::TabLocation::end(), WebView::DefaultSession {});
        QPointer<Tab> tab = window.current_tab();
        window.open_new_tab(BrowserWindow::TabLocation::end(), WebView::DefaultSession {});
        QPointer<Tab> tab_after = window.current_tab();
        load_both(tab_after->view());
        window.activate_tab(window.tab_index(tab));
        auto index = window.tab_index(tab);
        auto tab_count = window.tab_count();
        load_both(tab->view());
        assign(never_ask);
        tab->view().traverse_the_history_by_delta(-1);
        if (!never_ask) {
            VERIFY(QTest::qWaitFor([&] { return tab && tab->title() == "Open in Container" && !tab->view().is_loading(); }));
            EXPECT(tab->view().can_navigate_forward());
            tab->view().load(answer_with_assigned);
        }
        VERIFY(QTest::qWaitFor([&] { return !tab && shows(window.view(), target); }));
        EXPECT_EQ(window.tab_count(), tab_count);
        EXPECT(session_in_hub(*window.current_tab()) == container);
        EXPECT_EQ(window.tab_index(window.current_tab()), index);
        EXPECT_EQ(window.tab_at(index - 1), tab_before.data());
        EXPECT_EQ(window.tab_at(index + 1), tab_after.data());
        for (auto const& neighbor : { tab_before, tab_after })
            EXPECT(neighbor && shows(neighbor->view(), page));
        unassign();
    }

    for (auto never_ask : { true, false }) {
        auto extension_window = open_extension_window();
        VERIFY(extension_window);
        VERIFY(QTest::qWaitFor([&] { return !extension_window->view().is_loading(); }));
        load_both(extension_window->view());
        assign(never_ask);
        auto tab_count = window.tab_count();
        extension_window->view().traverse_the_history_by_delta(-1);
        if (!never_ask) {
            VERIFY(QTest::qWaitFor([&] { return WebView::ContainerConfirmations::token_in(extension_window->view().url()).has_value() && !extension_window->view().is_loading(); }));
            extension_window->view().load(answer_with_assigned);
        }
        VERIFY(QTest::qWaitFor([&] { return window.tab_count() == tab_count + 1 && shows(window.view(), target); }));
        EXPECT(session_in_hub(*window.current_tab()) == container);
        VERIFY(extension_window);
        EXPECT(QTest::qWaitFor([&] { return shows(extension_window->view(), page) && extension_window->view().can_navigate_back() && !extension_window->view().can_navigate_forward(); }));
        unassign();
        // NB: The entry of a site that asked holds the answered question.
        if (never_ask) {
            extension_window->view().traverse_the_history_by_delta(-1);
            EXPECT(QTest::qWaitFor([&] { return shows(extension_window->view(), target); }));
        }
        extension_window->close();
        EXPECT(QTest::qWaitFor([&] { return !extension_window; }));
    }
}

// The window stays, so it returns to the page that the user came from, on whichever side of the site that page is.
TEST_CASE(v11_v24_extension_window_returns_to_the_page_it_had_after_the_question)
{
    auto respond = [](StringView) { return Test::PageResponse { .body = "<!DOCTYPE html><title>page</title>"sv }; };
    Test::PageServer assigned { [&](StringView path) { return respond(path); } };
    Test::PageServer other { [&](StringView path) { return respond(path); } };
    auto first = other.url("127.0.0.1"sv, "/first"sv);
    auto target = assigned.url("127.0.0.1"sv, "/target"sv);
    auto page = other.url("127.0.0.1"sv, "/page"sv);
    auto last = other.url("127.0.0.1"sv, "/last"sv);
    auto host_key = *WebView::host_key_for_url(target);
    auto& browser_window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(browser_window);
    auto& hub = HubConnection::the();
    auto shows = [](auto& view, URL::URL const& url) { return view.url() == url && view.title() == u"page"sv && !view.is_loading(); };
    auto run = [](ExtensionWindow& window, String const& script) {
        window.view().load(URL::Parser::basic_parse(MUST(String::formatted("javascript:void {}", script))).release_value());
    };
    auto asks = [](ExtensionWindow& window) { return WebView::ContainerConfirmations::token_in(window.view().url()).has_value() && window.view().title() == u"Open in Container"sv && !window.view().is_loading(); };

    enum class By {
        Button,
        Script,
    };
    struct Way {
        // The pages of the history are first, target, page and last.
        int from;
        int delta;
        By by;
        // Whether the user leaves the question for the first page and comes back to it before the answer.
        bool returns_to_question { false };
    };
    for (auto way : { Way { 2, -1, By::Button }, Way { 2, -1, By::Script }, Way { 0, 1, By::Button }, Way { 0, 1, By::Script }, Way { 3, -2, By::Script }, Way { 2, -1, By::Button, true } }) {
        auto window = open_extension_window();
        VERIFY(window);
        VERIFY(QTest::qWaitFor([&] { return !window->view().is_loading(); }));
        auto& view = window->view();
        Array urls { first, target, page, last };
        // NB: The page that the window opened with is not to count as one that it can go back to.
        run(*window, MUST(String::formatted("location.replace('{}')", first)));
        VERIFY(QTest::qWaitFor([&] { return shows(view, first); }));
        for (auto const& url : { target, page, last }) {
            view.load(url);
            VERIFY(QTest::qWaitFor([&] { return shows(view, url); }));
        }
        if (way.from != 3) {
            view.traverse_the_history_by_delta(way.from - 3);
            VERIFY(QTest::qWaitFor([&] { return shows(view, urls[way.from]); }));
        }

        WebView::SiteAssignment assignment { .host_key = host_key, .container = container.get<WebView::ContainerId>(), .never_ask = false };
        hub.async_set_site_assignment(host_key, {}, assignment.container, false);
        VERIFY(QTest::qWaitFor([&] { return browser_window.container_state().site_assignments.contains_slow(assignment); }));

        if (way.by == By::Button)
            view.traverse_the_history_by_delta(way.delta);
        else
            run(*window, MUST(String::formatted("history.go({})", way.delta)));
        VERIFY(QTest::qWaitFor([&] { return asks(*window); }));
        EXPECT(view.can_navigate_back());
        EXPECT(view.can_navigate_forward());
        auto returns_to = way.from;
        if (way.returns_to_question) {
            view.traverse_the_history_by_delta(-1);
            VERIFY(QTest::qWaitFor([&] { return shows(view, first); }));
            view.traverse_the_history_by_delta(1);
            VERIFY(QTest::qWaitFor([&] { return asks(*window); }));
            returns_to = 0;
        }

        auto tab_count = browser_window.tab_count();
        run(*window, "setInterval(() => { if (!document.querySelector('main').hidden) document.querySelector('%23assigned').click(); }, 10)"_string);
        EXPECT(QTest::qWaitFor([&] { return browser_window.tab_count() == tab_count + 1 && shows(browser_window.view(), target); }));
        EXPECT(session_in_hub(*browser_window.current_tab()) == container);
        EXPECT(QTest::qWaitFor([&] { return window && shows(window->view(), urls[returns_to]); }));
        if (window) {
            EXPECT_EQ(window->view().can_navigate_back(), returns_to != 0);
            EXPECT_EQ(window->view().can_navigate_forward(), returns_to != 3);
            window->close();
        }
        EXPECT(QTest::qWaitFor([&] { return !window; }));
        hub.async_remove_site_assignment(host_key, {});
        VERIFY(QTest::qWaitFor([&] { return browser_window.container_state().site_assignments.is_empty(); }));
    }
}

TEST_CASE(extension_window_tells_what_its_page_uses)
{
    auto window = open_extension_window();
    VERIFY(window);
    auto shown_labels = [&] {
        auto labels = window->findChildren<QLabel*>({}, Qt::FindDirectChildrenOnly);
        labels.removeIf([](auto* label) { return !label->isVisible(); });
        return labels;
    };
    auto shown_texts = [&] {
        QStringList texts;
        for (auto* label : shown_labels())
            texts.append(label->text());
        return texts;
    };
    auto set_in_use = [&](bool microphone, bool camera, Vector<ScreenCapture::SourceDescription> shared_display_sources = {}) {
        auto sharing_display = !shared_display_sources.is_empty();
        auto state = HubConnection::the().view_description(window->view().view_id());
        state.visible_tab_indicators.remove_all_matching([](auto indicator) {
            return indicator == WebView::TabIndicator::UsingMicrophone || indicator == WebView::TabIndicator::UsingCamera || indicator == WebView::TabIndicator::SharingDisplay;
        });
        if (microphone)
            state.visible_tab_indicators.append(WebView::TabIndicator::UsingMicrophone);
        if (camera)
            state.visible_tab_indicators.append(WebView::TabIndicator::UsingCamera);
        if (sharing_display)
            state.visible_tab_indicators.append(WebView::TabIndicator::SharingDisplay);
        state.shared_display_sources = move(shared_display_sources);
        window->view().set_state(move(state));
        window->view().on_tab_indicator_change(WebView::TabIndicator::UsingMicrophone, microphone);
        window->view().on_tab_indicator_change(WebView::TabIndicator::UsingCamera, camera);
        window->view().on_tab_indicator_change(WebView::TabIndicator::SharingDisplay, sharing_display);
    };
    EXPECT(shown_texts().isEmpty());

    set_in_use(false, true);
    EXPECT_EQ(shown_texts(), QStringList { "Using your camera" });
    set_in_use(true, true);
    EXPECT_EQ(shown_texts(), QStringList { QStringLiteral("Using your microphone \u00B7 Using your camera") });

    // A narrow window still tells all of it.
    auto& in_use_label = *shown_labels().first();
    window->resize(120, 400);
    EXPECT(QTest::qWaitFor([&] {
        auto needed = in_use_label.fontMetrics().boundingRect(QRect { 0, 0, in_use_label.width(), 1000 }, Qt::TextWordWrap, in_use_label.text());
        return window->width() < 200 && in_use_label.height() >= needed.height();
    }));

    // It says what kind of display the page shares, and a monitor shows the windows on it too.
    ScreenCapture::SourceDescription window_source { .kind = ScreenCapture::SurfaceKind::Window, .label = "Inbox"_string };
    ScreenCapture::SourceDescription monitor_source { .kind = ScreenCapture::SurfaceKind::Monitor, .label = "Entire screen"_string };
    set_in_use(false, true, { window_source });
    EXPECT_EQ(shown_texts(), QStringList { QStringLiteral("Using your camera \u00B7 Sharing a window") });
    set_in_use(false, false, { window_source, monitor_source });
    EXPECT_EQ(shown_texts(), QStringList { "Sharing your screen" });

    set_in_use(false, false);
    EXPECT(shown_texts().isEmpty());

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(extension_window_shows_the_permission_prompts_of_its_page)
{
    auto window = open_extension_window();
    VERIFY(window);
    VERIFY(QTest::qWaitFor([&] { return QApplication::activeWindow() == window; }));

    auto is_showing_prompt = [&] {
        return any_of(window->findChildren<QWidget*>(), [](auto* widget) { return widget->isVisible() && is<PermissionPromptPopover>(widget); });
    };
    WebView::PermissionPromptRequest request { Web::Permissions::PermissionName::Geolocation, URL::about_blank().origin() };
    // The offscreen platform gives the focus to a popup, which makes its window inactive on macOS, and that holds the
    // prompt back. So the prompt has to be there before events are handled.
    window->view().on_request_permission(request, [](auto) { });
    EXPECT(is_showing_prompt());

    window->view().on_cancel_permission_prompt(request);
    EXPECT(QTest::qWaitFor([&] { return !is_showing_prompt(); }));

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(close_check_of_an_extension_window_approves_only_the_page_that_it_asked)
{
    auto window = open_extension_window();
    VERIFY(window);
    // A page counts as one that needs the check until it has told, so this waits for the script to have run.
    load_html(window->view(), "<script>addEventListener('beforeunload', () => {}); document.title = 'Ready';</script>"sv);
    EXPECT(QTest::qWaitFor([&] { return window->windowTitle() == "Ready - Extension"; }));
    EXPECT(QTest::qWaitFor([&] { return window->view().needs_beforeunload_check(); }));

    Optional<bool> approved;
    window->request_close_preflight([&](bool is_approved) { approved = is_approved; });
    EXPECT(!approved.has_value());
    window->cancel_window_close_preflight();
    EXPECT_EQ(approved, false);

    // The page answers in order, so its answer to the canceled check is here once it answered this one.
    auto is_answered = false;
    window->view().request_close_preflight([&](bool) { is_answered = true; });
    VERIFY(QTest::qWaitFor([&] { return is_answered; }));
    EXPECT(!window->is_window_close_approved());
    EXPECT_EQ(approved, false);

    window->request_close_preflight([&](bool is_approved) { approved = is_approved; });
    VERIFY(QTest::qWaitFor([&] { return approved == true; }));
    EXPECT(window->is_window_close_approved());
    load_html(window->view(), "Next page"sv);
    EXPECT(QTest::qWaitFor([&] { return !window->is_window_close_approved(); }));

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

static JavaScriptDialog& dialog_of_page(auto const& window)
{
    for (auto* widget : window.view().template findChildren<QWidget*>()) {
        if (auto* dialog = as_if<JavaScriptDialog>(widget))
            return *dialog;
    }
    VERIFY_NOT_REACHED();
}

TEST_CASE(extension_window_shows_the_dialogs_of_its_page)
{
    auto window = open_extension_window();
    VERIFY(window);
    auto& dialog = dialog_of_page(*window);

    // The title changes only once the page goes on, after the user closed its dialog.
    load_html(window->view(), "<script>alert('Hello'); document.title = 'Done';</script>"sv);
    EXPECT(QTest::qWaitFor([&] { return dialog.type() == JavaScriptDialog::Type::Alert; }));
    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(QTest::qWaitFor([&] { return window->windowTitle() == "Done - Extension"; }));

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

static void press_key_in_page(auto& window)
{
    QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, "a");
    QApplication::sendEvent(&window.view(), &press);
}

TEST_CASE(restored_tabs_replace_only_a_new_tab_page_that_may_go)
{
    auto original = Application::settings().new_tab_page_url();
    ScopeGuard restore([&] { set_new_tab_page(original); });
    set_new_tab_page(URL::about_newtab());

    auto& window = Application::the().open_new_window(WebView::IsPrivate::No);
    auto close_window = delete_after_test(window);
    VERIFY(QTest::qWaitFor([&] { return window.view().title() == "Extension new tab"_utf16 && !window.view().is_loading(); }));
    EXPECT(QTest::qWaitFor([&] { return window.only_new_tab_page() == window.current_tab(); }));

    press_key_in_page(window);
    EXPECT(QTest::qWaitFor([&] { return window.only_new_tab_page() == nullptr; }));

    auto& other_window = new_window_with_blank_tabs(1);
    auto close_other_window = delete_after_test(other_window);
    EXPECT_EQ(other_window.only_new_tab_page(), nullptr);
}

static constexpr auto page_that_asks_to_stay = R"~~~(
    <title>Draft</title>
    <script>
        addEventListener('beforeunload', event => event.preventDefault());
        addEventListener('keydown', event => document.title += event.key);
    </script>
)~~~"sv;

// Opens a window whose page asks the user before it goes, and adds each key press to its title.
static QPointer<ExtensionWindow> open_extension_window_that_asks_to_stay()
{
    auto window = open_extension_window();
    VERIFY(window);
    load_html(window->view(), page_that_asks_to_stay);
    VERIFY(QTest::qWaitFor([&] { return window->windowTitle() == "Draft - Extension"; }));

    // A page can only ask a user who has interacted with it.
    press_key_in_page(*window);
    VERIFY(QTest::qWaitFor([&] { return window->windowTitle() == "Drafta - Extension"; }));
    return window;
}

TEST_CASE(extension_window_waits_for_the_user_to_let_its_page_go)
{
    auto window = open_extension_window_that_asks_to_stay();
    auto& dialog = dialog_of_page(*window);
    auto is_asking = [&] { return dialog.type() == JavaScriptDialog::Type::BeforeUnload; };

    window->close();
    VERIFY(QTest::qWaitFor(is_asking));
    window->close();
    EXPECT(window->isVisible());
    VERIFY(is_asking());

    press_key_in_focused_widget(Qt::Key_Escape);
    EXPECT(!is_asking());
    EXPECT(window->isVisible());

    window->close();
    VERIFY(QTest::qWaitFor(is_asking));
    dialog.accept();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

// Opens a window whose page keeps its process busy for a while before it lets the window close.
static QPointer<ExtensionWindow> open_extension_window_that_answers_late()
{
    auto window = open_extension_window();
    VERIFY(window);
    load_html(window->view(), R"~~~(
        <script>
            addEventListener('beforeunload', () => {
                const end = performance.now() + 2000;
                while (performance.now() < end);
            });
            document.title = 'Busy';
        </script>
    )~~~"sv);
    VERIFY(QTest::qWaitFor([&] { return window->windowTitle() == "Busy - Extension"; }));
    return window;
}

TEST_CASE(extension_window_closes_without_a_page_that_does_not_respond)
{
    auto window = open_extension_window_that_answers_late();

    window->close();
    QTest::qWait(100);
    VERIFY(window);
    EXPECT(window->isVisible());
    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }, 1000));
}

// Runs a download while the window is the only one, as only the last window asks about downloads, and answers each such
// question by keeping the window open.
class DownloadInLastWindow {
public:
    explicit DownloadInLastWindow(QWidget& window)
    {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (widget != &window && widget->isVisible() && is<HubWindow>(*widget)) {
                widget->hide();
                m_other_windows.append(widget);
            }
        }

        m_download.id = 1;
        m_download.url = URL::about_blank();
        m_download.status = WebView::FileDownloader::DownloadStatus::InProgress;
        RemoteDownloads::the().did_add(m_download);

        QObject::connect(&m_answer, &QTimer::timeout, [this] {
            if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                ++m_questions;
                question->reject();
            }
        });
        m_answer.start(10);
    }

    ~DownloadInLastWindow()
    {
        RemoteDownloads::the().did_remove(m_download.id, m_download.is_private);
        for (auto& window : m_other_windows) {
            if (window)
                window->show();
        }
    }

    int questions() const { return m_questions; }

private:
    Vector<QPointer<QWidget>> m_other_windows;
    Hub::DownloadState m_download {};
    QTimer m_answer;
    int m_questions { 0 };
};

TEST_CASE(extension_window_that_stays_open_for_a_download_keeps_its_page)
{
    auto window = open_extension_window_that_asks_to_stay();
    auto& dialog = dialog_of_page(*window);

    window->close();
    VERIFY(QTest::qWaitFor([&] { return dialog.type() == JavaScriptDialog::Type::BeforeUnload; }));
    {
        DownloadInLastWindow download { *window };
        dialog.accept();
        EXPECT(QTest::qWaitFor([&] { return download.questions() == 1; }));
        VERIFY(window);
        EXPECT(window->isVisible());
        press_key_in_page(*window);
        EXPECT(QTest::qWaitFor([&] { return window->windowTitle() == "Draftaa - Extension"; }));
        EXPECT_EQ(download.questions(), 1);

        // Even after the page agrees, the user can still decline the extension's tabs.remove().
        WebView::WindowRequest remove;
        remove.kind = WebView::WindowRequest::Kind::RemoveTab;
        remove.view_id = window->view().view_id();
        EXPECT(do_window_request(remove).has_value());
        EXPECT_EQ(download.questions(), 2);
        VERIFY(window);
        press_key_in_page(*window);
        EXPECT(QTest::qWaitFor([&] { return window->windowTitle() == "Draftaaa - Extension"; }));
    }

    window->close();
    VERIFY(QTest::qWaitFor([&] { return dialog.type() == JavaScriptDialog::Type::BeforeUnload; }));
    dialog.accept();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

static void check_closing_twice_with_download(QPointer<QWidget> window)
{
    {
        DownloadInLastWindow download { *window };
        // The page agrees at once, so the second close comes before the user was asked about the download.
        window->close();
        window->close();
        EXPECT(window->isVisible());
        EXPECT(QTest::qWaitFor([&] { return download.questions() == 1; }));
        QTest::qWait(100);
        VERIFY(window);
        EXPECT(window->isVisible());
        EXPECT_EQ(download.questions(), 1);
    }

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(window_that_is_closed_twice_still_asks_about_a_download)
{
    auto& browser = new_window_with_blank_tabs(1);
    load_html(browser.view(), "<title>Ready</title>"sv);
    VERIFY(QTest::qWaitFor([&] { return browser.current_tab()->title() == "Ready" && !browser.view().needs_beforeunload_check(); }));
    check_closing_twice_with_download(&browser);

    auto extension = open_extension_window();
    VERIFY(extension);
    load_html(extension->view(), "<title>Ready</title>"sv);
    VERIFY(QTest::qWaitFor([&] { return extension->windowTitle() == "Ready - Extension" && !extension->view().needs_beforeunload_check(); }));
    check_closing_twice_with_download(extension);
}

TEST_CASE(extension_window_asks_about_a_download_once_if_its_page_does_not_respond)
{
    auto window = open_extension_window_that_answers_late();
    {
        DownloadInLastWindow download { *window };
        window->close();
        QTest::qWait(100);
        window->close();
        VERIFY(window);
        EXPECT_EQ(download.questions(), 1);

        // The page answers in order, so its answer to the first close is here once it answered this one.
        auto is_answered = false;
        window->view().request_close_preflight([&](bool) { is_answered = true; });
        VERIFY(QTest::qWaitFor([&] { return is_answered; }, 10000));
        QTest::qWait(100);
        VERIFY(window);
        EXPECT(window->isVisible());
        EXPECT_EQ(download.questions(), 1);
    }

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }, 10000));
}

#if !defined(AK_OS_MACOS)
// On macOS, this would hold the cursor of the user, even on the offscreen platform.
TEST_CASE(extension_window_tells_who_locked_the_pointer)
{
    auto window = open_extension_window();
    VERIFY(window);
    VERIFY(QTest::qWaitFor([&] { return window->view().hasFocus(); }));
    auto* toast = window->findChild<ExclusiveAccessToast*>();
    VERIFY(toast);

    window->view().on_pointer_lock_change(true, "example.com"_string);
    EXPECT(toast->isVisible());
    window->view().on_pointer_lock_change(false, {});
    EXPECT(!toast->isVisible());

    window->close();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}
#endif

TEST_CASE(close_action_closes_the_active_extension_window)
{
    auto& browser_window = Application::the().new_window({ URL::about_blank() });
    auto window = open_extension_window();
    VERIFY(window);
    EXPECT(QTest::qWaitFor([&] { return QApplication::activeWindow() == window; }));

    for (auto* action : window->actions()) {
        if (action->shortcuts().contains(QKeySequence(Qt::CTRL | Qt::Key_W)))
            action->trigger();
    }
    EXPECT(QTest::qWaitFor([&] { return !window; }));
    EXPECT_EQ(browser_window.tab_count(), 1);
}

TEST_CASE(extension_shortcut_toggles_the_sidebar_through_the_hub)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& hub = HubConnection::the();
    hub.async_ui_did_start();
    auto shortcut = "Alt+Shift+U"_string;
    VERIFY(QTest::qWaitFor([&] { return hub.extension_shortcuts(false).contains_slow(shortcut); }));

    window.activate_extension_command(shortcut);
    VERIFY(QTest::qWaitFor([&] { return window.tab_widget().extension_side_panel() != nullptr; }));
    EXPECT_EQ(window.tab_widget().extension_side_panel()->extension_id(), slow_popup_extension_id);
    window.activate_extension_command(shortcut);
    EXPECT(QTest::qWaitFor([&] { return window.tab_widget().extension_side_panel() == nullptr; }));
}

TEST_CASE(hub_closes_an_extension_sidebar_when_its_view_is_destroyed)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& hub = HubConnection::the();
    auto tab_id = window.view().view_id();
    hub.async_ui_did_start();
    hub.async_extension_action_clicked(tab_id, MUST(String::from_utf8(slow_popup_extension_id)), true);
    VERIFY(QTest::qWaitFor([&] { return window.tab_widget().extension_side_panel() != nullptr; }));
    auto& panel = *window.tab_widget().extension_side_panel();
    EXPECT_EQ(panel.extension_id(), slow_popup_extension_id);
    auto panel_id = panel.view().view_id();
    EXPECT_NE(panel_id, tab_id);

    hub.async_destroy_view(panel_id);
    EXPECT(QTest::qWaitFor([&] { return !window.extension_side_panel(panel_id); }));
    EXPECT(!hub.view_session_history_snapshot(panel_id).has_value());
    EXPECT(hub.view_session_history_snapshot(tab_id).has_value());
}

TEST_CASE(extension_side_panels_follow_the_window_geometry_even_when_hidden)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    window.resize(1100, 720);
    QCoreApplication::processEvents();
    auto& panel = window.open_extension_side_panel({}, "example"_string);
    auto check_geometry = [&](WebContentView& view) {
        load_html(view, "<script>document.title = [outerWidth, outerHeight, screenX, screenY].join(',')</script>"sv);
        EXPECT(QTest::qWaitFor([&] {
            return view.title().to_utf8() == MUST(String::formatted("{},{},{},{}", window.width(), window.height(), window.x(), window.y()));
        }));
    };
    check_geometry(panel.view());

    auto& other = window.open_extension_side_panel({}, "example"_string);
    window.resize(950, 650);
    window.move(window.pos() + QPoint { 15, 20 });
    QCoreApplication::processEvents();
    EXPECT(!panel.isVisible());
    check_geometry(panel.view());
    check_geometry(other.view());
    window.close_extension_side_panel(other);
    window.close_extension_side_panel(panel);
}

TEST_CASE(extension_side_panel_shares_the_page_row_across_tabs)
{
    Application::settings().set_appearance({ .show_bookmarks_bar = WebView::ShowBookmarksBar::Always });
    auto& window = Application::the().new_window({ URL::about_blank(), URL::about_blank() });
    window.resize(1100, 720);
    window.activate_tab(0);
    QCoreApplication::processEvents();
    auto page_width = window.view().width();
    auto& panel = window.open_extension_side_panel({}, "example"_string);
    EXPECT(QTest::qWaitFor([&] { return window.view().width() == page_width - 320; }));
    EXPECT_EQ(panel.mapTo(&window, QPoint {}).y(), window.view().mapTo(&window, QPoint {}).y());
    EXPECT(panel.mapTo(&window, QPoint {}).y() >= window.bookmarks_bar().mapTo(&window, QPoint {}).y() + window.bookmarks_bar().height());
    EXPECT(panel.view().on_request_alert);
    EXPECT(panel.view().on_request_file_picker);
    EXPECT(panel.view().on_request_permission);
    EXPECT_NE(panel.view().page_host(), window.view().page_host());
    EXPECT(panel.view().is_shown_by_page_host());

    window.activate_tab(1);
    EXPECT(QTest::qWaitFor([&] { return window.view().width() == page_width - 320; }));
    auto& other = window.open_extension_side_panel({}, "example"_string);
    EXPECT(!panel.isVisible());
    EXPECT(other.isVisible());
    auto* host = panel.view().page_host();
    window.set_extension_side_panel_visible(panel, true);
    EXPECT(!other.isVisible());
    EXPECT(panel.isVisible());
    EXPECT_EQ(panel.view().page_host(), host);
    window.close_extension_side_panel(other);
    EXPECT(panel.isVisible());

    auto* handle = panel.childAt(1, 10);
    VERIFY(handle);
    EXPECT_EQ(handle->width(), 4);
    auto start = handle->mapToGlobal(QPoint { 1, 10 });
    auto drag = [&](QEvent::Type type, QPoint position, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, handle->mapFromGlobal(position), position, button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(handle, &event);
    };
    auto end = start - QPoint { 180, 0 };
    drag(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    drag(QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    drag(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == 500 && window.view().width() == page_width - 500; }));
    EXPECT_EQ(Application::settings().tab_settings().extension_side_panel_width.value_or(0), 500);

    window.resize(900, 720);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == 450; }));
    start = handle->mapToGlobal(QPoint { 1, 10 });
    drag(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    drag(QEvent::MouseButtonRelease, start, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(Application::settings().tab_settings().extension_side_panel_width.value_or(0), 500);
    drag(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    drag(QEvent::MouseMove, start - QPoint { 10, 0 }, Qt::NoButton, Qt::LeftButton);
    drag(QEvent::MouseButtonRelease, start - QPoint { 10, 0 }, Qt::LeftButton, Qt::NoButton);
    window.resize(1100, 720);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == 500; }));

    panel.set_panel_width(800);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == window.width() / 2 && window.view().width() == page_width - panel.width(); }));
    window.resize(900, 720);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == window.width() / 2; }));
    panel.set_panel_width(100);
    EXPECT(QTest::qWaitFor([&] { return panel.width() == 200; }));
    window.resize(1100, 720);
    EXPECT(QTest::qWaitFor([&] { return window.view().width() == page_width - 200; }));
    auto* close_button = panel.findChild<QToolButton*>("closeButton");
    VERIFY(close_button);
    EXPECT_EQ(close_button->focusPolicy(), Qt::NoFocus);
    close_button->click();
    EXPECT(QTest::qWaitFor([&] { return window.view().width() == page_width; }));
    auto& reopened = window.open_extension_side_panel({}, "example"_string);
    EXPECT_EQ(reopened.width(), 500);
    window.close_extension_side_panel(reopened);
    auto tabs = Application::settings().tab_settings();
    tabs.extension_side_panel_width.clear();
    Application::settings().set_tab_settings(tabs);
}

TEST_CASE(extension_icon_keeps_its_pixels_when_its_bitmap_changes)
{
    struct PixelLayout {
        Gfx::BitmapFormat format;
        Gfx::AlphaType alpha_type;
    };
    auto fill = [](Gfx::Bitmap& bitmap, Gfx::Color color) {
        for (int y = 0; y < bitmap.height(); ++y) {
            for (int x = 0; x < bitmap.width(); ++x)
                bitmap.set_pixel(x, y, color);
        }
    };
    for (auto [format, alpha_type] : {
             PixelLayout { Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Premultiplied },
             PixelLayout { Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Unpremultiplied },
             PixelLayout { Gfx::BitmapFormat::BGRx8888, Gfx::AlphaType::Premultiplied },
             PixelLayout { Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Premultiplied },
             PixelLayout { Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Unpremultiplied },
             PixelLayout { Gfx::BitmapFormat::RGBx8888, Gfx::AlphaType::Premultiplied },
         }) {
        for (auto alpha : { 0x80, 0xff }) {
            auto bitmap = MUST(Gfx::Bitmap::create_shareable(format, alpha_type, { 48, 48 }));
            fill(*bitmap, Gfx::Color(0x40, 0x40, 0x40, alpha));
            auto icon = icon_of_extension_action({ .icon = bitmap->to_shareable_bitmap() });
            auto before = icon.pixmap(QSize { 48, 48 }, 1.0).toImage().copy();
            EXPECT(!before.isNull());

            fill(*bitmap, Gfx::Color::Red);
            EXPECT(icon.pixmap(QSize { 48, 48 }, 1.0).toImage() == before);
        }
    }
}

TEST_CASE(extension_side_panel_header_uses_the_selected_tabs_sidebar_action)
{
    auto& window = Application::the().new_window({ URL::about_blank(), URL::about_blank() });
    window.activate_tab(0);
    auto bitmap = MUST(Gfx::Bitmap::create_shareable(Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Unpremultiplied, { 1, 1 }));
    bitmap->set_pixel(0, 0, Gfx::Color::Red);
    Hub::ExtensionAction button { .extension_id = "example"_string, .state = { .title = "Button"_string } };
    Hub::ExtensionAction sidebar {
        .extension_id = "example"_string,
        .state = { .title = "Default"_string },
        .is_sidebar = true,
    };
    sidebar.tabs.append({ .tab_id = window.view().view_id(), .state = { .title = "<b>Books</b>"_string, .icon = bitmap->to_shareable_bitmap() } });
    set_extension_actions({ button, sidebar }, true);
    auto& panel = window.open_extension_side_panel({}, "example"_string);
    auto* title = panel.findChild<QLabel*>();
    VERIFY(title);
    auto* icon = title->parentWidget()->findChild<QToolButton*>();
    VERIFY(icon);
    EXPECT(title->text() == "<b>Books</b>");
    EXPECT(title->textFormat() == Qt::PlainText);
    EXPECT(!icon->icon().isNull());

    window.activate_tab(1);
    EXPECT(title->text() == "Default");
    EXPECT(icon->icon().isNull());
    sidebar.is_sidebar = false;
    sidebar.state.title = "Updated"_string;
    set_extension_actions({ sidebar }, true);
    window.update_extension_side_panel_header();
    EXPECT(title->text() == "Updated");
    window.close_extension_side_panel(panel);
    set_extension_actions({}, false);
}

TEST_CASE(fractional_scale_preserves_the_widget_size_in_the_hub)
{
    BrowserWindow window({ URL::about_blank() });
    auto& view = window.view();
    view.resize(803, 603);
    view.set_device_pixel_ratio(1.25);

    auto page = HubConnection::the().view_page_description(view.view_id());
    EXPECT_EQ(page.device_pixel_ratio(), 1.25);
    EXPECT_EQ(page.viewport_size(), Gfx::IntSize(803, 603));
}

TEST_CASE(hub_applies_commands_before_answering_queries_for_the_same_view)
{
    BrowserWindow window({ URL::about_blank() });
    auto& hub = HubConnection::the();
    auto id = window.view().view_id();
    VERIFY(id != 0);

    hub.async_view_set_viewport(id, { 960, 720 }, 1.5);
    auto page = hub.view_page_description(id);
    EXPECT_EQ(page.device_pixel_ratio(), 1.5);
    EXPECT_EQ(page.viewport_size(), Gfx::IntSize(640, 480));

    auto initial_zoom = hub.view_description(id).zoom_level;
    hub.async_view_zoom_in(id);
    EXPECT(hub.view_description(id).zoom_level > initial_zoom);
    hub.async_view_reset_zoom(id);
    EXPECT_EQ(hub.view_description(id).zoom_level, initial_zoom);
}

TEST_CASE(hub_answers_history_queries_relative_to_the_current_step)
{
    Test::PageServer server { [](StringView path) {
        if (path == "/history"sv)
            return Test::PageResponse { .body = "<script>history.pushState(null, '', '#second')</script>"sv };
        return Test::PageResponse {};
    } };
    BrowserWindow window({ URL::about_blank() });
    window.view().load(server.url("127.0.0.1"sv, "/history"sv));
    auto& hub = HubConnection::the();
    auto id = window.view().view_id();
    EXPECT(QTest::qWaitFor([&] { return window.view().url().fragment() == "second"sv && window.view().can_navigate_back(); }));

    auto current = hub.view_history_step_at_delta(id, 0);
    auto previous = hub.view_history_step_at_delta(id, -1);
    EXPECT(current.has_value());
    EXPECT(previous.has_value());
    EXPECT_NE(current, previous);
    EXPECT(!hub.view_history_step_at_delta(id, 1).has_value());
    EXPECT(!hub.view_history_step_at_delta(id, NumericLimits<i32>::min()).has_value());
    EXPECT(!hub.view_history_step_at_delta(id, NumericLimits<i32>::max()).has_value());
    EXPECT(!hub.view_keep_state_for_discarding(id, 0).has_value());

    hub.async_view_traverse_the_history_by_delta(id, -1);
    EXPECT(QTest::qWaitFor([&] { return window.view().can_navigate_forward(); }));
    EXPECT_EQ(hub.view_history_step_at_delta(id, 0), previous);
    EXPECT_EQ(hub.view_history_step_at_delta(id, 1), current);
    EXPECT(hub.view_session_history_traversal_items(id, 0).is_empty());
}

TEST_CASE(hub_stops_routing_when_the_browsing_context_closes)
{
    struct InputData final : Web::BrowserInputData {
        explicit InputData(u32& release_count)
            : m_release_count(release_count)
        {
        }
        virtual ~InputData() override { ++m_release_count; }

        u32& m_release_count;
    };

    u32 released_inputs = 0;
    bool closed = false;
    BrowserWindow window({ URL::about_blank() });
    auto& hub = HubConnection::the();
    auto id = window.view().view_id();
    EXPECT(hub.view_session_history_snapshot(id).has_value());

    // NB: Hold the UI view open to test messages that race the UI's destroy_view.
    window.view().on_close = [&] { closed = true; };
    hub.async_view_request_close(id);
    EXPECT(QTest::qWaitFor([&] { return closed; }));

    EXPECT(!hub.view_session_history_snapshot(id).has_value());
    EXPECT(!hub.view_history_step_at_delta(id, 0).has_value());

    // The Hub must release the UI's input data even when it can't deliver the event.
    window.view().enqueue_input_event(Web::KeyEvent {
        .type = Web::KeyEvent::Type::KeyDown,
        .browser_data = make<InputData>(released_inputs),
    });
    window.view().enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseMove,
        .position = {},
        .screen_position = {},
        .browser_data = make<InputData>(released_inputs),
    });
    window.view().enqueue_input_event(Web::DragEvent {
        .type = Web::DragEvent::Type::DragStart,
        .position = {},
        .screen_position = {},
        .files = {},
        .browser_data = make<InputData>(released_inputs),
    });
    EXPECT_EQ(released_inputs, 0u);

    // The preflight reply follows the releases on the same connection.
    auto answer = Core::Promise<bool>::construct();
    window.view().request_close_preflight([answer](bool may_close) { answer->resolve(may_close); });
    EXPECT(QTest::qWaitFor([&] { return answer->is_resolved(); }));
    if (answer->is_resolved())
        EXPECT(MUST(answer->await()));
    EXPECT_EQ(released_inputs, 3u);
}

TEST_CASE(hub_ignores_late_commands_and_answers_queries_for_a_closed_view)
{
    auto& hub = HubConnection::the();
    u64 id;
    {
        BrowserWindow window({ URL::about_blank() });
        id = window.view().view_id();
        VERIFY(id != 0);
        EXPECT(hub.view_session_history_snapshot(id).has_value());
    }

    hub.async_view_set_viewport(id, { 800, 600 }, 1.0);
    hub.async_view_zoom_in(id);
    hub.async_destroy_view(id);
    hub.async_pip_did_resize(id, { 320, 240 });
    hub.async_pip_did_close(id, false);
    hub.async_view_set_page_host(id, {});
    auto state = hub.view_description(id);
    EXPECT_EQ(state.url, URL::about_blank());
    EXPECT_EQ(state.displayed_url, URL::about_blank());
    EXPECT_EQ(state.zoom_level, 1.0);
    auto page = hub.view_page_description(id);
    EXPECT_EQ(page.url(), URL::about_blank());
    EXPECT(page.viewport_size().is_empty());
    EXPECT(hub.extension_button_menu_items(id, 1, "missing"_string).is_empty());
    EXPECT(!hub.view_session_history_snapshot(id).has_value());
    EXPECT(!hub.view_needs_beforeunload_check(id));
    EXPECT(!hub.view_history_step_at_delta(id, 0).has_value());
    EXPECT(!hub.view_keep_state_for_discarding(id, 0).has_value());
}

TEST_CASE(hub_rejects_unknown_suggestion_engines_and_unrelated_report_destinations)
{
    auto& hub = HubConnection::the();
    size_t errors = 0;
    auto expect_error = [&] {
        return [&](Hub::RequestResponse response) {
            EXPECT(response.had_network_error);
            EXPECT(!response.response_code.has_value());
            EXPECT(response.headers.is_empty());
            EXPECT(response.body.is_empty());
            ++errors;
        };
    };
    auto cancel_suggestions = hub.fetch_search_suggestions("Unknown search engine"_string, "test"_string, WebView::IsPrivate::Yes, expect_error());
    auto cancel_report = hub.post_report(URL::about_blank(), {}, {}, expect_error());
    EXPECT(QTest::qWaitFor([&] { return errors == 2; }));
    cancel_suggestions();
    cancel_report();
}

TEST_CASE(hub_forwards_only_the_suggestions_content_type_and_cancels_stopped_requests)
{
    bool holding_request = false;
    Test::PageServer server { [&](StringView path) {
        if (path == "/suggest?q=hold"sv) {
            holding_request = true;
            return Test::PageResponse { .hold = true };
        }
        EXPECT_EQ(path, "/suggest?q=a%20b"sv);
        return Test::PageResponse { .content_type = "application/json"sv, .headers = "Retry-After: 30\r\n"sv, .body = "[]"sv };
    } };
    auto url = MUST(String::formatted("{}?q=%s", server.url("127.0.0.1"sv, "/suggest"sv)));
    auto engine_name = "Local suggestions"_string;
    Application::settings().apply_changes(ByteString::formatted(R"({{"searchEngine":{{"custom":[{{"name":"{}","url":"{}","suggestionsUrl":"{}"}}]}}}})", engine_name, url, url));

    auto& hub = HubConnection::the();
    auto cancel_held = hub.fetch_search_suggestions(engine_name, "hold"_string, WebView::IsPrivate::No, [](auto) { FAIL("Cancelled request received a response"); });
    EXPECT(QTest::qWaitFor([&] { return holding_request; }));
    cancel_held();
    EXPECT(QTest::qWaitFor([&] { return server.held_requests_were_cancelled(); }));

    bool received = false;
    auto cancel = hub.fetch_search_suggestions(engine_name, "a b"_string, WebView::IsPrivate::No, [&](auto response) {
        EXPECT(!response.had_network_error);
        EXPECT_EQ(response.response_code, 200u);
        EXPECT_EQ(response.headers.size(), 1u);
        if (!response.headers.is_empty()) {
            EXPECT_EQ(response.headers.first().name, "Content-Type"sv);
            EXPECT_EQ(response.headers.first().value, "application/json"sv);
        }
        EXPECT_EQ(response.body, "[]"sv);
        received = true;
    });
    EXPECT(QTest::qWaitFor([&] { return received; }));
    cancel();
    Application::settings().apply_changes(R"({"searchEngine":{"custom":[]}})"sv);
}

static QPointer<JavaScriptDialog> load_page_that_asks_to_stay(BrowserWindow& window, int index)
{
    window.activate_tab(index);
    auto* tab = window.current_tab();
    load_html(tab->view(), page_that_asks_to_stay);
    VERIFY(QTest::qWaitFor([&] { return tab->title() == "Draft"; }));
    press_key_in_page(window);
    VERIFY(QTest::qWaitFor([&] { return tab->title() == "Drafta"; }));
    return &dialog_of_page(window);
}

static void wait_for_close_prompt(QPointer<JavaScriptDialog> const& dialog)
{
    VERIFY(QTest::qWaitFor([&] { return dialog && dialog->type() == JavaScriptDialog::Type::BeforeUnload; }));
}

TEST_CASE(close_other_tabs_prompts_one_at_a_time_and_keeps_the_tab_when_the_user_chooses_stay)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto second_prompt = load_page_that_asks_to_stay(window, 1);
    auto first_prompt = load_page_that_asks_to_stay(window, 2);
    QPointer first_prompting_tab = window.current_tab();
    auto& close_other_tabs = tab_menu_action(*window.tab_at(0), "Close Other Tabs");
    // The rightmost target should prompt first even when it is the active tab.
    close_other_tabs.trigger();

    wait_for_close_prompt(first_prompt);
    close_other_tabs.trigger();
    VERIFY(window.current_tab() == first_prompting_tab.data());
    EXPECT(!second_prompt->is_open());
    first_prompting_tab->request_close();
    VERIFY(first_prompt && first_prompt->type() == JavaScriptDialog::Type::BeforeUnload);
    first_prompt->dismiss();

    wait_for_close_prompt(second_prompt);
    EXPECT_EQ(window.current_tab(), window.tab_at(1));
    second_prompt->accept();
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
    EXPECT_EQ(window.tab_at(1), first_prompting_tab.data());

    close_other_tabs.trigger();
    wait_for_close_prompt(first_prompt);
    first_prompt->accept();
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
}

TEST_CASE(close_other_tabs_closes_a_tab_already_asking_to_navigate_away)
{
    auto& window = new_window_with_blank_tabs(2);
    auto cleanup = delete_after_test(window);
    auto dialog = load_page_that_asks_to_stay(window, 1);
    window.current_tab()->navigate(URL::about_blank());
    wait_for_close_prompt(dialog);

    tab_menu_action(*window.tab_at(0), "Close Other Tabs").trigger();
    wait_for_close_prompt(dialog);
    dialog->accept();
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
}

TEST_CASE(close_other_tabs_adds_tabs_to_a_pending_close_to_the_right)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto* kept = window.tab_at(1);
    auto prompt = load_page_that_asks_to_stay(window, 2);
    tab_menu_action(*kept, "Close Tabs to the Right").trigger();
    wait_for_close_prompt(prompt);

    tab_menu_action(*kept, "Close Other Tabs").trigger();
    prompt->dismiss();
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
    EXPECT_EQ(window.tab_at(0), kept);
}

TEST_CASE(close_other_tabs_closes_the_window_if_the_kept_tab_closes_during_a_prompt)
{
    QPointer window = &new_window_with_blank_tabs(2);
    auto cleanup = delete_after_test(*window);
    auto prompt = load_page_that_asks_to_stay(*window, 1);
    tab_menu_action(*window->tab_at(0), "Close Other Tabs").trigger();
    wait_for_close_prompt(prompt);

    window->request_to_close_tab(0);
    VERIFY(QTest::qWaitFor([&] { return window->tab_count() == 1; }));
    prompt->accept();
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(choosing_stay_when_closing_a_window_stops_the_tab_close_batch)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto prompt = load_page_that_asks_to_stay(window, 2);
    tab_menu_action(*window.tab_at(0), "Close Other Tabs").trigger();
    wait_for_close_prompt(prompt);

    Optional<bool> window_close_approved;
    window.request_close_preflight([&](bool approved) { window_close_approved = approved; });
    VERIFY(prompt && prompt->type() == JavaScriptDialog::Type::BeforeUnload);
    prompt->dismiss();
    VERIFY(QTest::qWaitFor([&] { return window_close_approved.has_value(); }));
    EXPECT_EQ(window_close_approved, false);
    EXPECT_EQ(window.tab_count(), 3);
}

TEST_CASE(closing_a_window_cancels_a_batch_waiting_on_another_tab)
{
    auto& window = new_window_with_blank_tabs(4);
    auto cleanup = delete_after_test(window);
    auto window_prompt = load_page_that_asks_to_stay(window, 1);
    auto batch_prompt = load_page_that_asks_to_stay(window, 3);
    tab_menu_action(*window.tab_at(0), "Close Other Tabs").trigger();
    wait_for_close_prompt(batch_prompt);

    window.activate_tab(1);
    Optional<bool> window_close_approved;
    window.request_close_preflight([&](bool approved) { window_close_approved = approved; });
    wait_for_close_prompt(window_prompt);

    window.activate_tab(3);
    VERIFY(batch_prompt && batch_prompt->type() == JavaScriptDialog::Type::BeforeUnload);
    batch_prompt->dismiss();
    VERIFY(window.tab_count() == 4);
    VERIFY(!window_close_approved.has_value());

    window.activate_tab(1);
    VERIFY(window_prompt && window_prompt->type() == JavaScriptDialog::Type::BeforeUnload);
    window_prompt->dismiss();
    VERIFY(QTest::qWaitFor([&] { return window_close_approved.has_value(); }));
    EXPECT_EQ(window_close_approved, false);
    EXPECT_EQ(window.tab_count(), 4);
}

TEST_CASE(close_tabs_to_the_right_returns_to_the_tab_selected_while_another_tab_was_closing)
{
    auto& window = new_window_with_blank_tabs(4);
    auto cleanup = delete_after_test(window);
    auto* selected_tab = window.tab_at(0);
    auto second_prompt = load_page_that_asks_to_stay(window, 2);
    auto first_prompt = load_page_that_asks_to_stay(window, 3);
    window.activate_tab(1);
    tab_menu_action(*window.current_tab(), "Close Tabs to the Right").trigger();

    wait_for_close_prompt(first_prompt);
    first_prompt->accept();
    // Switch tabs before the event loop delivers the first page's close notification.
    window.activate_tab(0);
    wait_for_close_prompt(second_prompt);
    second_prompt->accept();
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
    EXPECT_EQ(window.current_tab(), selected_tab);
}

TEST_CASE(close_other_tabs_continues_when_a_view_disappears_during_the_close_check)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    load_page_that_asks_to_stay(window, 2);
    auto view_id = window.current_tab()->view().view_id();
    auto* kept = window.tab_at(0);
    tab_menu_action(*kept, "Close Other Tabs").trigger();

    HubConnection::the().async_destroy_view(view_id);
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
    EXPECT_EQ(window.current_tab(), kept);
}

TEST_CASE(retrying_a_close_before_the_page_answers_closes_only_that_tab)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    load_page_that_asks_to_stay(window, 2);
    QPointer closing_tab = window.current_tab();
    window.activate_tab(0);
    tab_menu_action(*window.current_tab(), "Close Other Tabs").trigger();

    // Retry before the event loop can deliver the page's reply.
    closing_tab->request_close();
    EXPECT_EQ(window.tab_index(closing_tab), -1);
    EXPECT_EQ(window.tab_count(), 2);
}

TEST_CASE(close_other_tabs_spares_a_tab_pinned_while_waiting_for_confirmation)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto dialog = load_page_that_asks_to_stay(window, 2);
    QPointer prompting_tab = window.current_tab();
    auto* pending = window.tab_at(1);
    window.activate_tab(0);
    tab_menu_action(*window.current_tab(), "Close Other Tabs").trigger();
    wait_for_close_prompt(dialog);
    window.pin_tab(*pending);
    dialog->accept();
    EXPECT(QTest::qWaitFor([&] { return !prompting_tab; }));
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT_EQ(window.tab_at(0), pending);
}

static QFileDialog* show_open_file_picker(Tab& tab)
{
    bool returned = false;
    // Lets the test fail, rather than hang, if the picker runs an event loop of its own.
    QTimer::singleShot(0, &tab, [&returned] {
        if (auto* dialog = QApplication::activeModalWidget(); dialog && !returned)
            dialog->close();
    });
    tab.open_file();
    returned = true;
    QApplication::processEvents();
    auto* picker = tab.findChild<QFileDialog*>();
    VERIFY(picker && QTest::qWaitForWindowExposed(picker));
    return picker;
}

TEST_CASE(closing_a_tab_closes_its_open_file_picker)
{
    auto& window = new_window_with_blank_tabs(2);
    auto cleanup = delete_after_test(window);
    QPointer tab = window.current_tab();
    QPointer picker = show_open_file_picker(*tab);
    tab->request_close();
    EXPECT(QTest::qWaitFor([&] { return !tab; }));
    EXPECT(!picker);
}

TEST_CASE(open_file_loads_the_chosen_file)
{
    Test::TemporaryDirectory directory { "TestBrowserUI"sv };
    auto path = directory.path().append("page.html"sv).string();
    auto file = TRY_OR_FAIL(Core::File::open(path, Core::File::OpenMode::Write));
    TRY_OR_FAIL(file->write_until_depleted("<title>Chosen</title>"sv));
    file->close();

    auto& window = new_window_with_blank_tabs(1);
    auto cleanup = delete_after_test(window);
    auto* tab = window.current_tab();
    QPointer canceled_picker = show_open_file_picker(*tab);
    canceled_picker->reject();
    VERIFY(QTest::qWaitFor([&] { return !canceled_picker; }));
    EXPECT_EQ(tab->view().url(), URL::about_blank());

    QPointer picker = show_open_file_picker(*tab);
    picker->setFocus();
    picker->selectFile(qstring_from_ak_string(path));
    static_cast<QDialog&>(*picker).accept();
    EXPECT(QTest::qWaitFor([&] { return tab->view().title() == "Chosen"_utf16; }));
    EXPECT(QTest::qWaitFor([&] { return !picker; }));
}

static constexpr auto page_that_asks_in_fullscreen = R"~~~(
    <!doctype html>
    <link rel="icon" href="data:,">
    <title>window</title>
    <input type="file">
    <script>
        const questions = {
            "/alert": () => alert(),
            "/confirm": () => confirm(),
            "/prompt": () => prompt(),
            "/file": () => document.querySelector("input").click(),
            "/popup": () => open("about:blank", "", "width=200,height=200"),
        };
        addEventListener("fullscreenchange", () => document.title = document.fullscreenElement ? "fullscreen" : "window");
        addEventListener("keydown", () => {
            if (document.fullscreenElement)
                questions[location.pathname]();
            else
                document.documentElement.requestFullscreen();
        });
    </script>
)~~~"sv;

static BrowserWindow& new_window_with_fullscreen_page(Test::PageServer const& server, StringView path)
{
    auto& window = Application::the().new_window({ server.url("127.0.0.1"sv, path) });
    VERIFY(QTest::qWaitFor([&] { return window.view().title() == "window"_utf16; }));
    press_key_in_page(window);
    VERIFY(QTest::qWaitFor([&] { return window.view().title() == "fullscreen"_utf16; }));
    EXPECT(window.isFullScreen());
    return window;
}

TEST_CASE(a_page_leaves_fullscreen_when_it_asks_the_user_something)
{
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = page_that_asks_in_fullscreen }; } };

    for (auto path : { "/alert"sv, "/confirm"sv, "/prompt"sv }) {
        auto& window = new_window_with_fullscreen_page(server, path);
        auto cleanup = delete_after_test(window);
        press_key_in_page(window);
        auto& dialog = dialog_of_page(window);
        VERIFY(QTest::qWaitFor([&] { return dialog.is_open(); }));
        EXPECT(!window.isFullScreen());
        dialog.dismiss();
        EXPECT(QTest::qWaitFor([&] { return window.view().title() == "window"_utf16; }));
    }

    {
        auto& window = new_window_with_fullscreen_page(server, "/file"sv);
        auto cleanup = delete_after_test(window);
        press_key_in_page(window);
        VERIFY(QTest::qWaitFor([&] { return window.findChild<QFileDialog*>(); }));
        EXPECT(!window.isFullScreen());
        window.findChild<QFileDialog*>()->reject();
        EXPECT(QTest::qWaitFor([&] { return window.view().title() == "window"_utf16; }));
    }
}

TEST_CASE(a_page_leaves_fullscreen_when_it_opens_a_popup_window)
{
    Test::PageServer server { [](StringView) { return Test::PageResponse { .body = page_that_asks_in_fullscreen }; } };
    auto& window = new_window_with_fullscreen_page(server, "/popup"sv);
    auto cleanup = delete_after_test(window);
    auto windows_before = QApplication::topLevelWidgets();
    press_key_in_page(window);
    EXPECT(QTest::qWaitFor([&] { return window.view().title() == "window"_utf16; }));
    EXPECT(!window.isFullScreen());

    BrowserWindow* popup = nullptr;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (!windows_before.contains(widget) && is<BrowserWindow>(widget))
            popup = as<BrowserWindow>(widget);
    }
    EXPECT(popup);
    delete popup;
}

TEST_CASE(a_tab_cannot_be_pinned_until_it_refuses_to_close)
{
    auto& window = new_window_with_blank_tabs(2);
    auto cleanup = delete_after_test(window);
    auto dialog = load_page_that_asks_to_stay(window, 1);
    auto* tab = window.current_tab();
    tab_menu_action(*window.tab_at(0), "Close Other Tabs").trigger();
    EXPECT(!tab_menu_action(*tab, "Pin Tab").isEnabled());

    wait_for_close_prompt(dialog);
    WebView::WindowRequest pin;
    pin.kind = WebView::WindowRequest::Kind::SetTabPinned;
    pin.view_id = tab->view().view_id();
    pin.pinned = true;
    EXPECT(do_window_request(pin).has_value());
    VERIFY(!tab->is_pinned());

    dialog->dismiss();
    EXPECT(tab_menu_action(*tab, "Pin Tab").isEnabled());
    EXPECT(!do_window_request(pin).has_value());
    EXPECT(tab->is_pinned());
}

TEST_CASE(a_page_shows_one_color_picker_at_a_time)
{
    auto& window = new_window_with_blank_tabs(1);
    auto cleanup = delete_after_test(window);
    auto& view = window.current_tab()->view();

    view.on_request_color_picker(1, Color::Red);
    QPointer picker = view.findChild<QColorDialog*>();
    VERIFY(picker && QTest::qWaitForWindowExposed(picker));
    view.on_request_color_picker(2, Color::Blue);
    EXPECT_EQ(view.findChildren<QColorDialog*>().size(), 1);

    static_cast<QDialog&>(*picker).accept();
    EXPECT(QTest::qWaitFor([&] { return !picker; }));
    view.on_request_color_picker(3, Color::Blue);
    EXPECT_EQ(view.findChildren<QColorDialog*>().size(), 1);
}

TEST_CASE(a_picker_closes_when_the_frame_that_opened_it_is_removed)
{
    auto check_picker = [&](StringView type, StringView frame_host) {
        auto frames_to_keep = 2;
        auto frame = MUST(String::formatted(R"(
            <!doctype html>
            <input type="{}">
            <script>
                onclick = () => document.querySelector("input").showPicker();
                requestAnimationFrame(() => requestAnimationFrame(() => parent.postMessage("Ready", "*")));
            </script>
        )"sv,
            type));
        auto top = MUST(String::formatted(R"(
            <!doctype html>
            <style>
                body {{ margin: 0 }}
                iframe {{ border: 0; width: 100vw; height: 100vh }}
            </style>
            <iframe></iframe><iframe></iframe>
            <script>
                let ready = 0;
                onmessage = () => {{
                    if (++ready === 2)
                        document.title = "2 frames";
                }};
                for (const frame of document.querySelectorAll("iframe"))
                    frame.src = "http://{}:" + location.port + "/frame";
                setInterval(async () => {{
                    const response = await fetch("/frames-to-keep");
                    const count = Number(await response.text());
                    if (count >= frames.length)
                        return;
                    document.querySelector("iframe:last-of-type").remove();
                    document.title = `${{count}} frames`;
                }}, 50);
            </script>
        )"sv,
            frame_host));
        Test::PageServer server([&](StringView path) {
            if (path == "/frames-to-keep"sv)
                return Test::PageResponse { .body = frames_to_keep == 2 ? "2"sv : (frames_to_keep == 1 ? "1"sv : "0"sv) };
            return Test::PageResponse { .body = path == "/frame"sv ? frame : top };
        });
        QPointer window = &Application::the().new_window({ server.url("localhost"sv, "/"sv) });
        auto& view = window->current_tab()->view();
        VERIFY(QTest::qWaitFor([&] { return view.title() == "2 frames"_utf16; }));
        send_mouse_event(view, QEvent::MouseButtonPress, Qt::LeftButton);
        send_mouse_event(view, QEvent::MouseButtonRelease, Qt::NoButton);

        QPointer<QDialog> picker;
        VERIFY(QTest::qWaitFor([&] {
            picker = view.findChild<QDialog*>();
            return picker && picker->isVisible();
        }));
        frames_to_keep = 1;
        VERIFY(QTest::qWaitFor([&] { return view.title() == "1 frames"_utf16; }));
        EXPECT(picker && picker->isVisible());
        frames_to_keep = 0;
        EXPECT(QTest::qWaitFor([&] { return !picker || !picker->isVisible(); }));
        window->close();
        VERIFY(QTest::qWaitFor([&] { return !window; }));
    };
    for (auto type : { "color"sv, "date"sv, "file"sv })
        check_picker(type, "localhost"sv);
    // showPicker() throws for a date input in a frame of another origin.
    for (auto type : { "color"sv, "file"sv })
        check_picker(type, "127.0.0.1"sv);
}

TEST_CASE(a_hidden_tab_awaiting_a_close_decision_cannot_be_unloaded)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto dialog = load_page_that_asks_to_stay(window, 2);
    auto* tab = window.current_tab();
    window.activate_tab(0);
    VERIFY(window.other_tabs_to_unload_with(*tab).has_value());
    tab_menu_action(*window.current_tab(), "Close Other Tabs").trigger();
    wait_for_close_prompt(dialog);

    window.activate_tab(0);
    EXPECT(!window.other_tabs_to_unload_with(*tab).has_value());
    dialog->dismiss();
    EXPECT(window.other_tabs_to_unload_with(*tab).has_value());
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
}

TEST_CASE(close_other_tabs_continues_after_a_crash_and_the_tab_can_prompt_again)
{
    auto& window = new_window_with_blank_tabs(3);
    auto cleanup = delete_after_test(window);
    auto dialog = load_page_that_asks_to_stay(window, 2);
    QPointer tab = window.current_tab();
    tab_menu_action(*window.tab_at(0), "Close Other Tabs").trigger();
    wait_for_close_prompt(dialog);

    auto pid = tab->view().web_content_pid();
    VERIFY(pid > 0);
    TRY_OR_FAIL(Core::Process::terminate_process(pid, Core::Process::TerminationMode::Forceful));
    VERIFY(QTest::qWaitFor([&] { return tab && tab->view().crash_overlay_active(); }));
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
    VERIFY(tab && window.tab_at(1) == tab.data());

    dialog = load_page_that_asks_to_stay(window, 1);
    tab->request_close();
    VERIFY(window.tab_count() == 2);
    wait_for_close_prompt(dialog);
    dialog->dismiss();
}

TEST_CASE(close_other_tabs_continues_in_the_original_window_when_the_prompting_tab_moves)
{
    auto& destination = new_window_with_blank_tabs(1);
    auto cleanup_destination = delete_after_test(destination);
    auto& source = new_window_with_blank_tabs(4);
    auto cleanup_source = delete_after_test(source);
    auto dialog = load_page_that_asks_to_stay(source, 3);
    auto* kept = source.tab_at(0);
    auto* moved = source.tab_at(2);
    tab_menu_action(*kept, "Close Other Tabs").trigger();
    wait_for_close_prompt(dialog);

    source.move_tab_to_window(3, destination, 1);
    source.move_tab_to_window(2, destination, 2, Web::HTML::ActivateTab::No);
    EXPECT(QTest::qWaitFor([&] { return source.tab_count() == 1; }));
    EXPECT_EQ(source.tab_at(0), kept);
    VERIFY(dialog && dialog->is_open());
    dialog->accept();
    VERIFY(QTest::qWaitFor([&] { return destination.tab_count() == 2; }));
    EXPECT_EQ(destination.tab_at(1), moved);
}

TEST_CASE(bookmarks_menu_only_tracks_the_window_that_opened_it)
{
    auto& first_window = new_window_with_blank_tabs(2);
    auto cleanup_first_window = delete_after_test(first_window);
    auto* menu = Application::the().bookmarks_menu();
    // Simulate a global menu requesting the contents without opening the menu.
    menu->aboutToShow();

    auto& second_window = new_window_with_blank_tabs(2);
    auto cleanup_second_window = delete_after_test(second_window);
    menu->popup({});

    first_window.activate_tab(1);
    EXPECT(menu->isVisible());
    second_window.activate_tab(1);
    EXPECT(!menu->isVisible());
}

TEST_CASE(changing_the_active_tab_dismisses_the_file_and_bookmarks_menus)
{
    auto& window = new_window_with_blank_tabs(4);
    auto cleanup = delete_after_test(window);
    auto* last_tab = window.tab_at(3);
    auto* file_menu = window.menuBar()->actions().first()->menu();
    auto* bookmarks_menu = Application::the().bookmarks_menu();

    for (auto* menu : { file_menu, bookmarks_menu }) {
        window.activate_tab(window.tab_index(last_tab));
        menu->popup({});

        VERIFY(window.definitely_close_tab(0));
        EXPECT_EQ(window.current_tab(), last_tab);
        EXPECT(menu->isVisible());

        window.activate_tab(0);
        EXPECT(!menu->isVisible());
        menu->close();
    }
}

TEST_CASE(moving_a_background_tab_to_another_window_dismisses_its_menu)
{
    auto& destination = new_window_with_blank_tabs(1);
    auto cleanup_destination = delete_after_test(destination);
    auto& source = new_window_with_blank_tabs(2);
    auto cleanup_source = delete_after_test(source);
    auto* menu = source.tab_at(1)->context_menu();
    menu->popup({});
    VERIFY(menu->isVisible());

    source.move_tab_to_window(1, destination, 1, Web::HTML::ActivateTab::No);
    EXPECT(!menu->isVisible());
}

TEST_CASE(changing_the_active_tab_during_a_strip_drag_cancels_the_move)
{
    auto& window = new_window_with_blank_tabs(2);
    auto cleanup = delete_after_test(window);
    auto* first_tab = window.tab_at(0);
    drag_tab(window, 1, 0, [&] { window.activate_tab(0); });
    EXPECT_EQ(window.tab_at(0), first_tab);
    EXPECT_EQ(window.current_tab(), first_tab);
}

TEST_CASE(v18_restore_tabs_opens_container_tabs_in_their_container_session)
{
    auto const& containers = RemoteContainers::the().state_for(WebView::IsPrivate::No).containers;
    VERIFY(containers.size() >= 2);
    auto first_id = containers[0].id;
    auto second_id = containers[1].id;
    auto missing_id = WebView::ContainerId::generate();

    auto* window = new BrowserWindow({}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, {});
    ScopeGuard close_window = [&] {
        window->close();
        delete window;
    };

    Vector<RestoredSessionTab> tabs {
        { .tab_id = 101, .url = URL::about_blank(), .pinned = false, .container_id = {} },
        { .tab_id = 102, .url = URL::about_blank(), .pinned = false, .container_id = first_id },
        { .tab_id = 103, .url = URL::about_blank(), .pinned = false, .container_id = missing_id },
        { .tab_id = 104, .url = URL::about_blank(), .pinned = false, .container_id = second_id },
    };
    window->restore_tabs(tabs, 1);

    // The missing container tab is dropped rather than restored into the default session.
    EXPECT_EQ(window->tab_count(), 3);
    EXPECT(window->tab_at(0)->session_key() == WebView::SessionKey { WebView::DefaultSession {} });
    EXPECT(window->tab_at(1)->session_key() == WebView::SessionKey { first_id });
    EXPECT(window->tab_at(2)->session_key() == WebView::SessionKey { second_id });

    // The active restored tab loaded immediately in the first container's Hub session.
    EXPECT(window->tab_at(1)->is_loaded());
    EXPECT(session_in_hub(*window->tab_at(1)) == Optional<WebView::SessionKey> { first_id });

    // Activating the deferred container tab loads it in the second container's Hub session.
    EXPECT(!window->tab_at(2)->is_loaded());
    window->activate_tab(2);
    EXPECT(QTest::qWaitFor([&] { return window->tab_at(2)->is_loaded(); }));
    EXPECT(session_in_hub(*window->tab_at(2)) == Optional<WebView::SessionKey> { second_id });
}

static QAction* hide_tabs_action(BrowserWindow& window, Tab& tab)
{
    auto* menu = tab.context_menu();
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    for (auto* action : menu->actions()) {
        if (action->isVisible() && action->text().startsWith("Hide "))
            return action;
    }
    return nullptr;
}

static QAction* show_tabs_action(BrowserWindow& window)
{
    auto* menu = file_container_menu(window);
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    for (auto* action : menu->actions()) {
        if (action->text().startsWith("Show Hidden "))
            return action;
    }
    return nullptr;
}

TEST_CASE(v28_hidden_container_tabs_come_back_in_order_in_their_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto const containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    WebView::SessionKey const container { containers[0].id };
    WebView::SessionKey const other_container { containers[1].id };
    WebView::SessionKey const no_container { WebView::DefaultSession {} };
    auto add_tab = [&](StringView path, WebView::SessionKey const& key) -> Tab& {
        return window.create_deferred_tab(unreachable_url(path), BrowserWindow::TabLocation::end(), key);
    };
    add_tab("a"sv, container);
    add_tab("default"sv, no_container);
    add_tab("other"sv, other_container);
    add_tab("b"sv, container);
    window.pin_tab(add_tab("pinned"sv, container));
    window.create_deferred_tab(URL::about_blank(), BrowserWindow::TabLocation::end(), container);
    // The container also has a tab in another window, which stays.
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    other_window.create_deferred_tab(unreachable_url("elsewhere"sv), BrowserWindow::TabLocation::end(), container);
    auto closed_count = window.session().recently_closed_units(100).size();

    EXPECT(!hide_tabs_action(window, *window.tab_at(1)));
    EXPECT(!show_tabs_action(window));
    window.activate_tab(0);
    EXPECT(window.current_tab()->is_pinned());
    auto* hide = hide_tabs_action(window, *window.current_tab());
    VERIFY(hide);
    EXPECT(unescape_ampersands(hide->text()) == QString("Hide %1 Tabs").arg(qstring_from_ak_string(containers[0].name)));
    hide->trigger();

    VERIFY(window.tab_count() == 3);
    EXPECT_EQ(window.current_tab(), window.tab_at(0));
    EXPECT(window.tab_at(0)->session_key() == no_container);
    EXPECT(window.tab_at(1)->url() == unreachable_url("default"sv));
    EXPECT(window.tab_at(2)->url() == unreachable_url("other"sv));
    EXPECT_EQ(other_window.tab_count(), 2);
    EXPECT_EQ(window.session().recently_closed_units(100).size(), closed_count);

    // Any window can show them again.
    auto* show = show_tabs_action(other_window);
    VERIFY(show);
    EXPECT(unescape_ampersands(show->text()) == QString("Show Hidden %1 Tabs (3)").arg(qstring_from_ak_string(containers[0].name)));
    show->trigger();
    VERIFY(other_window.tab_count() == 5);
    EXPECT_EQ(window.tab_count(), 3);
    EXPECT(other_window.tab_at(0)->is_pinned());
    EXPECT_EQ(other_window.pinned_tab_count(), 1);
    EXPECT(session_in_hub(*other_window.tab_at(0)) == container);
    EXPECT_EQ(other_window.current_tab(), other_window.tab_at(1));
    EXPECT(other_window.tab_at(3)->url() == unreachable_url("a"sv));
    EXPECT(other_window.tab_at(4)->url() == unreachable_url("b"sv));
    for (auto index : { 3, 4 }) {
        EXPECT(!other_window.tab_at(index)->is_loaded());
        EXPECT(other_window.tab_at(index)->session_key() == container);
    }
    EXPECT(QTest::qWaitFor([&] { return other_window.tab_at(0)->view().url() == unreachable_url("pinned"sv); }));
    EXPECT(!show_tabs_action(other_window));
}

TEST_CASE(v28_window_with_only_container_tabs_stays_open)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    // The page has not arrived yet when its tab is hidden.
    window.new_tab_from_url(unreachable_url("only"sv), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    window.close_tab_without_keeping_it(0);
    VERIFY(window.tab_count() == 1);

    window.hide_container_tabs(container.get<WebView::ContainerId>());
    EXPECT(window.isVisible());
    VERIFY(window.tab_count() == 1);
    EXPECT(window.current_tab()->session_key() == WebView::SessionKey { WebView::DefaultSession {} });

    window.show_hidden_container_tabs(container.get<WebView::ContainerId>());
    VERIFY(window.tab_count() == 2);
    EXPECT(window.tab_at(1)->url() == unreachable_url("only"sv));
}

TEST_CASE(v24_v28_shown_tabs_stay_in_a_container_that_the_site_is_not_assigned_to)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    auto& hub = HubConnection::the();
    WebView::SiteAssignment assignment { .host_key = "127.0.0.1:1"_string, .container = containers.first().id, .never_ask = false };
    hub.async_set_site_assignment(assignment.host_key, {}, assignment.container, false);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().site_assignments.contains_slow(assignment); }));

    // A tab hidden while it asks stands for the site that it asks about.
    auto id = containers.last().id;
    auto target = unreachable_url("asked"sv);
    window.new_tab_from_url(target, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    VERIFY(QTest::qWaitFor([&] { return window.current_tab()->title() == "Open in Container" && !window.view().is_loading(); }));
    window.hide_container_tabs(id);
    auto hidden_tabs = MUST(Application::hidden_container_tabs().tabs_of(id));
    VERIFY(hidden_tabs.size() == 1);
    EXPECT(hidden_tabs.first().url == target);

    window.show_hidden_container_tabs(id);
    VERIFY(window.tab_count() == 2);
    window.activate_tab(1);
    EXPECT(QTest::qWaitFor([&] { return window.view().url() == target && !window.view().is_loading(); }));
    EXPECT(session_in_hub(*window.current_tab()) == WebView::SessionKey { id });

    hub.async_remove_site_assignment(assignment.host_key, {});
    EXPECT(QTest::qWaitFor([&] { return !window.container_state().site_assignments.contains_slow(assignment); }));
}

TEST_CASE(v28_removed_container_takes_its_hidden_tabs_with_it)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& hub = HubConnection::the();
    auto count = window.container_state().containers.size();
    hub.async_create_container("Short & Lived"_string, WebView::ContainerColor::Red, WebView::ContainerIcon::Tree, false);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().containers.size() == count + 1; }));
    auto id = window.container_state().containers.last().id;

    window.create_deferred_tab(unreachable_url("gone"sv), BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    window.hide_container_tabs(id);
    auto* show = show_tabs_action(window);
    VERIFY(show);
    EXPECT(unescape_ampersands(show->text()) == "Show Hidden Short & Lived Tabs (1)");

    hub.async_remove_container(id);
    VERIFY(QTest::qWaitFor([&] { return window.container_state().containers.size() == count; }));
    EXPECT(MUST(Application::hidden_container_tabs().tabs_of(id)).is_empty());
    // The action of a menu that was open all along does nothing.
    show->trigger();
    EXPECT_EQ(window.tab_count(), 1);
}

TEST_CASE(v10_private_window_neither_hides_nor_shows_container_tabs)
{
    auto& regular = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(regular);
    auto id = container.get<WebView::ContainerId>();
    regular.create_deferred_tab(unreachable_url("regular"sv), BrowserWindow::TabLocation::end(), container);
    regular.hide_container_tabs(id);

    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    EXPECT(!hide_tabs_action(window, *window.current_tab()));
    window.hide_container_tabs(id);
    window.show_hidden_container_tabs(id);
    EXPECT_EQ(window.tab_count(), 1);
    EXPECT_EQ(MUST(Application::hidden_container_tabs().tabs_of(id)).size(), 1u);

    regular.show_hidden_container_tabs(id);
    EXPECT_EQ(regular.tab_count(), 2);
}

TEST_CASE(v28_hiding_loads_no_tab_that_is_about_to_close)
{
    // The tab that takes the place of the current one depends on which side has a neighbor, so both orders count.
    for (auto current_index : { 1, 2 }) {
        auto& window = Application::the().new_window({ URL::about_blank() });
        auto container = first_container(window);
        window.create_deferred_tab(unreachable_url("first"sv), BrowserWindow::TabLocation::end(), container);
        window.create_deferred_tab(unreachable_url("second"sv), BrowserWindow::TabLocation::end(), container);
        window.activate_tab(current_index);
        auto* waiting_tab = window.tab_at(3 - current_index);
        VERIFY(!waiting_tab->is_loaded());

        auto was_loaded = false;
        QObject observer;
        QObject::connect(waiting_tab, &Tab::loaded, &observer, [&] { was_loaded = true; });
        auto id = container.get<WebView::ContainerId>();
        window.hide_container_tabs(id);
        EXPECT(!was_loaded);
        EXPECT_EQ(window.tab_count(), 1);

        window.show_hidden_container_tabs(id);
        EXPECT_EQ(window.tab_count(), 3);
    }
}

static QAction* sort_tabs_action(BrowserWindow& window)
{
    auto* menu = file_container_menu(window);
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    for (auto* action : menu->actions()) {
        if (action->text() == "Sort Tabs by Container")
            return action;
    }
    return nullptr;
}

TEST_CASE(v29_tabs_are_sorted_by_container_with_the_pinned_ones_first)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto const containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    WebView::SessionKey const no_container { WebView::DefaultSession {} };
    WebView::SessionKey const first { containers[0].id };
    WebView::SessionKey const second { containers[1].id };
    auto add_tab = [](BrowserWindow& window, StringView path, WebView::SessionKey const& key) -> Tab* {
        return &window.create_deferred_tab(unreachable_url(path), BrowserWindow::TabLocation::end(), key);
    };
    auto* blank = window.tab_at(0);
    EXPECT(!sort_tabs_action(window));

    auto* second_a = add_tab(window, "second-a"sv, second);
    auto* first_a = add_tab(window, "first-a"sv, first);
    auto* default_a = add_tab(window, "default-a"sv, no_container);
    auto* second_b = add_tab(window, "second-b"sv, second);
    auto* first_b = add_tab(window, "first-b"sv, first);
    auto* pinned_second = add_tab(window, "pinned-second"sv, second);
    auto* pinned_first = add_tab(window, "pinned-first"sv, first);
    window.pin_tab(*pinned_second);
    window.pin_tab(*pinned_first);
    window.activate_tab(window.tab_index(second_a));

    auto& other_window = Application::the().new_window({ URL::about_blank() });
    auto* other_second = add_tab(other_window, "second"sv, second);
    auto* other_first = add_tab(other_window, "first"sv, first);

    auto* sort = sort_tabs_action(window);
    VERIFY(sort);
    sort->trigger();

    Array expected { pinned_first, pinned_second, blank, default_a, first_a, first_b, second_a, second_b };
    VERIFY(static_cast<size_t>(window.tab_count()) == expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(window.tab_at(static_cast<int>(i)), expected[i]);
    EXPECT_EQ(window.pinned_tab_count(), 2);
    EXPECT_EQ(window.current_tab(), second_a);
    EXPECT_EQ(window.tab_widget().current_index(), 6);
    for (auto* tab : { pinned_first, pinned_second, default_a, first_a, first_b, second_b })
        EXPECT(!tab->is_loaded());
    EXPECT(second_a->session_key() == second);
    EXPECT(!sort_tabs_action(window));

    EXPECT_EQ(other_window.tab_at(1), other_second);
    EXPECT_EQ(other_window.tab_at(2), other_first);
    EXPECT(sort_tabs_action(other_window));
}

static QAction* move_tabs_action(BrowserWindow& window, Tab& tab)
{
    auto* menu = tab.context_menu();
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    for (auto* action : menu->actions()) {
        if (action->isVisible() && action->text().startsWith("Move ") && action->text().endsWith(" Tabs to New Window"))
            return action;
    }
    return nullptr;
}

TEST_CASE(v30_container_tabs_move_live_to_a_new_window)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto const containers = window.container_state().containers;
    VERIFY(containers.size() >= 2);
    WebView::SessionKey const container { containers[0].id };
    auto add_tab = [](BrowserWindow& window, StringView path, WebView::SessionKey const& key) -> Tab* {
        return &window.create_deferred_tab(unreachable_url(path), BrowserWindow::TabLocation::end(), key);
    };
    auto* blank = window.tab_at(0);
    auto* a = add_tab(window, "a"sv, container);
    auto* other = add_tab(window, "other"sv, WebView::SessionKey { containers[1].id });
    auto* current = add_tab(window, "current"sv, container);
    auto* b = add_tab(window, "b"sv, container);
    auto* pinned_blank = add_tab(window, "pinned-default"sv, WebView::SessionKey { WebView::DefaultSession {} });
    auto* pinned = add_tab(window, "pinned"sv, container);
    window.pin_tab(*pinned_blank);
    window.pin_tab(*pinned);
    window.activate_tab(window.tab_index(current));
    auto view_id = current->view().view_id();

    auto& other_window = Application::the().new_window({ URL::about_blank() });
    auto* elsewhere = add_tab(other_window, "elsewhere"sv, container);
    auto closed_count = window.session().recently_closed_units(100).size();

    EXPECT(!move_tabs_action(window, *blank));
    auto* move = move_tabs_action(window, *a);
    VERIFY(move);
    EXPECT(unescape_ampersands(move->text()) == QString("Move %1 Tabs to New Window").arg(qstring_from_ak_string(containers[0].name)));
    auto& new_window = window_opened_by(*move);

    Array expected { pinned, a, current, b };
    VERIFY(static_cast<size_t>(new_window.tab_count()) == expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(new_window.tab_at(static_cast<int>(i)), expected[i]);
    EXPECT(new_window.isVisible());
    EXPECT_EQ(new_window.pinned_tab_count(), 1);
    EXPECT_EQ(new_window.current_tab(), current);
    EXPECT_EQ(new_window.tab_widget().current_index(), 2);
    EXPECT_EQ(current->view().view_id(), view_id);
    EXPECT(session_in_hub(*current) == container);
    for (auto* tab : { pinned, a, b })
        EXPECT(!tab->is_loaded());

    VERIFY(window.tab_count() == 3);
    EXPECT_EQ(window.tab_at(0), pinned_blank);
    EXPECT_EQ(window.tab_at(1), blank);
    EXPECT_EQ(window.tab_at(2), other);
    EXPECT_EQ(window.current_tab(), other);
    for (auto* changed_window : { &window, &new_window })
        EXPECT(changed_window->session().is_active_tab(*changed_window->current_tab()->session_tab_id()));
    EXPECT_EQ(other_window.tab_count(), 2);
    EXPECT_EQ(other_window.tab_at(1), elsewhere);
    EXPECT_EQ(window.session().recently_closed_units(100).size(), closed_count);

    // A tab that moved before it loaded loads in its new window, still in its container.
    new_window.activate_tab(1);
    EXPECT(a->is_loaded());
    EXPECT(session_in_hub(*a) == container);
    EXPECT(QTest::qWaitFor([&] { return a->view().url() == unreachable_url("a"sv); }));
    EXPECT_EQ(new_window.current_tab(), a);
    EXPECT_EQ(window.current_tab(), other);

    // Every tab of the new window is in the container, so a move would change nothing.
    EXPECT(!move_tabs_action(new_window, *a));
    auto window_count = browser_windows().size();
    new_window.move_container_tabs_to_new_window(*a);
    EXPECT_EQ(new_window.tab_count(), 4);
    EXPECT_EQ(browser_windows().size(), window_count);
}

TEST_CASE(v30_current_tab_that_stays_is_still_selected)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto* blank = window.tab_at(0);
    auto* first = &window.create_deferred_tab(unreachable_url("first"sv), BrowserWindow::TabLocation::end(), container);
    auto* second = &window.create_deferred_tab(unreachable_url("second"sv), BrowserWindow::TabLocation::end(), container);

    auto* move = move_tabs_action(window, *second);
    VERIFY(move);
    auto& new_window = window_opened_by(*move);
    EXPECT_EQ(window.tab_count(), 1);
    EXPECT_EQ(window.current_tab(), blank);
    VERIFY(new_window.tab_count() == 2);
    EXPECT_EQ(new_window.tab_at(0), first);
    EXPECT_EQ(new_window.tab_at(1), second);
    EXPECT_EQ(new_window.current_tab(), second);
    EXPECT(second->is_loaded());
    EXPECT(!first->is_loaded());
}

TEST_CASE(v30_moving_loads_no_tab_that_waits)
{
    // The tab that takes the place of the current one depends on which side has a neighbor, so both orders count.
    for (auto current_index : { 1, 2 }) {
        auto& window = Application::the().new_window({ URL::about_blank() });
        auto container = first_container(window);
        window.create_deferred_tab(unreachable_url("first"sv), BrowserWindow::TabLocation::end(), container);
        window.create_deferred_tab(unreachable_url("second"sv), BrowserWindow::TabLocation::end(), container);
        window.activate_tab(current_index);
        auto* waiting_tab = window.tab_at(3 - current_index);
        VERIFY(!waiting_tab->is_loaded());

        auto* move = move_tabs_action(window, *window.current_tab());
        VERIFY(move);
        auto& new_window = window_opened_by(*move);
        EXPECT_EQ(new_window.tab_index(waiting_tab), 2 - current_index);
        EXPECT(!waiting_tab->is_loaded());
        EXPECT_EQ(window.tab_count(), 1);
    }
}

static bool session_store_knows_the_current_tab(BrowserWindow& window)
{
    auto session_tab_id = window.current_tab()->session_tab_id();
    return session_tab_id.has_value() && window.session().is_active_tab(*session_tab_id);
}

TEST_CASE(v32_tab_moved_to_a_new_window_leaves_the_selection_of_both_windows_saved)
{
    // The tab that moves is selected in one case, and in the background in the other.
    for (int moved_index : { 1, 2 }) {
        auto& window = Application::the().new_window({ URL::about_blank() });
        window.open_new_tab();
        window.open_new_tab();
        VERIFY(window.tab_count() == 3);
        window.activate_tab(2);
        EXPECT(session_store_knows_the_current_tab(window));

        auto* moved = window.tab_at(moved_index);
        auto& new_window = window.detach_tab_to_new_window(moved_index, QPoint(200, 200));
        EXPECT_EQ(new_window.current_tab(), moved);
        EXPECT(session_store_knows_the_current_tab(new_window));
        EXPECT(window.current_tab() != window.tab_at(0));
        EXPECT(session_store_knows_the_current_tab(window));
    }
}

TEST_CASE(v32_tab_moved_to_a_window_with_tabs_leaves_the_selection_of_both_windows_saved)
{
    for (auto activate_tab : { Web::HTML::ActivateTab::Yes, Web::HTML::ActivateTab::No }) {
        auto& window = Application::the().new_window({ URL::about_blank() });
        window.open_new_tab();
        window.open_new_tab();
        window.activate_tab(2);
        auto& target = Application::the().new_window({ URL::about_blank() });
        target.open_new_tab();
        auto* selected_in_target = target.current_tab();

        auto* moved = window.tab_at(2);
        window.move_tab_to_window(2, target, 1, activate_tab);
        EXPECT_EQ(target.current_tab(), activate_tab == Web::HTML::ActivateTab::Yes ? moved : selected_in_target);
        EXPECT(session_store_knows_the_current_tab(target));
        EXPECT(session_store_knows_the_current_tab(window));
    }
}

TEST_CASE(v10_private_window_does_not_move_container_tabs)
{
    auto& window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    window.open_new_tab();
    auto window_count = browser_windows().size();
    EXPECT(!move_tabs_action(window, *window.current_tab()));
    window.move_container_tabs_to_new_window(*window.current_tab());
    EXPECT_EQ(window.tab_count(), 2);
    EXPECT_EQ(browser_windows().size(), window_count);
}

static bool is_listed(WebView::ContainerId const& id)
{
    return RemoteContainers::the().container_for(id).has_value();
}

static WebView::ContainerId create_temporary_container()
{
    auto container = HubConnection::the().create_temporary_container();
    VERIFY(container.has_value());
    VERIFY(QTest::qWaitFor([&] { return is_listed(container->id); }));
    return container->id;
}

static Tab& add_tab(BrowserWindow& window, WebView::ContainerId const& id)
{
    return window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
}

static void close_tab_and_wait(BrowserWindow& window, Tab& tab)
{
    QPointer<Tab> closed = &tab;
    window.close_tab_without_keeping_it(window.tab_index(&tab));
    VERIFY(QTest::qWaitFor([&] { return !closed; }));
}

static void close_window_and_wait(BrowserWindow& window)
{
    QPointer<BrowserWindow> closed = &window;
    // NB: Another test may have hidden the window. One that is closing is hidden too, and must not be closed again.
    window.show();
    VERIFY(QTest::qWaitFor([&] {
        // NB: A page that starts to load while the window asks its pages whether they may close calls the close off.
        if (closed && closed->isVisible())
            closed->close();
        return !closed;
    }));
}

// Whether the container is still there after the UI looked at what uses it and the Hub answered what the UI asked.
static bool is_kept(WebView::ContainerId const& id)
{
    // NB: What was queued before this runs first, and the Hub answers in order, so nothing is waited for by time.
    auto checks_are_done = false;
    QTimer::singleShot(0, qApp, [&] { checks_are_done = true; });
    VERIFY(QTest::qWaitFor([&] { return checks_are_done; }));
    auto state = HubConnection::the().container_state();
    return any_of(state.containers(), [&](auto const& container) { return container.id == id; });
}

static bool is_removed(WebView::ContainerId const& id)
{
    return QTest::qWaitFor([&] { return !is_listed(id); });
}

// A container that no other test has tabs in.
static WebView::ContainerId create_container(StringView name)
{
    auto find = [&] { return RemoteContainers::the().state_for(WebView::IsPrivate::No).containers.first_matching([&](auto const& container) { return container.name == name; }); };
    VERIFY(!find().has_value());
    HubConnection::the().async_create_container(MUST(String::from_utf8(name)), WebView::ContainerColor::Red, WebView::ContainerIcon::Briefcase, false);
    VERIFY(QTest::qWaitFor([&] { return find().has_value(); }));
    return find()->id;
}

// What the Hub answers once the change that is asked of it has ended: the error, if there is one.
static Optional<String> answer_of_hub(Function<void(WebView::ContainerId const&, Optional<String> const&, bool)>& on_answer, WebView::ContainerId const& id, Function<void()> ask)
{
    Optional<Optional<String>> answer;
    on_answer = [&](auto const& answered_id, auto const& error, bool is_deferred) {
        if (answered_id == id)
            answer = is_deferred ? Optional<String> { "It is deferred"_string } : error;
    };
    ask();
    VERIFY(QTest::qWaitFor([&] { return answer.has_value(); }, 30000));
    on_answer = nullptr;
    return answer.release_value();
}

static Optional<String> clear_and_wait(WebView::ContainerId const& id)
{
    auto& hub = HubConnection::the();
    return answer_of_hub(hub.on_container_data_cleared, id, [&] { hub.async_clear_container_data(id); });
}

static Optional<String> remove_and_wait(WebView::ContainerId const& id)
{
    auto& hub = HubConnection::the();
    return answer_of_hub(hub.on_container_removed, id, [&] { hub.async_remove_container(id); });
}

// NB: A clear has ended when this returns, with its data cleared, so that the container can be changed again.
static void remove_or_clear(WebView::ContainerId const& id, bool removes)
{
    if (removes)
        HubConnection::the().async_remove_container(id);
    else
        EXPECT_EQ(clear_and_wait(id), Optional<String> {});
}

TEST_CASE(v9_v15_unloaded_tabs_close_with_their_container)
{
    auto containers = RemoteContainers::the().state_for(WebView::IsPrivate::No).containers;
    VERIFY(containers.size() >= 2);
    WebView::SessionKey const kept_container { containers[1].id };

    for (auto removes : { false, true }) {
        auto id = create_container("Closing"sv);
        WebView::SessionKey const container { id };
        auto loaded_count = 0;
        auto add_unloaded_tab = [&](BrowserWindow& window, WebView::SessionKey const& key) -> Tab& {
            auto& tab = window.create_deferred_tab(unreachable_url("unloaded"sv), BrowserWindow::TabLocation::end(), key);
            VERIFY(!tab.is_loaded());
            QObject::connect(&tab, &Tab::loaded, [&] { ++loaded_count; });
            return tab;
        };
        auto& window = Application::the().new_window({ URL::about_blank() });

        // The Hub has no view of the container here.
        add_unloaded_tab(window, container);
        QPointer<Tab> kept_tab = &add_unloaded_tab(window, kept_container);
        if (!removes) {
            remove_or_clear(id, false);
            EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
            add_unloaded_tab(window, container);
        }

        // A window with nothing but tabs of the container closes with them, and loads none before that.
        QPointer<BrowserWindow> only_container = &Application::the().new_window({ URL::about_blank() });
        only_container->new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
        close_tab_and_wait(*only_container, *only_container->tab_at(0));
        add_unloaded_tab(*only_container, container);
        add_unloaded_tab(*only_container, container);

        remove_or_clear(id, removes);
        EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 2 && !only_container; }));
        EXPECT(kept_tab && window.tab_index(kept_tab) == 1);
        EXPECT_EQ(loaded_count, 0);
        if (removes)
            EXPECT(is_removed(id));

        // A tab of a container that is gone could not load again, so it is not kept for reopening.
        auto* reopened = Application::the().reopen_recently_closed_tab(&window);
        EXPECT((reopened && reopened->session_key() == container) == !removes);
        if (!removes) {
            remove_or_clear(id, true);
            VERIFY(is_removed(id));
        }
        for (auto* other_window : browser_windows())
            close_window_and_wait(*other_window);
    }
}

TEST_CASE(v15_unloaded_tab_that_is_reopened_after_the_clearing_has_lost_its_session_storage)
{
    Test::PageServer server { [](StringView) {
        return Test::PageResponse { .body = "<!DOCTYPE html><script>document.title = sessionStorage.marker ?? 'none'; sessionStorage.marker = 'kept'</script>"sv };
    } };
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_container("Reopened"sv);
    WebView::SessionKey const container { id };
    window.new_tab_from_url(server.url("127.0.0.1"sv, "/"sv), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    auto shows = [&](QString const& title) {
        return QTest::qWaitFor([&] { return window.tab_count() == 2 && window.tab_at(1)->is_loaded() && window.tab_at(1)->title() == title && !window.tab_at(1)->view().is_loading(); });
    };
    auto unload = [&] {
        window.activate_tab(0);
        window.tab_at(1)->view().unload_by_user();
        VERIFY(QTest::qWaitFor([&] { return !window.tab_at(1)->is_loaded(); }));
    };
    VERIFY(shows("none"));
    unload();
    window.activate_tab(1);
    VERIFY(shows("kept"));
    unload();

    remove_or_clear(id, false);
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
    auto* reopened = Application::the().reopen_recently_closed_tab(&window);
    VERIFY(reopened);
    EXPECT(reopened->session_key() == container);
    EXPECT(shows("none"));
    remove_or_clear(id, true);
    EXPECT(is_removed(id));
}

// What a page kept with its history entries is in the UI's session store, where a clear of the Hub does not reach.
TEST_CASE(v15_tab_that_is_reopened_after_the_clearing_has_lost_its_history_state)
{
    Test::PageServer server { [](StringView) {
        return Test::PageResponse { .body = "<!DOCTYPE html><script>document.title = (history.state ?? 'none') + ' ' + (window.name || 'none'); history.replaceState('kept', ''); window.name = 'kept'</script>"sv };
    } };
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_container("History"sv);
    WebView::SessionKey const container { id };
    auto shows = [&](QString const& title) {
        return QTest::qWaitFor([&] { return window.tab_count() == 2 && window.tab_at(1)->is_loaded() && window.tab_at(1)->title() == title && !window.tab_at(1)->view().is_loading(); });
    };
    auto close_and_keep = [&] {
        QPointer<Tab> closed = window.tab_at(1);
        VERIFY(window.close_tab(1, SessionStore::KeepForReopening::Yes));
        VERIFY(QTest::qWaitFor([&] { return !closed; }));
    };
    auto reopen = [&] {
        auto* reopened = Application::the().reopen_recently_closed_tab(&window);
        VERIFY(reopened && reopened->session_key() == container);
    };

    // The tab is closed by the clear, then before it.
    for (auto closes_before_the_clear : { false, true }) {
        window.new_tab_from_url(server.url("127.0.0.1"sv, "/"sv), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
        VERIFY(shows("none none"));
        // A tab that is closed and reopened has its state and the name of its window, or this would show nothing.
        close_and_keep();
        reopen();
        VERIFY(shows("kept kept"));
        if (closes_before_the_clear)
            close_and_keep();

        EXPECT_EQ(clear_and_wait(id), Optional<String> {});
        EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
        reopen();
        EXPECT(shows("none none"));
        close_tab_and_wait(window, *window.tab_at(1));
    }
    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
}

TEST_CASE(v9_removal_that_the_user_refuses_for_a_download_closes_no_tab)
{
    auto id = create_container("Refused"sv);
    WebView::SessionKey const container { id };
    QPointer<BrowserWindow> window = &Application::the().new_window({ URL::about_blank() });
    window->new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), container);
    close_tab_and_wait(*window, *window->tab_at(0));
    QPointer<Tab> unloaded = &window->create_deferred_tab(unreachable_url("unloaded"sv), BrowserWindow::TabLocation::end(), container);

    // The window has nothing but tabs of the container, so it would close with them, and end the download.
    {
        DownloadInLastWindow download { *window };
        EXPECT(remove_and_wait(id).has_value());
        EXPECT_EQ(download.questions(), 1);
        EXPECT(window && window->tab_count() == 2);
        EXPECT(unloaded && !unloaded->is_loaded());
        EXPECT(is_listed(id));
    }
    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

// The Hub lists the tabs a moment before the UI closes them. One that loads meanwhile has a view that was not listed.
TEST_CASE(v9_v15_container_is_neither_removed_nor_cleared_while_its_window_asks_about_a_download)
{
    auto id = create_container("Asking"sv);
    QPointer<BrowserWindow> window = &Application::the().new_window({ URL::about_blank() });
    QPointer<Tab> tab = &add_tab(*window, id);
    close_tab_and_wait(*window, *window->tab_at(0));
    VERIFY(QTest::qWaitFor([&] { return !tab->view().is_loading(); }));

    {
        DownloadInLastWindow download { *window };
        Optional<String> clear_error;
        Optional<String> removal_error;
        auto was_asked = false;
        // NB: The window has not decided until this returns, also if the question was answered meanwhile.
        QTimer while_asking;
        QObject::connect(&while_asking, &QTimer::timeout, [&] {
            if (was_asked || !window || !window->is_deciding_on_downloads())
                return;
            was_asked = true;
            clear_error = clear_and_wait(id);
            removal_error = remove_and_wait(id);
        });
        while_asking.start(0);
        window->close();
        VERIFY(QTest::qWaitFor([&] { return was_asked && (!window || !window->is_deciding_on_downloads()); }, 30000));

        EXPECT(clear_error.has_value());
        EXPECT(removal_error.has_value());
        VERIFY(window);
        EXPECT_EQ(window->tab_count(), 1);
        EXPECT(tab);
        EXPECT(is_listed(id));
        // Only the closing of the window asked.
        EXPECT_EQ(download.questions(), 1);
    }
    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
    EXPECT(QTest::qWaitFor([&] { return !window; }));
}

TEST_CASE(v5_v10_container_tab_that_an_extension_moves_between_windows_keeps_its_session)
{
    auto id = create_container("Moving"sv);
    WebView::SessionKey const container { id };
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto& target = Application::the().new_window({ URL::about_blank() });
    auto& private_window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    QPointer<Tab> tab = &add_tab(window, id);
    auto view_id = tab->view().view_id();
    auto expect_tab_in = [&](BrowserWindow& expected) {
        VERIFY(tab);
        EXPECT(expected.tab_index(tab) >= 0);
        EXPECT_EQ(tab->view().view_id(), view_id);
        EXPECT(tab->session_key() == container);
        EXPECT(session_in_hub(*tab) == container);
    };
    auto move_to = [&](BrowserWindow& to) {
        WebView::WindowRequest request;
        request.kind = WebView::WindowRequest::Kind::MoveTabs;
        request.moves.append({ view_id, to.hub_window_key(), 0 });
        return do_window_request(request);
    };

    EXPECT(!move_to(target).has_value());
    expect_tab_in(target);
    EXPECT(move_to(private_window).has_value());
    expect_tab_in(target);

    WebView::WindowRequest open;
    open.kind = WebView::WindowRequest::Kind::OpenWindow;
    open.view_id = view_id;
    open.is_private = true;
    EXPECT(do_window_request(open).has_value());
    expect_tab_in(target);
    open.is_private = false;
    EXPECT(!do_window_request(open).has_value());
    auto* new_window = as_if<BrowserWindow>(tab->window());
    VERIFY(new_window && new_window != &target);
    expect_tab_in(*new_window);
    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
}

TEST_CASE(v9_v15_tab_that_has_loaded_since_the_hub_listed_it_keeps_every_tab_open)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_container("Loaded since"sv);
    WebView::SessionKey const container { id };
    QPointer<Tab> listed = &window.create_deferred_tab(unreachable_url("listed"sv), BrowserWindow::TabLocation::end(), container);
    QPointer<Tab> other = &window.create_deferred_tab(unreachable_url("other"sv), BrowserWindow::TabLocation::end(), container);

    // NB: The Hub hears of the removal first, and so lists both tabs as waiting to load.
    auto& hub = HubConnection::the();
    auto error = answer_of_hub(hub.on_container_removed, id, [&] {
        hub.async_remove_container(id);
        window.activate_tab(window.tab_index(listed));
    });
    EXPECT(error.has_value());
    EXPECT(listed && listed->is_loaded());
    EXPECT(other && !other->is_loaded());
    EXPECT_EQ(window.tab_count(), 3);
    EXPECT(is_listed(id));

    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 1; }));
}

TEST_CASE(v9_v15_containers_page_counts_unloaded_tabs)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_container("Counted"sv);
    WebView::SessionKey const container { id };
    auto& page = window.new_tab_from_url(URL::Parser::basic_parse("about:containers"sv).release_value(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
    auto run = [&](StringView script) {
        page.view().load(URL::Parser::basic_parse(MUST(String::formatted("javascript:void {}", script))).release_value());
    };
    VERIFY(QTest::qWaitFor([&] { return page.view().url().serialize() == "about:containers"sv && !page.view().is_loading(); }));

    window.new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end(), container);
    window.create_deferred_tab(unreachable_url("one"sv), BrowserWindow::TabLocation::end(), container);
    window.create_deferred_tab(unreachable_url("two"sv), BrowserWindow::TabLocation::end(), container);
    // NB: The page lists the containers a moment after it has loaded.
    run(MUST(String::formatted("setInterval(() => {{ const clear = document.querySelector('[data-id=\"{}\"] .clear'); if (clear && !window.clicked) {{ window.clicked = true; clear.click(); }} document.title = document.querySelector('%23result').textContent || document.querySelector('%23tab-count').textContent; }}, 10)", id)));
    EXPECT(QTest::qWaitFor([&] { return page.title() == "This will close 3 open tabs in this container."; }));
    // The UI hears of a clear that the page asked for.
    auto ui_heard_of_the_clear = false;
    HubConnection::the().on_container_data_cleared = [&](auto const& cleared_id, auto const& error, bool) { ui_heard_of_the_clear = cleared_id == id && !error.has_value(); };
    run("document.querySelector('%23confirm-action').click()"sv);
    EXPECT(QTest::qWaitFor([&] { return window.tab_count() == 2; }));
    EXPECT(QTest::qWaitFor([&] { return page.title() == QString::fromUtf8("Cleared data for “Counted”."); }, 30000));
    EXPECT(ui_heard_of_the_clear);
    HubConnection::the().on_container_data_cleared = nullptr;
    remove_or_clear(id, true);
    EXPECT(is_removed(id));
}

// The session store hides the closed tabs of a container that is not listed. One that is gone must not stay stored.
TEST_CASE(v9_v18_closed_tabs_of_a_container_are_deleted_when_it_is_gone_and_kept_while_it_is_not_known)
{
    Test::PageServer server { [](StringView) {
        return Test::PageResponse { .body = "<!DOCTYPE html><title>page</title>"sv };
    } };
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_container("Closed earlier"sv);
    window.new_tab_from_url(server.url("127.0.0.1"sv, "/"sv), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    VERIFY(QTest::qWaitFor([&] { return window.tab_count() == 2 && window.tab_at(1)->is_loaded() && window.tab_at(1)->title() == "page" && !window.tab_at(1)->view().is_loading(); }));
    QPointer<Tab> closed = window.tab_at(1);
    VERIFY(window.close_tab(1, SessionStore::KeepForReopening::Yes));
    VERIFY(QTest::qWaitFor([&] { return !closed; }));
    auto has_closed_tab_of_the_container = [&] {
        return any_of(window.session().recently_closed_units(100), [&](auto const& unit) { return unit.container_id == Optional<WebView::ContainerId> { id }; });
    };
    VERIFY(has_closed_tab_of_the_container());

    // NB: The UI hears of the containers as the Hub would tell it, and then of all of them again, which shows a tab
    //     that was only hidden.
    auto state = window.container_state();
    auto other_containers = state.containers;
    other_containers.remove_all_matching([&](auto const& container) { return container.id == id; });
    auto hear_of = [&](bool is_read_only) {
        RemoteContainers::the().set_state(other_containers, state.site_assignments, is_read_only);
        RemoteContainers::the().set_state(state.containers, state.site_assignments, false);
    };
    hear_of(true);
    EXPECT(has_closed_tab_of_the_container());
    hear_of(false);
    EXPECT(!has_closed_tab_of_the_container());

    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
}

// NB: A container is on that list only after a start has cleared it, which no test of the UI gets to.
TEST_CASE(v15_hub_takes_the_answer_that_pending_page_state_was_dropped)
{
    auto id = create_container("Page state dropped"sv);
    auto& hub = HubConnection::the();
    EXPECT(hub.container_state().pending_page_state().is_empty());
    hub.async_did_drop_pending_page_state(id);
    // The Hub answers in order, so it has taken the message by now.
    EXPECT(hub.container_state().pending_page_state().is_empty());
    EXPECT(is_listed(id));
    EXPECT_EQ(remove_and_wait(id), Optional<String> {});
}

TEST_CASE(v34_temporary_container_goes_with_its_last_tab)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto other_id = create_temporary_container();
    auto& first = add_tab(window, id);
    auto& second = add_tab(window, id);

    close_tab_and_wait(window, first);
    EXPECT(is_kept(id));
    close_tab_and_wait(window, second);
    EXPECT(is_removed(id));

    // A container that has had no tab yet waits for its first one.
    EXPECT(is_kept(other_id));
    close_tab_and_wait(window, add_tab(window, other_id));
    EXPECT(is_removed(other_id));
}

TEST_CASE(v34_ordinary_container_outlives_its_last_tab)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = first_container(window).get<WebView::ContainerId>();
    close_tab_and_wait(window, add_tab(window, id));
    EXPECT(is_kept(id));
}

TEST_CASE(v34_tab_that_has_not_loaded_keeps_its_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto& waiting = window.create_deferred_tab(unreachable_url("waiting"sv), BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    auto& loaded = add_tab(window, id);
    // NB: Closing the current tab would select its neighbor, which loads it.
    window.activate_tab(0);
    close_tab_and_wait(window, loaded);
    EXPECT(!waiting.is_loaded());
    EXPECT(is_kept(id));
    close_tab_and_wait(window, waiting);
    EXPECT(is_removed(id));
}

TEST_CASE(v34_hidden_tabs_keep_their_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    QPointer<Tab> tab = &window.create_deferred_tab(unreachable_url("hidden"sv), BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    window.hide_container_tabs(id);
    VERIFY(QTest::qWaitFor([&] { return !tab; }));
    EXPECT(is_kept(id));

    window.show_hidden_container_tabs(id);
    VERIFY(window.tab_count() == 2);
    EXPECT(is_kept(id));
    close_tab_and_wait(window, *window.tab_at(1));
    EXPECT(is_removed(id));
}

TEST_CASE(v34_tab_that_moves_to_another_window_keeps_its_container)
{
    auto& target = Application::the().new_window({ URL::about_blank() });
    QPointer<BrowserWindow> window = &Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto& tab = add_tab(*window, id);
    close_tab_and_wait(*window, *window->tab_at(0));

    window->move_tab_to_window(0, target, 1);
    EXPECT(QTest::qWaitFor([&] { return !window; }));
    EXPECT(is_kept(id));
    VERIFY(target.tab_index(&tab) == 1);

    close_tab_and_wait(target, tab);
    EXPECT(is_removed(id));
}

TEST_CASE(v34_reopening_the_only_tab_in_another_container_removes_the_first)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto& tab = window.create_deferred_tab(unreachable_url("moved"sv), BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    auto other_container = first_container(window);
    window.reopen_tab_in_session(tab, other_container);
    EXPECT(is_removed(id));
    VERIFY(window.tab_count() == 2);
    EXPECT(window.tab_at(1)->session_key() == other_container);
}

TEST_CASE(v34_closing_a_window_removes_the_containers_that_only_it_used)
{
    auto& other_window = Application::the().new_window({ URL::about_blank() });
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto shared_id = create_temporary_container();
    add_tab(window, id);
    add_tab(window, id);
    add_tab(window, shared_id);
    auto& kept_tab = add_tab(other_window, shared_id);

    close_window_and_wait(window);
    EXPECT(is_removed(id));
    EXPECT(is_kept(shared_id));
    close_tab_and_wait(other_window, kept_tab);
    EXPECT(is_removed(shared_id));
}

static void close_all_ordinary_windows()
{
    for (auto* window : browser_windows()) {
        if (window->is_private() == WebView::IsPrivate::No)
            close_window_and_wait(*window);
    }
}

TEST_CASE(v34_last_ordinary_window_keeps_its_containers_until_another_opens)
{
    // NB: A private window keeps the browser running, but it does not count as another window.
    auto& private_window = Application::the().new_window({ URL::about_blank() }, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes);
    close_all_ordinary_windows();

    // The window closes with its tabs, or because its only tab does.
    for (auto closes_tab : { false, true }) {
        QPointer<BrowserWindow> window = &Application::the().new_window({ URL::about_blank() });
        auto id = create_temporary_container();
        auto& tab = add_tab(*window, id);
        close_tab_and_wait(*window, *window->tab_at(0));
        if (closes_tab) {
            window->close_tab_without_keeping_it(window->tab_index(&tab));
            VERIFY(QTest::qWaitFor([&] { return !window; }));
        } else {
            close_window_and_wait(*window);
        }
        EXPECT(is_kept(id));

        Application::the().new_window({ URL::about_blank() });
        EXPECT(is_removed(id));
        close_all_ordinary_windows();
    }
    private_window.close();
}

// A view that no tab shows. Only the Hub knows of it, as it does of the container of a download.
static u64 create_view_without_tab(WebView::ContainerId const& id)
{
    auto view_id = HubConnection::the().create_view({
                                                        .session_key = WebView::SessionKey { id },
                                                        .device_pixel_ratio = 1,
                                                        .maximum_frames_per_second = 60,
                                                        .display_id = {},
                                                        .high_dynamic_range_headroom = {},
                                                        .system_theme = {},
                                                        .screen_rects = {},
                                                        .owner_view_id = {},
                                                        .page_host_id = {},
                                                        .websites_prefer_dark = false,
                                                        .is_tab = false,
                                                    })
                       .view_id();
    VERIFY(view_id != 0);
    return view_id;
}

TEST_CASE(v34_view_that_outlives_its_tab_frees_the_container_when_it_goes)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto& tab = add_tab(window, id);
    auto* view = new WebContentView(&window, create_view_without_tab(id));
    close_tab_and_wait(window, tab);
    EXPECT(is_kept(id));
    delete view;
    EXPECT(is_removed(id));
}

TEST_CASE(v34_container_that_the_hub_keeps_is_tried_again_when_a_download_ends)
{
    for (auto is_removed_from_list : { false, true }) {
        auto& window = Application::the().new_window({ URL::about_blank() });
        auto id = create_temporary_container();
        auto& tab = add_tab(window, id);
        auto& hub = HubConnection::the();
        auto view_id = create_view_without_tab(id);
        close_tab_and_wait(window, tab);
        EXPECT(is_kept(id));

        hub.async_destroy_view(view_id);
        Hub::DownloadState download;
        download.id = NumericLimits<u64>::max();
        download.status = WebView::FileDownloader::DownloadStatus::InProgress;
        RemoteDownloads::the().did_add(download);
        RemoteDownloads::the().did_update(download);
        EXPECT(is_kept(id));

        if (!is_removed_from_list) {
            download.status = WebView::FileDownloader::DownloadStatus::Completed;
            RemoteDownloads::the().did_update(download);
            EXPECT(is_removed(id));
        }
        RemoteDownloads::the().did_remove(download.id, WebView::IsPrivate::No);
        EXPECT(is_removed(id));
    }
}

TEST_CASE(v34_pending_download_keeps_its_container_until_it_ends)
{
    auto file_was_requested = false;
    Test::PageServer server { [&](StringView path) {
        if (path != "/file"sv)
            return Test::PageResponse { .body = "<!DOCTYPE html><title>loaded</title><a href='/file' download>File</a>"sv };
        file_was_requested = true;
        // NB: Such a response makes no download, so the UI never lists one.
        return Test::PageResponse { .status = "204 No Content"sv, .hold = true };
    } };
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto id = create_temporary_container();
    auto& tab = window.new_tab_from_url(server.url("127.0.0.1"sv, "/"sv), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end(), WebView::SessionKey { id });
    VERIFY(QTest::qWaitFor([&] { return tab.title() == "loaded" && !tab.view().is_loading(); }));
    tab.view().load(URL::Parser::basic_parse("javascript:void document.querySelector('a').click()"sv).release_value());
    VERIFY(QTest::qWaitFor([&] { return file_was_requested; }));

    close_tab_and_wait(window, tab);
    EXPECT(is_kept(id));
    EXPECT(!server.held_requests_were_cancelled());
    server.send_held_responses();
    EXPECT(is_removed(id));
}

TEST_CASE(v21_quit_warning_counts_a_resumable_download_of_a_container)
{
    Hub::DownloadState download;
    download.id = NumericLimits<u64>::max();
    download.status = WebView::FileDownloader::DownloadStatus::InProgress;
    download.can_resume = true;
    RemoteDownloads::the().did_add(download);
    EXPECT(!RemoteDownloads::the().has_unresumable_downloads());

    download.container_id = RemoteContainers::the().state_for(WebView::IsPrivate::No).containers[0].id;
    RemoteDownloads::the().did_update(download);
    EXPECT(RemoteDownloads::the().has_unresumable_downloads());
    RemoteDownloads::the().did_remove(download.id, WebView::IsPrivate::No);
}

TEST_CASE(container_shortcuts_are_not_free_for_extensions)
{
    auto shortcuts = BrowserWindow::window_shortcuts();
    for (auto key : CONTAINER_SHORTCUT_KEYS)
        EXPECT(shortcuts.contains(QKeySequence(Qt::ControlModifier | Qt::ShiftModifier | key)));
}

TEST_CASE(v34_start_removes_temporary_containers_that_nothing_uses)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto unused_id = create_temporary_container();
    auto waiting_id = create_temporary_container();
    auto hidden_id = create_temporary_container();
    auto ordinary_id = first_container(window).get<WebView::ContainerId>();
    auto& waiting = window.create_deferred_tab(unreachable_url("restored"sv), BrowserWindow::TabLocation::end(), WebView::SessionKey { waiting_id });
    MUST(Application::hidden_container_tabs().add(hidden_id, { { { .url = unreachable_url("hidden"sv) } } }));
    auto& temporary_containers = TemporaryContainers::the();

    // A session store that keeps nothing does not know the tabs of the last run.
    temporary_containers.remove_unused_after_start(*SessionStore::create());
    EXPECT(is_kept(unused_id));

    // After a crash, the user may still restore them.
    auto database = MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
    MUST(SessionStore::migrate_schema(database));
    (void)MUST(SessionStore::create(database));
    auto store_after_crash = MUST(SessionStore::create(database));
    VERIFY(store_after_crash->is_persistent() && store_after_crash->consecutive_unclean_exits() == 1);
    temporary_containers.remove_unused_after_start(*store_after_crash);
    EXPECT(is_kept(unused_id));

    temporary_containers.remove_unused_after_start(Application::session_store(WebView::IsPrivate::No));
    EXPECT(is_removed(unused_id));
    for (auto const& id : { waiting_id, hidden_id, ordinary_id })
        EXPECT(is_kept(id));

    window.show_hidden_container_tabs(hidden_id);
    close_tab_and_wait(window, *window.tab_at(2));
    close_tab_and_wait(window, waiting);
    EXPECT(is_removed(hidden_id));
    EXPECT(is_removed(waiting_id));
}

static QAction& new_temporary_container_action(BrowserWindow& window)
{
    auto* menu = file_container_menu(window);
    VERIFY(menu);
    menu->popup(window.mapToGlobal(QPoint {}));
    menu->hide();
    return action_with_text(*menu, "New Temporary Container");
}

TEST_CASE(v34_menu_opens_one_tab_in_a_new_temporary_container)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto containers = window.container_state().containers;
    auto& action = new_temporary_container_action(window);
    EXPECT(action.isEnabled());
    EXPECT_EQ(file_container_menu(window)->actions().indexOf(&action), static_cast<qsizetype>(containers.size()));
    action.trigger();

    VERIFY(window.container_state().containers.size() == containers.size() + 1);
    auto container = window.container_state().containers.last();
    EXPECT(container.is_temporary);
    EXPECT(!containers.contains([&](auto const& other) { return other.id == container.id; }));
    VERIFY(window.tab_count() == 2);
    auto& tab = *window.current_tab();
    EXPECT(tab.session_key() == WebView::SessionKey { container.id });
    EXPECT(session_in_hub(tab) == WebView::SessionKey { container.id });
    auto* label = tab.location_edit().findChild<QLabel*>("LadybirdLocationContainer");
    VERIFY(label);
    EXPECT(label->isVisible());
    EXPECT(label->text() == qstring_from_ak_string(container.name));

    close_tab_and_wait(window, tab);
    EXPECT(is_removed(container.id));
}

TEST_CASE(v34_read_only_containers_disable_the_menu_item)
{
    auto& window = Application::the().new_window({ URL::about_blank() });
    auto state = window.container_state();
    RemoteContainers::the().set_state(state.containers, state.site_assignments, true);
    EXPECT(!new_temporary_container_action(window).isEnabled());
    RemoteContainers::the().set_state(state.containers, state.site_assignments, false);
    EXPECT(new_temporary_container_action(window).isEnabled());
}

TEST_CASE(v28_new_tab_page_of_an_extension_is_not_hidden)
{
    auto original = Application::settings().new_tab_page_url();
    ScopeGuard restore([&] { set_new_tab_page(original); });
    set_new_tab_page(URL::about_newtab());

    auto& window = Application::the().new_window({ URL::about_blank() });
    auto container = first_container(window);
    auto id = container.get<WebView::ContainerId>();
    window.open_new_tab(BrowserWindow::TabLocation::end(), container);
    VERIFY(QTest::qWaitFor([&] { return window.current_tab()->title() == "Extension new tab"; }));
    EXPECT(session_in_hub(*window.current_tab()) == container);
    window.create_deferred_tab(unreachable_url("kept"sv), BrowserWindow::TabLocation::end(), container);

    window.hide_container_tabs(id);
    EXPECT_EQ(window.tab_count(), 1);
    auto hidden_tabs = MUST(Application::hidden_container_tabs().tabs_of(id));
    VERIFY(hidden_tabs.size() == 1);
    EXPECT(hidden_tabs.first().url == unreachable_url("kept"sv));
    MUST(Application::hidden_container_tabs().remove_tabs_of(id));
}
