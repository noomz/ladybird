/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/kmalloc.h>
#include <LibWebView/Container.h>

#include <QColor>
#include <QIcon>
#include <QLabel>

class QPainter;
class QWidget;

namespace Ladybird {

QColor container_color(WebView::ContainerColor, QWidget const&);
QIcon container_icon(WebView::ContainerIcon, QColor const&);
void paint_container_line(QPainter&, QRectF const&, QColor const&, bool is_vertical);

class ContainerLabel final : public QLabel {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ContainerLabel(QWidget*);
    void set_container(WebView::Container const&);
    void update_appearance();
    void fit_to_width(int);
    int width_beyond_icon() const;

    Function<void()> on_click;

private:
    virtual void enterEvent(QEnterEvent*) override;
    virtual void leaveEvent(QEvent*) override;
    virtual void mousePressEvent(QMouseEvent*) override;
    virtual void mouseReleaseEvent(QMouseEvent*) override;
    virtual void paintEvent(QPaintEvent*) override;

    WebView::ContainerColor m_color { WebView::ContainerColor::Blue };
    WebView::ContainerIcon m_icon { WebView::ContainerIcon::Fingerprint };
    QIcon m_image;
};

}
