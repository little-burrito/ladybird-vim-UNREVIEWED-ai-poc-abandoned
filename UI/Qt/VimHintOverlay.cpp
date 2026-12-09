/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/StringUtils.h>
#include <UI/Qt/VimHintOverlay.h>

#if defined(USE_DIRECTX)
#    include <UI/Qt/FloatingSurfaceLayer.h>
#endif

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QWindow>

namespace Ladybird {

static constexpr qreal LABEL_PADDING_X = 3;
static constexpr qreal LABEL_PADDING_Y = 1;
static constexpr qreal LABEL_CORNER_RADIUS = 3;
static constexpr int LABEL_FONT_PIXEL_SIZE = 11;
static constexpr int SCROLL_TARGET_FLASH_MILLISECONDS = 300;
static constexpr qreal SCROLL_TARGET_OUTLINE_WIDTH = 2;

struct LabelStyle {
    QColor background;
    QColor border;
    QColor text;
};

// The colors are the same in light and dark mode, as the labels lie over the page, whose colors are its own.
static LabelStyle label_style(WebView::HintTargetKind kind)
{
    switch (kind) {
    case WebView::HintTargetKind::Clickable:
        return { QColor(0xff, 0xd8, 0x4d), QColor(0xb0, 0x8a, 0x00), QColor(0x20, 0x1a, 0x00) };
    case WebView::HintTargetKind::Editable:
        return { QColor(0x8f, 0xdc, 0xff), QColor(0x1f, 0x7f, 0xb0), QColor(0x00, 0x1c, 0x2b) };
    case WebView::HintTargetKind::Scrollable:
        return { QColor(0x2b, 0x1d, 0x4a), QColor(0xc4, 0xa6, 0xff), QColor(0xf0, 0xe8, 0xff) };
    }
    VERIFY_NOT_REACHED();
}

VimHintOverlay::VimHintOverlay(QWidget& view)
    : QWidget(&view)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
#if defined(AK_OS_MACOS)
    // NB: As the find bar does, the overlay gets a native view, which stacks above the layer that presents the page.
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_NativeWindow);
    winId();
    // A native view takes the clicks over it unless its window lets them through.
    if (auto* window = windowHandle())
        window->setFlag(Qt::WindowTransparentForInput);
#endif
#if defined(USE_DIRECTX)
    new FloatingSurfaceLayer(*this, nullptr, 0);
#endif
    setVisible(false);

    m_flash_timer = new QTimer(this);
    m_flash_timer->setSingleShot(true);
    m_flash_timer->setInterval(SCROLL_TARGET_FLASH_MILLISECONDS);
    QObject::connect(m_flash_timer, &QTimer::timeout, this, [this] {
        m_flashed_scroll_target.clear();
        update_visibility();
    });
}

void VimHintOverlay::set_hints(Vector<WebView::VimHintLabel> const& labels, String const& typed_prefix)
{
    m_labels = labels;
    m_typed_prefix = typed_prefix;
    update_visibility();
}

void VimHintOverlay::flash_scroll_target(Web::DevicePixelRect rect)
{
    m_flashed_scroll_target = rect;
    m_flash_timer->start();
    update_visibility();
}

void VimHintOverlay::clear()
{
    m_flash_timer->stop();
    m_flashed_scroll_target.clear();
    set_hints({}, {});
}

// NB: The flash outlives the hints, which hide as the hint that picked the box ends hint mode.
void VimHintOverlay::update_visibility()
{
    if (m_labels.is_empty() && !m_flashed_scroll_target.has_value()) {
        setVisible(false);
        return;
    }
    setGeometry(parentWidget()->rect());
    setVisible(true);
    raise();
    update();
}

void VimHintOverlay::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    auto label_font = font();
    label_font.setPixelSize(LABEL_FONT_PIXEL_SIZE);
    label_font.setBold(true);
    painter.setFont(label_font);
    QFontMetricsF metrics(label_font);

    // The Hub gives the rects in device pixels of the page, which starts at the top left of the view.
    auto device_pixel_ratio = devicePixelRatio();
    auto typed_prefix = qstring_from_ak_string(m_typed_prefix);

    // The picked box is outlined in the colors of its hint, dashed light over dark, to show on any page.
    if (m_flashed_scroll_target.has_value()) {
        auto const& rect = *m_flashed_scroll_target;
        auto style = label_style(WebView::HintTargetKind::Scrollable);
        QRectF outline { rect.x().value() / device_pixel_ratio, rect.y().value() / device_pixel_ratio,
            rect.width().value() / device_pixel_ratio, rect.height().value() / device_pixel_ratio };
        outline.adjust(SCROLL_TARGET_OUTLINE_WIDTH / 2, SCROLL_TARGET_OUTLINE_WIDTH / 2, -SCROLL_TARGET_OUTLINE_WIDTH / 2, -SCROLL_TARGET_OUTLINE_WIDTH / 2);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(style.background, SCROLL_TARGET_OUTLINE_WIDTH));
        painter.drawRoundedRect(outline, LABEL_CORNER_RADIUS, LABEL_CORNER_RADIUS);
        painter.setPen(QPen(style.border, SCROLL_TARGET_OUTLINE_WIDTH, Qt::DashLine));
        painter.drawRoundedRect(outline, LABEL_CORNER_RADIUS, LABEL_CORNER_RADIUS);
    }

    for (auto const& label : m_labels) {
        auto text = qstring_from_ak_string(label.label);
        auto rest = text.mid(typed_prefix.length());
        auto style = label_style(label.kind);

        QPointF origin { label.rect.x().value() / device_pixel_ratio, label.rect.y().value() / device_pixel_ratio };
        auto text_width = metrics.horizontalAdvance(text);
        QRectF pill { origin, QSizeF { text_width + 2 * LABEL_PADDING_X, metrics.height() + 2 * LABEL_PADDING_Y } };

        QPainterPath path;
        path.addRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), LABEL_CORNER_RADIUS, LABEL_CORNER_RADIUS);
        painter.fillPath(path, style.background);
        painter.setPen(QPen(style.border, 1));
        painter.drawPath(path);

        // The typed prefix is dimmed, so the characters left to type stand out.
        QPointF baseline { pill.left() + LABEL_PADDING_X, pill.top() + LABEL_PADDING_Y + metrics.ascent() };
        auto dimmed = style.text;
        dimmed.setAlphaF(0.45f);
        painter.setPen(dimmed);
        painter.drawText(baseline, typed_prefix);
        painter.setPen(style.text);
        painter.drawText(baseline + QPointF { metrics.horizontalAdvance(typed_prefix), 0 }, rest);
    }
}

}
