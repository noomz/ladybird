/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/WebUI.h>

namespace WebView {

// Only about:container-confirm can answer: the UI process assigns it a WebUI process shared with no web page.
class ContainerConfirmUI final : public WebUI {
    WEB_UI(ContainerConfirmUI);

private:
    virtual void register_interfaces() override;

    ViewImplementation* view() const;

    void load_confirmation();
    void answer(JsonValue const&);
};

}
