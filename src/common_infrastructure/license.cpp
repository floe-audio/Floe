// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "license.hpp"

#include "foundation/utils/writer.hpp"
#include "foundation/zig_std/zig_std.hpp"
#include "tests/framework.hpp"

namespace license {

constexpr TrustedSigningKey k_trusted_signing_keys_storage[] = {
    {
        .id = 1,
        .public_key = {0x7d, 0x86, 0xb5, 0x3b, 0x5f, 0x2b, 0x76, 0x20, 0xae, 0xc8, 0x00,
                       0x77, 0xd9, 0x4c, 0x45, 0x21, 0xcb, 0x59, 0xde, 0xf8, 0x06, 0xbb,
                       0x93, 0x22, 0x4d, 0x0f, 0x3d, 0xc6, 0x01, 0xd2, 0x32, 0xda},
    },
    {
        .id = 29,
        .public_key = {0x70, 0x80, 0xdc, 0x58, 0x2f, 0x1f, 0xbf, 0xc0, 0x1a, 0x69, 0x2c,
                       0xc5, 0xf3, 0x96, 0x1d, 0x88, 0x82, 0x97, 0x70, 0x28, 0x9f, 0x2e,
                       0x58, 0x8b, 0x1a, 0x3f, 0x5e, 0x2f, 0xf2, 0xb8, 0x86, 0x34},
    },
    {
        .id = 37,
        .public_key = {0xa1, 0x0f, 0xed, 0xca, 0x32, 0xf4, 0x26, 0x6c, 0xf6, 0x36, 0xdf,
                       0x19, 0xee, 0x49, 0x68, 0x0e, 0x85, 0xe6, 0xf3, 0xb1, 0xaf, 0x08,
                       0xc4, 0x2a, 0x3a, 0xd9, 0xcd, 0x17, 0xe8, 0x93, 0x6a, 0xce},
    },
    {
        .id = 245,
        .public_key = {0x50, 0xa3, 0xe3, 0xcb, 0x61, 0xcc, 0xdb, 0xf7, 0x3e, 0xbb, 0x72,
                       0xbd, 0x5a, 0x3d, 0xc6, 0x76, 0xf1, 0x43, 0x59, 0xbc, 0x32, 0x33,
                       0x27, 0xbe, 0xa9, 0x3a, 0xe7, 0x5f, 0xaf, 0x5b, 0xd8, 0x19},
    },
};

Span<TrustedSigningKey const> const k_trusted_signing_keys = {
    k_trusted_signing_keys_storage,
    ArraySize(k_trusted_signing_keys_storage),
};

ErrorCodeCategory const g_license_error_category = {
    .category_id = "LI",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((LicenseError)code.code) {
            case LicenseError::InvalidFormat: str = "invalid license key format"; break;
            case LicenseError::InvalidBase64: str = "invalid license key encoding"; break;
            case LicenseError::InvalidPayload: str = "invalid license key payload"; break;
            case LicenseError::InvalidSignature: str = "invalid license key signature"; break;
            case LicenseError::UnknownKeyId: str = "license key was signed by an untrusted key"; break;
        }
        return writer.WriteChars(str);
    },
};

// Binary layout of the license payload (before signature).
// All multi-byte fields are little-endian.
#pragma pack(push, 1)
struct PackedPayloadHeader {
    u32 magic;
    u8 version;
    u8 key_id;
    Array<u8, k_package_key_size> package_key;
    u16 email_len;
    // Followed by email_len bytes of email
};
#pragma pack(pop)

static TrustedSigningKey const* LookupTrustedKey(Span<TrustedSigningKey const> table, u8 id) {
    for (auto const& k : table)
        if (k.id == id) return &k;
    return nullptr;
}

static String StripWhitespace(String input, Span<char> buffer) {
    usize out_pos = 0;
    for (auto const i : Range(input.size)) {
        auto const c = input[i];
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            if (out_pos >= buffer.size) return {};
            buffer[out_pos++] = c;
        }
    }
    return {buffer.data, out_pos};
}

ErrorCodeOr<LicensePayload> ParseAndVerify(String pasted_text,
                                           Span<TrustedSigningKey const> trusted_keys_override) {
    auto const trusted_keys = trusted_keys_override.size ? trusted_keys_override : k_trusted_signing_keys;

    auto const begin_pos = FindSpan(pasted_text, k_license_begin_delimiter);
    if (!begin_pos) return ErrorCode {LicenseError::InvalidFormat};

    auto const after_begin = *begin_pos + k_license_begin_delimiter.size;
    auto const end_pos = FindSpan(pasted_text, k_license_end_delimiter, after_begin);
    if (!end_pos) return ErrorCode {LicenseError::InvalidFormat};

    auto const raw_body = pasted_text.SubSpan(after_begin, *end_pos - after_begin);
    constexpr usize k_max_blob = sizeof(PackedPayloadHeader) + k_max_email_size + k_ed25519_signature_size;
    constexpr usize k_max_base64 = (k_max_blob + 2) / 3 * 4;
    Array<char, k_max_base64> strip_buf;
    auto const stripped = StripWhitespace(raw_body, strip_buf);
    if (!stripped.size) return ErrorCode {LicenseError::InvalidBase64};

    constexpr usize k_max_decoded_size = k_max_base64 * 3 / 4;
    Array<u8, k_max_decoded_size> decoded_buf;
    auto const decoded_len =
        Base64Decode(decoded_buf.data, decoded_buf.size, (u8 const*)stripped.data, stripped.size);
    if (!decoded_len) return ErrorCode {LicenseError::InvalidBase64};

    constexpr usize k_min_size = sizeof(PackedPayloadHeader) + k_ed25519_signature_size;
    if (decoded_len < k_min_size) return ErrorCode {LicenseError::InvalidPayload};

    auto const signature_offset = decoded_len - k_ed25519_signature_size;
    auto const* signature = decoded_buf.data + signature_offset;
    auto const* payload_bytes = decoded_buf.data;
    auto const payload_len = signature_offset;

    // Read the key_id from the still-unverified payload to pick a verification key. The signature
    // check immediately below makes any other field substitution observable.
    PackedPayloadHeader header;
    CopyMemory(&header, payload_bytes, sizeof(PackedPayloadHeader));
    if (header.magic != k_license_magic) return ErrorCode {LicenseError::InvalidPayload};
    if (header.version != k_license_version) return ErrorCode {LicenseError::InvalidPayload};

    auto const* trusted = LookupTrustedKey(trusted_keys, header.key_id);
    if (!trusted) return ErrorCode {LicenseError::UnknownKeyId};

    if (!Ed25519Verify(signature, payload_bytes, payload_len, trusted->public_key.data))
        return ErrorCode {LicenseError::InvalidSignature};

    if (sizeof(PackedPayloadHeader) + header.email_len != payload_len)
        return ErrorCode {LicenseError::InvalidPayload};

    LicensePayload result {};
    result.key_id = header.key_id;
    result.package_key = header.package_key;

    auto const* email_bytes = payload_bytes + sizeof(PackedPayloadHeader);
    if (header.email_len > k_max_email_size) return ErrorCode {LicenseError::InvalidPayload};
    WriteAdvanceTruncating(result.email, String {(char const*)email_bytes, header.email_len});

    return result;
}

struct LicenseBlockIterator {
    Optional<String> Next() {
        if (search_pos >= text.size) return k_nullopt;
        auto const begin_pos = FindSpan(text, k_license_begin_delimiter, search_pos);
        if (!begin_pos) return k_nullopt;
        auto const after_begin = *begin_pos + k_license_begin_delimiter.size;
        auto const end_pos = FindSpan(text, k_license_end_delimiter, after_begin);
        if (!end_pos) return k_nullopt;
        auto const block_end = *end_pos + k_license_end_delimiter.size;
        search_pos = block_end;
        return text.SubSpan(*begin_pos, block_end - *begin_pos);
    }

    String text;
    usize search_pos = 0;
};

Span<LicensePayload>
ParseAndVerifyAll(String text, ArenaAllocator& arena, Span<TrustedSigningKey const> trusted_keys_override) {
    auto const max_blocks = ({
        usize count = 0;
        for (auto it = LicenseBlockIterator {.text = text}; it.Next();)
            ++count;
        count;
    });
    if (!max_blocks) return {};

    auto result = arena.AllocateExactSizeUninitialised<LicensePayload>(max_blocks);
    usize num_verified = 0;
    for (auto it = LicenseBlockIterator {.text = text}; auto const block = it.Next();) {
        auto payload = ParseAndVerify(*block, trusted_keys_override);
        if (payload.HasError()) continue;
        ASSERT(num_verified < max_blocks);
        result[num_verified++] = payload.ReleaseValue();
    }
    return result.SubSpan(0, num_verified);
}

ErrorCodeOr<MutableString> CreateSignedLicense(u8 key_id,
                                               Span<u8 const> package_key,
                                               String email,
                                               u8 const* secret_key,
                                               ArenaAllocator& arena) {
    ASSERT(package_key.size == k_package_key_size);
    if (email.size > k_max_email_size) return ErrorCode {LicenseError::InvalidPayload};

    auto const payload_size = sizeof(PackedPayloadHeader) + email.size;
    auto payload_buf = arena.AllocateExactSizeUninitialised<u8>(payload_size);

    PackedPayloadHeader header {};
    header.magic = k_license_magic;
    header.version = k_license_version;
    header.key_id = key_id;
    CopyMemory(header.package_key.data, package_key.data, k_package_key_size);
    header.email_len = (u16)email.size;
    CopyMemory(payload_buf.data, &header, sizeof(PackedPayloadHeader));
    CopyMemory(payload_buf.data + sizeof(PackedPayloadHeader), email.data, email.size);

    // Sign
    Array<u8, k_ed25519_signature_size> signature;
    Ed25519Sign(signature.data, payload_buf.data, payload_size, secret_key);

    // Concatenate payload + signature
    auto const blob_size = payload_size + k_ed25519_signature_size;
    auto blob = arena.AllocateExactSizeUninitialised<u8>(blob_size);
    CopyMemory(blob.data, payload_buf.data, payload_size);
    CopyMemory(blob.data + payload_size, signature.data, k_ed25519_signature_size);

    // Base64 encode
    auto const max_b64_size = ((blob_size + 2) / 3 * 4) + 1;
    auto b64_buf = arena.AllocateExactSizeUninitialised<u8>(max_b64_size);
    auto const b64_len = Base64Encode(b64_buf.data, max_b64_size, blob.data, blob_size);
    ASSERT(b64_len > 0);

    // Build final string with delimiters. Split base64 into lines for readability.
    constexpr usize k_line_len = 48;
    auto const num_lines = (b64_len + k_line_len - 1) / k_line_len;
    auto const result_size =
        k_license_begin_delimiter.size + 1 + b64_len + num_lines + k_license_end_delimiter.size + 1;
    auto result = arena.AllocateExactSizeUninitialised<char>(result_size);

    usize pos = 0;
    CopyMemory(result.data + pos, k_license_begin_delimiter.data, k_license_begin_delimiter.size);
    pos += k_license_begin_delimiter.size;
    result[pos++] = '\n';

    for (usize i = 0; i < b64_len; i += k_line_len) {
        auto const chunk = Min(k_line_len, b64_len - i);
        CopyMemory(result.data + pos, b64_buf.data + i, chunk);
        pos += chunk;
        result[pos++] = '\n';
    }

    CopyMemory(result.data + pos, k_license_end_delimiter.data, k_license_end_delimiter.size);
    pos += k_license_end_delimiter.size;
    result[pos++] = '\n';

    return MutableString {result.data, pos};
}

TEST_CASE(TestLicenseRoundtrip) {
    Array<u8, k_ed25519_public_key_size> public_key;
    Array<u8, k_ed25519_secret_key_size> secret_key;
    Ed25519KeypairCreate(public_key.data, secret_key.data);

    Array<u8, k_package_key_size> package_key;
    CryptoRandomBytes(package_key.data, k_package_key_size);

    constexpr u8 k_test_key_id = 42;
    auto const trusted_keys = ArrayT<TrustedSigningKey>({
        {.id = k_test_key_id, .public_key = public_key},
    });

    ArenaAllocatorWithInlineStorage<4096> arena {PageAllocator::Instance()};
    auto const license_text = REQUIRE_UNWRAP(
        CreateSignedLicense(k_test_key_id, package_key, "test@example.com"_s, secret_key.data, arena));

    auto const payload = REQUIRE_UNWRAP(ParseAndVerify(String(license_text), trusted_keys));
    CHECK_EQ(payload.key_id, k_test_key_id);
    CHECK(MemoryIsEqual(payload.package_key.data, package_key.data, k_package_key_size));
    CHECK_EQ(payload.email, "test@example.com"_s);

    SUBCASE("unknown key_id is rejected") {
        auto const empty_table = Span<TrustedSigningKey const> {};
        auto const other_table = ArrayT<TrustedSigningKey>({
            {.id = (u8)(k_test_key_id + 1), .public_key = public_key},
        });
        // Empty override falls back to the production table, which doesn't contain id 42.
        CHECK_EQ(ParseAndVerify(String(license_text), empty_table).Error(),
                 ErrorCode {LicenseError::UnknownKeyId});
        CHECK_EQ(ParseAndVerify(String(license_text), other_table).Error(),
                 ErrorCode {LicenseError::UnknownKeyId});
    }

    SUBCASE("wrong public key for the right key_id is rejected") {
        Array<u8, k_ed25519_public_key_size> wrong_public {};
        auto const wrong_table = ArrayT<TrustedSigningKey>({
            {.id = k_test_key_id, .public_key = wrong_public},
        });
        CHECK_EQ(ParseAndVerify(String(license_text), wrong_table).Error(),
                 ErrorCode {LicenseError::InvalidSignature});
    }

    SUBCASE("tampered text fails signature check") {
        auto tampered = arena.Clone(String(license_text));
        if (tampered.size > 30) tampered[30] = tampered[30] == 'X' ? 'Y' : 'X';
        CHECK(ParseAndVerify(tampered, trusted_keys).HasError());
    }

    return k_success;
}

TEST_CASE(TestLicenseParseAll) {
    Array<u8, k_ed25519_public_key_size> public_key;
    Array<u8, k_ed25519_secret_key_size> secret_key;
    Ed25519KeypairCreate(public_key.data, secret_key.data);

    constexpr u8 k_test_key_id = 42;
    auto const trusted_keys = ArrayT<TrustedSigningKey>({
        {.id = k_test_key_id, .public_key = public_key},
    });

    ArenaAllocatorWithInlineStorage<8192> arena {PageAllocator::Instance()};

    constexpr usize k_num_licenses = 3;
    Array<Array<u8, k_package_key_size>, k_num_licenses> package_keys;
    {
        AllocatingWriter combined {arena};
        TRY(combined.writer.WriteChars("Floe license keys for test@example.com\n\n"_s));
        for (auto const i : Range(k_num_licenses)) {
            CryptoRandomBytes(package_keys[i].data, k_package_key_size);
            auto const text = REQUIRE_UNWRAP(CreateSignedLicense(k_test_key_id,
                                                                 package_keys[i],
                                                                 "test@example.com"_s,
                                                                 secret_key.data,
                                                                 arena));
            TRY(combined.writer.WriteChars(text));
        }

        auto const payloads = ParseAndVerifyAll(combined.WrittenString(), arena, trusted_keys);
        CHECK_EQ(payloads.size, k_num_licenses);
        for (auto const i : Range(k_num_licenses))
            CHECK(MemoryIsEqual(payloads[i].package_key.data, package_keys[i].data, k_package_key_size));
    }

    SUBCASE("garbage between blocks is ignored, invalid blocks skipped") {
        AllocatingWriter mixed {arena};
        TRY(mixed.writer.WriteChars("junk\n"_s));
        auto const good = REQUIRE_UNWRAP(CreateSignedLicense(k_test_key_id,
                                                             package_keys[0],
                                                             "test@example.com"_s,
                                                             secret_key.data,
                                                             arena));
        TRY(mixed.writer.WriteChars(good));
        TRY(mixed.writer.WriteChars(":FLOE PACKAGE LICENSE\nnot-valid-base64!!!\n:END\n"_s));

        CHECK_EQ(ParseAndVerifyAll(mixed.WrittenString(), arena, trusted_keys).size, 1uz);
    }

    SUBCASE("empty text yields nothing") { CHECK_EQ(ParseAndVerifyAll(""_s, arena, trusted_keys).size, 0uz); }

    return k_success;
}

} // namespace license

TEST_REGISTRATION(RegisterLicenseTests) {
    REGISTER_TEST(license::TestLicenseRoundtrip);
    REGISTER_TEST(license::TestLicenseParseAll);
}
