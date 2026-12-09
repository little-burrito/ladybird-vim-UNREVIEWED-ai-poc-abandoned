/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebCommon/WebView/HintTarget.h>

#include <QWidget>

namespace Ladybird {

// Draws the labels of vim hints over the page of a view, and lets every input through to the page.
class VimHintOverlay final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit VimHintOverlay(QWidget& view);

    // No labels hide the overlay.
    void set_hints(Vector<WebView::VimHintLabel> const&, String const& typed_prefix);
    // Hides everything the overlay shows.
    void clear();

protected:
    virtual void paintEvent(QPaintEvent*) override;

private:
    Vector<WebView::VimHintLabel> m_labels;
    String m_typed_prefix;
};

}
