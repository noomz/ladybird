/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/WebUI.h>

namespace WebView {

class ContainersUI final : public WebUI {
    WEB_UI(ContainersUI);

public:
    virtual ~ContainersUI() override;

    static void containers_changed();

private:
    virtual void register_interfaces() override;

    void load_containers();
};

}
