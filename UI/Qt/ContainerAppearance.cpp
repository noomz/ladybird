/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ContainerAppearance.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QMouseEvent>
#include <QPainter>

namespace Ladybird {

QColor container_color(WebView::ContainerColor color, QWidget const& widget)
{
    auto dark = Theme::is_dark(widget);
    switch (color) {
    case WebView::ContainerColor::Blue:
        return dark ? QColor(0x70b7ff) : QColor(0x0866c6);
    case WebView::ContainerColor::Turquoise:
        return dark ? QColor(0x51d6cd) : QColor(0x007974);
    case WebView::ContainerColor::Green:
        return dark ? QColor(0x82d876) : QColor(0x287a29);
    case WebView::ContainerColor::Yellow:
        return dark ? QColor(0xffdc5c) : QColor(0x987400);
    case WebView::ContainerColor::Orange:
        return dark ? QColor(0xffaa62) : QColor(0xbc5400);
    case WebView::ContainerColor::Red:
        return dark ? QColor(0xff8178) : QColor(0xc12d31);
    case WebView::ContainerColor::Pink:
        return dark ? QColor(0xff91cd) : QColor(0xb9297b);
    case WebView::ContainerColor::Purple:
        return dark ? QColor(0xc3a0ff) : QColor(0x783bc2);
    case WebView::ContainerColor::Toolbar:
        return Theme::chrome(widget).icon;
    }
    VERIFY_NOT_REACHED();
}

QIcon container_icon(WebView::ContainerIcon icon, QColor const& color)
{
    return create_chrome_icon_from_path(container_icon_path(icon), color);
}

void paint_container_line(QPainter& painter, QRectF const& rect, QColor const& color, bool is_vertical)
{
    // Keep clear of the rounded corners, including on pinned tiles.
    auto line = is_vertical ? QRectF(rect.left() + 1, rect.top() + 6, 3, rect.height() - 12)
                            : QRectF(rect.left() + 6, rect.top(), rect.width() - 12, 3);
    if (!line.isValid())
        return;
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawRoundedRect(line, 1.5, 1.5);
    painter.restore();
}

static constexpr int LABEL_PADDING = 5;
static constexpr int ICON_ONLY_WIDTH = CHROME_ICON_CANVAS_SIZE + 2 * LABEL_PADDING;
static constexpr int ICON_TEXT_GAP = 4;

ContainerLabel::ContainerLabel(QWidget* parent)
    : QLabel(parent)
{
    setObjectName("LadybirdLocationContainer");
    setTextFormat(Qt::PlainText);
    setCursor(Qt::ArrowCursor);
    auto label_font = font();
    label_font.setPixelSize(12);
    label_font.setWeight(QFont::Medium);
    setFont(label_font);
}

void ContainerLabel::set_container(WebView::Container const& container)
{
    setText(qstring_from_ak_string(container.name));
    setAccessibleName(text());
    m_color = container.color;
    m_icon = container.icon;
    update_appearance();
}

void ContainerLabel::update_appearance()
{
    m_image = container_icon(m_icon, container_color(m_color, *this));
    update();
}

void ContainerLabel::fit_to_width(int available)
{
    auto preferred = ICON_ONLY_WIDTH + ICON_TEXT_GAP + fontMetrics().horizontalAdvance(text());
    setFixedWidth(max(ICON_ONLY_WIDTH, min(available, preferred)));
}

int ContainerLabel::width_beyond_icon() const
{
    return width() - ICON_ONLY_WIDTH;
}

void ContainerLabel::enterEvent(QEnterEvent*)
{
    update();
}

void ContainerLabel::leaveEvent(QEvent*)
{
    update();
}

// NB: A press that the label ignored would go on to the address field and start editing the address.
void ContainerLabel::mousePressEvent(QMouseEvent* event)
{
    event->setAccepted(event->button() == Qt::LeftButton);
}

void ContainerLabel::mouseReleaseEvent(QMouseEvent* event)
{
    event->setAccepted(event->button() == Qt::LeftButton);
    if (event->isAccepted() && rect().contains(event->position().toPoint()) && on_click)
        on_click();
}

void ContainerLabel::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    auto tint = container_color(m_color, *this);
    tint.setAlpha(underMouse() ? 64 : 32);
    painter.setPen(Qt::NoPen);
    painter.setBrush(tint);
    painter.drawRoundedRect(rect(), 5, 5);
    m_image.paint(&painter, LABEL_PADDING, (height() - CHROME_ICON_CANVAS_SIZE) / 2, CHROME_ICON_CANVAS_SIZE, CHROME_ICON_CANVAS_SIZE);
    auto text_rect = rect().adjusted(LABEL_PADDING + CHROME_ICON_CANVAS_SIZE + ICON_TEXT_GAP, 0, -LABEL_PADDING, 0);
    if (text_rect.isValid()) {
        painter.setPen(Theme::chrome(*this).text);
        painter.drawText(text_rect, Qt::AlignVCenter | Qt::TextSingleLine, fontMetrics().elidedText(text(), Qt::ElideRight, text_rect.width()));
    }
}

}
