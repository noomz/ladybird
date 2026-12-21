/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/ContainerAppearance.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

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

// The same 16 px grid as the toolbar icons.
static StringView container_icon_path(WebView::ContainerIcon icon)
{
    switch (icon) {
    case WebView::ContainerIcon::Fingerprint:
        return "M1.5 8a6 6 0 0 1 12 0v2M2.5 12q1-1 1-4a4 4 0 0 1 8 0q0 3 1 5M4.5 13.5q1-2 1-5.5a2 2 0 0 1 4 0q0 4 1 6M7.5 8q0 4-1 6.5"sv;
    case WebView::ContainerIcon::Briefcase:
        return "M2.5 4.5h11q1 0 1 1v7q0 1-1 1h-11q-1 0-1-1v-7q0-1 1-1zM5.5 4.5v-2h5v2M1.5 8.5h13M7.5 8.5v2h1v-2"sv;
    case WebView::ContainerIcon::Dollar:
        return "M7.5 1.5v13M11 4q-1.5-1-3.5-1c-5 0-5 4.5 0 5s5 5 0 5q-2 0-3.5-1"sv;
    case WebView::ContainerIcon::Cart:
        return "M1 2.5h2l2 8h7l2-6h-10M6.5 13a1 1 0 1 1-2 0a1 1 0 1 1 2 0M12.5 13a1 1 0 1 1-2 0a1 1 0 1 1 2 0"sv;
    case WebView::ContainerIcon::Circle:
        return "M14 8a6 6 0 1 1-12 0a6 6 0 1 1 12 0"sv;
    case WebView::ContainerIcon::Gift:
        return "M1.5 5.5h12v3h-12zM2.5 8.5v5h10v-5M7.5 5.5v8M7.5 5.5c-7 0-3-8 0 0c7 0 3-8 0 0"sv;
    case WebView::ContainerIcon::Vacation:
        return "M1.5 8a6.5 6.5 0 0 1 13 0zM5 8q0-4 3-6.5q3 2.5 3 6.5M8 8v5.5M2 13.5h12"sv;
    case WebView::ContainerIcon::Food:
        return "M2.5 1.5v4a2 2 0 0 0 4 0v-4M4.5 1.5v13M12.5 14.5v-13q-3 2-3 7h3"sv;
    case WebView::ContainerIcon::Fruit:
        return "M8 5c-8-3-6 7-3 9q1 .5 3 0q2 .5 3 0c3-2 5-12-3-9zM8 5q0-3-2-4M8 4q1-3 4-3q-1 3-4 3"sv;
    case WebView::ContainerIcon::Pet:
        return "M8 7c-2 0-7 7-3 7q3-1 6 0c4 0-1-7-3-7zM2.5 6v1M6 3v1M10 3v1M13.5 6v1"sv;
    case WebView::ContainerIcon::Tree:
        return "M7.5 1.5l-4 5h2l-3 5h10l-3-5h2zM7.5 11.5v3"sv;
    case WebView::ContainerIcon::Chill:
        return "M14 8a6 6 0 1 1-12 0a6 6 0 1 1 12 0M2.5 6.5h11M4.5 6.5v2h2v-2M9.5 6.5v2h2v-2M6.5 11q1.5 1 3 0"sv;
    case WebView::ContainerIcon::Fence:
        return "M1.5 13.5v-9l1.5-2 1.5 2v9zM6.5 13.5v-9l1.5-2 1.5 2v9zM11.5 13.5v-9l1.5-2 1.5 2v9zM4.5 6.5h2M9.5 6.5h2M4.5 10.5h2M9.5 10.5h2"sv;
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
    setAttribute(Qt::WA_TransparentForMouseEvents);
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

void ContainerLabel::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    auto tint = container_color(m_color, *this);
    tint.setAlpha(32);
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
