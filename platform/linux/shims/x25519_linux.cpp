#include "src/core/security/x25519.h"

#include <cstring>

namespace x25519 {
namespace {

using Fe = int64_t[16];

void car25519(Fe o) {
  for (int i = 0; i < 16; ++i) {
    o[i] += (1LL << 16);
    const int64_t c = o[i] >> 16;
    o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
    o[i] -= c << 16;
  }
}

void sel25519(Fe p, Fe q, int b) {
  const int64_t c = ~(b - 1);
  for (int i = 0; i < 16; ++i) {
    const int64_t t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

void pack25519(uint8_t* o, const Fe n) {
  Fe m, t;
  for (int i = 0; i < 16; ++i) t[i] = n[i];
  car25519(t);
  car25519(t);
  car25519(t);
  for (int j = 0; j < 2; ++j) {
    m[0] = t[0] - 0xffed;
    for (int i = 1; i < 15; ++i) {
      m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xffff;
    }
    m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
    const int b = static_cast<int>((m[15] >> 16) & 1);
    m[14] &= 0xffff;
    sel25519(t, m, 1 - b);
  }
  for (int i = 0; i < 16; ++i) {
    o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
    o[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
  }
}

void unpack25519(Fe o, const uint8_t* n) {
  for (int i = 0; i < 16; ++i) {
    o[i] = n[2 * i] + (static_cast<int64_t>(n[2 * i + 1]) << 8);
  }
  o[15] &= 0x7fff;
}

void A(Fe o, const Fe a, const Fe b) {
  for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}
void Z(Fe o, const Fe a, const Fe b) {
  for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}
void M(Fe o, const Fe a, const Fe b) {
  int64_t t[31] = {};
  for (int i = 0; i < 16; ++i) {
    for (int j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
  }
  for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
  for (int i = 0; i < 16; ++i) o[i] = t[i];
  car25519(o);
  car25519(o);
}
void S(Fe o, const Fe a) { M(o, a, a); }

void inv25519(Fe o, const Fe i) {
  Fe c;
  for (int a = 0; a < 16; ++a) c[a] = i[a];
  for (int a = 253; a >= 0; --a) {
    S(c, c);
    if (a != 2 && a != 4) M(c, c, i);
  }
  for (int a = 0; a < 16; ++a) o[a] = c[a];
}

void scalarmult(uint8_t* q, const uint8_t* n, const uint8_t* p) {
  uint8_t z[32];
  std::memcpy(z, n, 32);
  z[0] &= 248;
  z[31] &= 127;
  z[31] |= 64;

  Fe x, a = {1}, b = {}, c = {}, d = {1}, e, f;
  unpack25519(x, p);
  for (int i = 0; i < 16; ++i) b[i] = x[i];

  static const Fe k121665 = {0xdb41, 1};
  for (int i = 254; i >= 0; --i) {
    const int r = (z[i >> 3] >> (i & 7)) & 1;
    sel25519(a, b, r);
    sel25519(c, d, r);
    A(e, a, c);
    Z(a, a, c);
    A(c, b, d);
    Z(b, b, d);
    S(d, e);
    S(f, a);
    M(a, c, a);
    M(c, b, e);
    A(e, a, c);
    Z(a, a, c);
    S(b, a);
    Z(c, d, f);
    M(a, c, k121665);
    A(a, a, d);
    M(c, c, a);
    M(a, d, f);
    M(d, b, x);
    S(b, e);
    sel25519(a, b, r);
    sel25519(c, d, r);
  }
  inv25519(c, c);
  M(a, a, c);
  pack25519(q, a);
}

}  // namespace

bool publicKey(const uint8_t private_key[kKeySize], uint8_t public_key[kKeySize]) {
  if (!private_key || !public_key) return false;
  uint8_t base[32] = {};
  base[0] = 9;
  scalarmult(public_key, private_key, base);
  return true;
}

bool sharedSecret(const uint8_t private_key[kKeySize],
                  const uint8_t peer_public_key[kKeySize], uint8_t out[kKeySize]) {
  if (!private_key || !peer_public_key || !out) return false;
  scalarmult(out, private_key, peer_public_key);
  uint8_t acc = 0;
  for (size_t i = 0; i < kKeySize; ++i) acc |= out[i];
  return acc != 0;
}

bool selfTest() {
  // RFC 7748 section 6.1 test vector.
  static const uint8_t kAlicePriv[32] = {
      0x77, 0x07, 0x6d, 0x0a, 0x73, 0x18, 0xa5, 0x7d, 0x3c, 0x16, 0xc1, 0x72, 0x51, 0xb2, 0x66, 0x45,
      0xdf, 0x4c, 0x2f, 0x87, 0xeb, 0xc0, 0x99, 0x2a, 0xb1, 0x77, 0xfb, 0xa5, 0x1d, 0xb9, 0x2c, 0x2a};
  static const uint8_t kBobPub[32] = {
      0xde, 0x9e, 0xdb, 0x7d, 0x7b, 0x7d, 0xc1, 0xb4, 0xd3, 0x5b, 0x61, 0xc2, 0xec, 0xe4, 0x35, 0x37,
      0x3f, 0x83, 0x43, 0xc8, 0x5b, 0x78, 0x67, 0x4d, 0xad, 0xfc, 0x7e, 0x14, 0x6f, 0x88, 0x2b, 0x4f};
  static const uint8_t kExpected[32] = {
      0x4a, 0x5d, 0x9d, 0x5b, 0xa4, 0xce, 0x2d, 0xe1, 0x72, 0x8e, 0x3b, 0xf4, 0x80, 0x35, 0x0f, 0x25,
      0xe0, 0x7e, 0x21, 0xc9, 0x47, 0xd1, 0x9e, 0x33, 0x76, 0xf0, 0x9b, 0x3c, 0x1e, 0x16, 0x17, 0x42};
  uint8_t secret[32] = {};
  return sharedSecret(kAlicePriv, kBobPub, secret) && std::memcmp(secret, kExpected, 32) == 0;
}

}  // namespace x25519
