// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "web.hpp"

#include "base/json/json_reader.hpp"
#include "base/testing/test_framework.hpp"

ErrorCodeCategory const g_web_error_category {
    .category_id = "WB",
    .message = [](Writer& writer, ErrorCode e) -> ErrorCodeOr<void> {
        auto const get_str = [code = e.code]() -> String {
            switch ((WebError)code) {
                case WebError::ApiError: return "API error";
                case WebError::NetworkError: return "network error";
                case WebError::Non200Response: return "non-200 response";
                case WebError::Count: break;
            }
            return "";
        };
        return writer.WriteChars(get_str());
    },
};

static ValueOrError<String, json::ReadError>
FindStringInJsonObject(String json_text, String key, Arena& arena) {
    json::ReadContext ctx {.text = json_text, .scratch = arena};
    Optional<String> result {};

    TRY(json::BeginObject(ctx));
    while (auto const json_key = TRY(json::NextKey(ctx)))
        if (*json_key == key)
            result = TRY(json::ReadString(ctx));
        else
            TRY(json::SkipValue(ctx));
    TRY(json::ExpectEnd(ctx));

    if (!result) return json::ReadError {"Key not found"_s, ctx.pos};
    return *result;
}

TEST_CASE(TestWeb) {
    // We expect a local test server to be running.
    constexpr auto k_base_url = "http://127.0.0.1:8081"_s;

    WebGlobalInit();
    DEFER { WebGlobalCleanup(); };

    {
        AllocatingWriter response {tester.scratch_arena};
        auto const get_url = FormatJoin(tester.scratch_arena, Array {k_base_url, "/get"}, ""_s);
        auto o = HttpsGet(get_url, response.writer);
        if (o.HasError()) {
            LOG_WARNING("Failed to HttpsGet: {}", o.Error());
        } else {
            tester.log.Debug("GET response: {}", response.WrittenString());

            auto const url = FindStringInJsonObject(response.WrittenString(), "url"_s, tester.scratch_arena);
            if (url.HasError())
                TEST_FAILED("Invalid HTTP GET JSON response: {}", url.Error().message);
            else
                CHECK_EQ(url.ReleaseValue(), get_url);
        }
    }

    {
        AllocatingWriter response {tester.scratch_arena};
        auto const post_url = FormatJoin(tester.scratch_arena, Array {k_base_url, "/post"}, ""_s);
        auto o = HttpsPost(post_url,
                           "data",
                           &response.writer,
                           {
                               .headers = Array {"Content-Type: text/plain"_s},
                           });
        if (o.HasError()) {
            LOG_WARNING("Failed to HttpsPost: {}", o.Error());
        } else {
            tester.log.Debug("POST response: {}", response.WrittenString());

            auto const data =
                FindStringInJsonObject(response.WrittenString(), "data"_s, tester.scratch_arena);
            if (data.HasError())
                TEST_FAILED("Invalid HTTP POST JSON response: {}", data.Error().message);
            else
                CHECK_EQ(data.ReleaseValue(), "data"_s);
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterWebTests) { REGISTER_TEST(TestWeb); }
