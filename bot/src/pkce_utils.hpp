#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

namespace brimstone::bot::pkce {

namespace detail {

inline constexpr std::array<uint32_t, 64> kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline constexpr uint32_t rotr32(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

inline void sha256_transform(uint32_t state[8], const uint8_t block[64]) noexcept {
    uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4 + 0]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7u) ^ rotr32(w[i - 15], 18u) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17u) ^ rotr32(w[i - 2], 19u) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];
    uint32_t f = state[5];
    uint32_t g = state[6];
    uint32_t h = state[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + kSha256K[static_cast<size_t>(i)] + w[i];
        uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

} // namespace detail

inline std::array<uint8_t, 32> sha256(const void* data, size_t len) noexcept {
    uint32_t state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    const auto* bytes = static_cast<const uint8_t*>(data);
    uint8_t block[64]{};
    size_t block_pos = 0;

    for (size_t i = 0; i < len; ++i) {
        block[block_pos++] = bytes[i];
        if (block_pos == 64) {
            detail::sha256_transform(state, block);
            block_pos = 0;
        }
    }

    block[block_pos++] = 0x80u;
    if (block_pos > 56) {
        while (block_pos < 64) {
            block[block_pos++] = 0u;
        }
        detail::sha256_transform(state, block);
        block_pos = 0;
    }
    while (block_pos < 56) {
        block[block_pos++] = 0u;
    }

    const uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    for (int i = 0; i < 8; ++i) {
        block[56 + i] = static_cast<uint8_t>((bit_len >> ((7 - i) * 8)) & 0xFFu);
    }
    detail::sha256_transform(state, block);

    std::array<uint8_t, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[static_cast<size_t>(i * 4 + 0)] = static_cast<uint8_t>((state[i] >> 24) & 0xFFu);
        digest[static_cast<size_t>(i * 4 + 1)] = static_cast<uint8_t>((state[i] >> 16) & 0xFFu);
        digest[static_cast<size_t>(i * 4 + 2)] = static_cast<uint8_t>((state[i] >> 8) & 0xFFu);
        digest[static_cast<size_t>(i * 4 + 3)] = static_cast<uint8_t>(state[i] & 0xFFu);
    }
    return digest;
}

inline std::array<uint8_t, 32> sha256(const std::string& s) noexcept {
    return sha256(s.data(), s.size());
}

// URL-safe Base64 encoding without '=' padding (RFC 7636 Appendix A).
inline std::string base64url_encode(const uint8_t* data, size_t len) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);

    size_t i = 0;
    while (i + 3 <= len) {
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out += kAlphabet[(n >> 18) & 0x3Fu];
        out += kAlphabet[(n >> 12) & 0x3Fu];
        out += kAlphabet[(n >> 6) & 0x3Fu];
        out += kAlphabet[n & 0x3Fu];
        i += 3;
    }

    const size_t rem = len - i;
    if (rem == 1) {
        const uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        out += kAlphabet[(n >> 18) & 0x3Fu];
        out += kAlphabet[(n >> 12) & 0x3Fu];
    } else if (rem == 2) {
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8);
        out += kAlphabet[(n >> 18) & 0x3Fu];
        out += kAlphabet[(n >> 12) & 0x3Fu];
        out += kAlphabet[(n >> 6) & 0x3Fu];
    }

    return out;
}

inline std::string compute_s256_challenge(const std::string& code_verifier) {
    const auto digest = sha256(code_verifier);
    return base64url_encode(digest.data(), digest.size());
}

} // namespace brimstone::bot::pkce
