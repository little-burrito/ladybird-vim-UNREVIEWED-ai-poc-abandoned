/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <LibTest/TestCase.h>
#include <LibWebView/VimHintLabels.h>

static void expect_prefix_free(Vector<String> const& labels)
{
    for (size_t i = 0; i < labels.size(); ++i) {
        for (size_t j = 0; j < labels.size(); ++j) {
            if (i != j)
                EXPECT(!labels[j].starts_with_bytes(labels[i].bytes_as_string_view()));
        }
    }
}

TEST_CASE(zero_targets)
{
    EXPECT(WebView::generate_vim_hint_labels(0).is_empty());
}

TEST_CASE(fewer_than_alphabet_single_char)
{
    auto labels = WebView::generate_vim_hint_labels(5);
    EXPECT_EQ(labels.size(), 5u);
    for (auto const& label : labels)
        EXPECT_EQ(label.bytes().size(), 1u);
    EXPECT_EQ(labels[0], "s"sv);
    EXPECT_EQ(labels[4], "j"sv);

    auto one = WebView::generate_vim_hint_labels(1);
    EXPECT_EQ(one.size(), 1u);
    EXPECT_EQ(one[0], "s"sv);
}

TEST_CASE(prefix_free_for_100)
{
    auto labels = WebView::generate_vim_hint_labels(100);
    EXPECT_EQ(labels.size(), 100u);
    expect_prefix_free(labels);

    // 7 labels of one character and 98 of two are enough, so none need three.
    HashTable<String> unique;
    size_t single_character_labels = 0;
    for (auto const& label : labels) {
        EXPECT(!label.is_empty());
        EXPECT(label.bytes().size() <= 2);
        if (label.bytes().size() == 1)
            ++single_character_labels;
        unique.set(label);
        for (auto character : label.bytes_as_string_view())
            EXPECT("sadfjklewcmpgh"sv.contains(character));
    }
    EXPECT_EQ(unique.size(), 100u);
    EXPECT(single_character_labels >= 1);
}

TEST_CASE(shortest_possible_for_200)
{
    // 14 characters give 196 labels of two, so 200 labels need a few of three, but no more than that.
    auto labels = WebView::generate_vim_hint_labels(200);
    EXPECT_EQ(labels.size(), 200u);
    expect_prefix_free(labels);

    size_t two_character_count = 0;
    for (size_t i = 0; i < labels.size(); ++i) {
        auto length = labels[i].bytes().size();
        EXPECT(length == 2 || length == 3);
        if (length == 2)
            ++two_character_count;
        // Earlier targets get the shorter labels.
        if (i > 0)
            EXPECT(labels[i - 1].bytes().size() <= length);
    }
    // Splitting one label of two into 14 of three makes room for the four more.
    EXPECT_EQ(two_character_count, 195u);
}
