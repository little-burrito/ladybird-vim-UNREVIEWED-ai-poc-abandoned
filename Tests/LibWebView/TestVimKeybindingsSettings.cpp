/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/LexicalPath.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Settings.h>

static ByteString temporary_settings_path(StringView name)
{
    auto path = LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-vim-keybindings-{}-{}.json", name, Core::System::getpid())).string();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
    return path;
}

TEST_CASE(default_is_disabled)
{
    auto path = temporary_settings_path("default"sv);
    auto settings = WebView::Settings::create(path);
    EXPECT(!settings.vim_keybindings_enabled());
    EXPECT(!settings.vim_keybindings_enabled_for_site("example.com"sv));
    EXPECT(settings.vim_keybindings_disabled_sites().is_empty());
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(enabled_applies_to_all_sites)
{
    auto path = temporary_settings_path("enabled"sv);
    auto settings = WebView::Settings::create(path);
    settings.set_vim_keybindings_enabled(true);
    EXPECT(settings.vim_keybindings_enabled());
    EXPECT(settings.vim_keybindings_enabled_for_site("example.com"sv));
    EXPECT(settings.vim_keybindings_enabled_for_site("other.org"sv));
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(disabled_site_is_excluded)
{
    auto path = temporary_settings_path("site"sv);
    auto settings = WebView::Settings::create(path);
    settings.set_vim_keybindings_enabled(true);
    MUST(settings.set_vim_keybindings_enabled_for_site("Example.COM."sv, false));
    EXPECT(!settings.vim_keybindings_enabled_for_site("example.com"sv));
    EXPECT(settings.vim_keybindings_enabled_for_site("other.org"sv));
    EXPECT_EQ(settings.vim_keybindings_disabled_sites().size(), 1u);

    MUST(settings.set_vim_keybindings_enabled_for_site("example.com"sv, true));
    EXPECT(settings.vim_keybindings_enabled_for_site("example.com"sv));
    EXPECT(settings.vim_keybindings_disabled_sites().is_empty());
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(json_round_trip)
{
    auto path = temporary_settings_path("round-trip"sv);
    auto settings = WebView::Settings::create(path);
    settings.set_vim_keybindings_enabled(true);
    MUST(settings.set_vim_keybindings_enabled_for_site("example.com"sv, false));

    auto loaded = WebView::Settings::create_from_json(settings.serialize_json());
    EXPECT(loaded.vim_keybindings_enabled());
    EXPECT(!loaded.vim_keybindings_enabled_for_site("example.com"sv));
    EXPECT(loaded.vim_keybindings_enabled_for_site("other.org"sv));
    EXPECT_EQ(loaded.vim_keybindings_disabled_sites().size(), 1u);
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(observer_notified_on_change)
{
    auto path = temporary_settings_path("observer"sv);
    auto settings = WebView::Settings::create(path);
    struct Observer : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : SettingsObserver(settings)
        {
        }
        virtual void vim_keybindings_settings_changed() override { ++changes; }
        size_t changes { 0 };
    } observer(settings);

    settings.set_vim_keybindings_enabled(true);
    EXPECT_EQ(observer.changes, 1u);
    settings.set_vim_keybindings_enabled(true);
    EXPECT_EQ(observer.changes, 1u);

    MUST(settings.set_vim_keybindings_enabled_for_site("example.com"sv, false));
    EXPECT_EQ(observer.changes, 2u);
    MUST(settings.set_vim_keybindings_enabled_for_site("example.com"sv, false));
    EXPECT_EQ(observer.changes, 2u);
    MUST(settings.set_vim_keybindings_enabled_for_site("example.com"sv, true));
    EXPECT_EQ(observer.changes, 3u);

    auto json = settings.serialize_json();
    auto object = json.as_object();
    JsonObject vim_keybindings;
    vim_keybindings.set("enabled"sv, false);
    vim_keybindings.set("disabledSites"sv, JsonArray {});
    object.set("vimKeybindings"sv, move(vim_keybindings));
    settings.replace_with_json(JsonValue { move(object) }, WebView::Settings::PersistChange::No);
    EXPECT(!settings.vim_keybindings_enabled());
    EXPECT_EQ(observer.changes, 4u);
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}
