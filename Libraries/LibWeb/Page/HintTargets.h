/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>
#include <LibWebCommon/WebView/HintTarget.h>

namespace Web {

// The elements of the page's documents in this process that the viewport shows and the vim mode can act on, in tree
// order, each with the part of it the viewport shows. Collecting them dispatches no events and changes nothing.
WEB_API Vector<WebView::HintTarget> collect_hint_targets(Page&);

// Acts on the element with the id as its hint does: clicks it, focuses it, or makes it the target of scroll keys. An
// element that is gone or no longer a hint target is left alone.
WEB_API void activate_hint_target(Page&, UniqueNodeID, bool open_in_new_tab);

// Gives the scroll keys back their own target.
WEB_API void clear_hint_scroll_target(Page&);

}
