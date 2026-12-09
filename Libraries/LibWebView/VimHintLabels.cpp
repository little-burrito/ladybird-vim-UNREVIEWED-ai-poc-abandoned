/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/VimHintLabels.h>

namespace WebView {

Vector<String> generate_vim_hint_labels(size_t count, StringView alphabet)
{
    VERIFY(alphabet.length() >= 2);
    if (count == 0)
        return {};

    // Each step splits the shortest label left into one longer label per character, until there are enough. The labels
    // that are split are no longer labels, as the longer ones start with them.
    Vector<String> labels { String {} };
    size_t split_count = 0;
    while (split_count == 0 || labels.size() - split_count < count) {
        auto prefix = labels[split_count++];
        for (auto character : alphabet)
            labels.append(MUST(String::formatted("{}{}", prefix, character)));
    }

    labels.remove(0, split_count);
    labels.shrink(count);
    return labels;
}

}
