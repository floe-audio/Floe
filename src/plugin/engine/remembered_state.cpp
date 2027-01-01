// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remembered_state.hpp"

#include "base/testing/test_framework.hpp"

void CopyRememberedStateFromPreferences(prefs::PreferencesTable const& prefs,
                                        persistent_store::Store& store) {
    struct CopiedKey {
        String key;
        persistent_store::Id id;
        prefs::ValueType type;
    };
    for (auto const& copied : Array {
             CopiedKey {"gui-keyboard-octave"_s, k_keyboard_octave_store_id, prefs::ValueType::Int},
             CopiedKey {"browser-mode"_s, k_browser_mode_store_id, prefs::ValueType::Int},
             CopiedKey {"browser-filter-mode"_s, k_browser_filter_mode_store_id, prefs::ValueType::Int},
             CopiedKey {"ignore-updates-until-after"_s,
                        k_ignore_updates_until_after_store_id,
                        prefs::ValueType::String},
         }) {
        auto const value = prefs::LookupValues(prefs, copied.key);
        if (!value) continue;

        auto const existing = persistent_store::Get(store, copied.id);
        if (existing.tag == persistent_store::GetResult::StoreInaccessible) return;

        if (existing.tag == persistent_store::GetResult::NotFound && value->tag == copied.type) {
            switch (copied.type) {
                case prefs::ValueType::Int:
                    persistent_store::SetValue(store, copied.id, value->Get<s64>());
                    break;
                case prefs::ValueType::String:
                    persistent_store::SetValue(store, copied.id, value->Get<String>().ToConstByteSpan());
                    break;
                case prefs::ValueType::Bool: PanicIfReached();
            }
        }
    }
}

TEST_CASE(TestCopyRememberedStateFromPreferences) {
    persistent_store::Store store {.filepath = tests::TempFilename(tester)};
    prefs::Preferences prefs;
    prefs::SetValue(prefs, "gui-keyboard-octave"_s, (s64)-2);
    prefs::SetValue(prefs, "browser-mode"_s, "not a number"_s);
    prefs::SetValue(prefs, "ignore-updates-until-after"_s, "1.2.3"_s);

    SUBCASE("values are copied") {
        CopyRememberedStateFromPreferences(prefs, store);
        CHECK_EQ(persistent_store::GetValueAs<s64>(store, k_keyboard_octave_store_id).ValueOr(0), -2);
        CHECK(!persistent_store::GetValueAs<s64>(store, k_browser_mode_store_id));
        auto const version = persistent_store::Get(store, k_ignore_updates_until_after_store_id);
        REQUIRE(version.tag == persistent_store::GetResult::Found);
        CHECK_EQ(version.Get<persistent_store::Value const*>()->data, "1.2.3"_s.ToConstByteSpan());

        CHECK(prefs::LookupValues(prefs, "gui-keyboard-octave"_s));
    }

    SUBCASE("values already in the store are kept") {
        persistent_store::SetValue(store, k_keyboard_octave_store_id, (s64)1);
        CopyRememberedStateFromPreferences(prefs, store);
        CHECK_EQ(persistent_store::GetValueAs<s64>(store, k_keyboard_octave_store_id).ValueOr(0), 1);
        CHECK(prefs::LookupValues(prefs, "gui-keyboard-octave"_s));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterRememberedStateTests) { REGISTER_TEST(TestCopyRememberedStateFromPreferences); }
