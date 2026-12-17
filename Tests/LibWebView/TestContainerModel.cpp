/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonValue.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Container.h>

static constexpr Array all_colors {
#define __ENUMERATE_CONTAINER_VALUE(name, string) WebView::ContainerColor::name,
    ENUMERATE_CONTAINER_COLORS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
};

static constexpr Array all_icons {
#define __ENUMERATE_CONTAINER_VALUE(name, string) WebView::ContainerIcon::name,
    ENUMERATE_CONTAINER_ICONS(__ENUMERATE_CONTAINER_VALUE)
#undef __ENUMERATE_CONTAINER_VALUE
};

static JsonObject valid_container_json()
{
    JsonObject object;
    object.set("id"sv, "0f8fad5b-d9cb-469f-a165-70867728950e"sv);
    object.set("name"sv, "Work"sv);
    object.set("color"sv, "orange"sv);
    object.set("icon"sv, "briefcase"sv);
    object.set("is_isolated"sv, false);
    return object;
}

TEST_CASE(v8_generated_ids_are_distinct_and_valid)
{
    HashTable<WebView::ContainerId> ids;
    for (size_t i = 0; i < 1000; ++i) {
        auto id = WebView::ContainerId::generate();
        auto parsed = WebView::ContainerId::from_string(id.to_string());
        EXPECT(parsed.has_value());
        EXPECT_EQ(parsed->to_string(), id.to_string());
        EXPECT_EQ(ids.set(id), HashSetResult::InsertedNewEntry);
    }
}

TEST_CASE(v8_container_id_round_trips_unchanged)
{
    auto container = WebView::Container {
        .id = WebView::ContainerId::generate(),
        .name = "Personal"_string,
        .color = WebView::ContainerColor::Blue,
        .icon = WebView::ContainerIcon::Fingerprint,
        .is_isolated = false,
    };

    // NB: Serialize to text and parse it back, as a restart reads Containers.json.
    auto text = JsonValue { container.to_json() }.serialized();
    auto json = MUST(JsonValue::from_string(text));
    auto restored = MUST(WebView::Container::from_json(json.as_object()));

    EXPECT(restored.id == container.id);
    EXPECT_EQ(restored.id.to_string(), container.id.to_string());
    EXPECT(restored == container);
}

TEST_CASE(v8_rejects_malformed_ids)
{
    for (auto value : {
             ""sv,
             "../x"sv,
             "../../../../../../../../../../../../"sv,
             "0f8fad5b-d9cb-469f-a165-70867728950"sv,
             "0f8fad5b-d9cb-469f-a165-70867728950e0"sv,
             "0F8FAD5B-D9CB-469F-A165-70867728950E"sv,
             "0f8fad5b-d9cb-469f-a165-70867728950g"sv,
             "0f8fad5bxd9cb-469f-a165-70867728950e"sv,
             "0f8fad5b-d9cb-469f-a165/70867728950e"sv,
         }) {
        EXPECT(!WebView::ContainerId::from_string(value).has_value());
    }
    EXPECT(WebView::ContainerId::from_string("0f8fad5b-d9cb-469f-a165-70867728950e"sv).has_value());
}

TEST_CASE(container_json_round_trip_all_colors_and_icons)
{
    for (auto color : all_colors) {
        auto name = WebView::container_color_to_string(color);
        EXPECT(WebView::container_color_from_string(name) == color);
    }
    for (auto icon : all_icons) {
        auto name = WebView::container_icon_to_string(icon);
        EXPECT(WebView::container_icon_from_string(name) == icon);
    }

    EXPECT_EQ(all_colors.size(), 9u);
    EXPECT_EQ(all_icons.size(), 13u);
    EXPECT_EQ(WebView::container_color_to_string(WebView::ContainerColor::Turquoise), "turquoise"sv);
    EXPECT_EQ(WebView::container_icon_to_string(WebView::ContainerIcon::Fence), "fence"sv);

    for (auto color : all_colors) {
        for (auto icon : all_icons) {
            auto container = WebView::Container {
                .id = WebView::ContainerId::generate(),
                .name = "Shopping"_string,
                .color = color,
                .icon = icon,
                .is_isolated = true,
            };
            auto json = MUST(JsonValue::from_string(JsonValue { container.to_json() }.serialized()));
            EXPECT(MUST(WebView::Container::from_json(json.as_object())) == container);
        }
    }

    auto container = MUST(WebView::Container::from_json(valid_container_json()));
    EXPECT_EQ(container.name, "Work"sv);
    EXPECT(container.color == WebView::ContainerColor::Orange);
    EXPECT(container.icon == WebView::ContainerIcon::Briefcase);
    EXPECT(!container.is_isolated);
}

TEST_CASE(container_rejects_unknown_color_icon_and_missing_fields)
{
    EXPECT(!WebView::container_color_from_string("Blue"sv).has_value());
    EXPECT(!WebView::container_color_from_string("black"sv).has_value());
    EXPECT(!WebView::container_icon_from_string("rocket"sv).has_value());

    auto rejects = [](auto const& mutate) {
        auto object = valid_container_json();
        mutate(object);
        return WebView::Container::from_json(object).is_error();
    };

    for (auto key : { "id"sv, "name"sv, "color"sv, "icon"sv, "is_isolated"sv }) {
        EXPECT(rejects([&](JsonObject& object) { object.remove(key); }));
        EXPECT(rejects([&](JsonObject& object) { object.set(key, JsonValue { 7 }); }));
    }

    EXPECT(rejects([](JsonObject& object) { object.set("id"sv, "../x"sv); }));
    EXPECT(rejects([](JsonObject& object) { object.set("name"sv, ""sv); }));
    EXPECT(rejects([](JsonObject& object) { object.set("color"sv, "black"sv); }));
    EXPECT(rejects([](JsonObject& object) { object.set("icon"sv, "rocket"sv); }));
    EXPECT(rejects([](JsonObject& object) { object.set("is_isolated"sv, "true"sv); }));
}
