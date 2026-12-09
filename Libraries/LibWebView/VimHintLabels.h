/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>

namespace WebView {

// Labels for count hints, from the characters of the alphabet. No label is a prefix of another, so typing one picks
// it at once. The labels are as short as they can be, and the earlier ones are never longer than the later ones.
WEBVIEW_API Vector<String> generate_vim_hint_labels(size_t count, StringView alphabet = "sadfjklewcmpgh"sv);

}
