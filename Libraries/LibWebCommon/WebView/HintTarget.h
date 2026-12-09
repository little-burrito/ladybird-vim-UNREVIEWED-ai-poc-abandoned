/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/Forward.h>
#include <LibWebCommon/PixelUnits.h>

namespace WebView {

enum class HintTargetKind : u8 {
    Clickable,
    Editable,
    Scrollable,
};

// An element the vim mode can label with a hint: what activating it does, and the part of it the viewport shows.
struct WEBCOMMON_API HintTarget {
    Web::UniqueNodeID node_id;
    HintTargetKind kind { HintTargetKind::Clickable };
    Web::DevicePixelRect rect;
    bool is_link { false };
};

// A hint that the UI draws over the page: the label to type, and where the target shows.
struct WEBCOMMON_API VimHintLabel {
    String label;
    HintTargetKind kind { HintTargetKind::Clickable };
    Web::DevicePixelRect rect;
};

}

#include <LibWebCommon/WebView/HintTargetCodecs.h>
