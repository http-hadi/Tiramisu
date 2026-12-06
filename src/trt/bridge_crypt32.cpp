// tiramisu/src/trt/bridge_crypt32.cpp
// crypt32 bridge. See bridge_crypt32.h.
//
// No certificate store on console. Open verbs fail with ERROR-class codes
// and name the reason; Free/Close verbs succeed (freeing nothing is not a
// lie). UnityPlayer probes the cert surface at boot and an honest FALSE
// sends it down the no-cert path.
#ifndef _CRT_RAND_S
#  define _CRT_RAND_S
#endif
#include "bridge_crypt32.h"
#include "thunk.h"
#include "trt.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <mutex>
#include <new>
#include <vector>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

extern "C" void TRT_STDCALL trt_SetLastError(u32 error);

namespace {
[[maybe_unused]] constexpr u32 k_err_invalid_parameter = 87;
[[maybe_unused]] constexpr u32 k_err_no_data = 232;

namespace cryptlog {
static void line(const char* s) { trt_core_log(s); }
}
#define log_line(s_) cryptlog::line(s_)

static inline u32 rotl32(u32 x, u32 n) { return (x << n) | (x >> (32 - n)); }
static inline u32 rotr32(u32 x, u32 n) { return (x >> n) | (x << (32 - n)); }
static inline u32 load_le32(const u8* p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static inline u32 load_be32(const u8* p) {
  return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}
static inline void store_le32(u8* p, u32 v) {
  p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}
static inline void store_be32(u8* p, u32 v) {
  p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

void md5_block(u32 s[4], const u8 blk[64]) {
  static const u32 k[64] = {
    0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
    0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
    0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
    0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
    0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
    0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
    0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
    0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
  };
  static const u32 r[64] = {
    7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
    5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
    4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
    6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
  };
  u32 w[16];
  for (int i = 0; i < 16; ++i) w[i] = load_le32(blk + i * 4);
  u32 a = s[0], b = s[1], c = s[2], d = s[3];
  for (int i = 0; i < 64; ++i) {
    u32 f = 0, g = 0;
    if (i < 16)      { f = (b & c) | ((~b) & d); g = (u32)i; }
    else if (i < 32) { f = (d & b) | ((~d) & c); g = (u32)((5 * i + 1) & 15); }
    else if (i < 48) { f = b ^ c ^ d;            g = (u32)((3 * i + 5) & 15); }
    else             { f = c ^ (b | (~d));       g = (u32)((7 * i) & 15); }
    const u32 tmp = d;
    d = c; c = b;
    b = b + rotl32(a + f + k[i] + w[g], r[i]);
    a = tmp;
  }
  s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}

void sha1_block(u32 s[5], const u8 blk[64]) {
  u32 w[80];
  for (int i = 0; i < 16; ++i) w[i] = load_be32(blk + i * 4);
  for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
  u32 a = s[0], b = s[1], c = s[2], d = s[3], e = s[4];
  for (int i = 0; i < 80; ++i) {
    u32 f = 0, k = 0;
    if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
    else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1u; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
    else             { f = b ^ c ^ d;            k = 0xCA62C1D6u; }
    const u32 t = rotl32(a, 5) + f + e + k + w[i];
    e = d; d = c; c = rotl32(b, 30); b = a; a = t;
  }
  s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e;
}

void sha256_block(u32 s[8], const u8 blk[64]) {
  static const u32 k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
  };
  u32 w[64];
  for (int i = 0; i < 16; ++i) w[i] = load_be32(blk + i * 4);
  for (int i = 16; i < 64; ++i) {
    const u32 s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
    const u32 s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
    w[i] = w[i-16] + s0 + w[i-7] + s1;
  }
  u32 a=s[0], b=s[1], c=s[2], d=s[3], e=s[4], f=s[5], g=s[6], h=s[7];
  for (int i = 0; i < 64; ++i) {
    const u32 S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    const u32 ch = (e & f) ^ ((~e) & g);
    const u32 t1 = h + S1 + ch + k[i] + w[i];
    const u32 S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    const u32 maj = (a & b) ^ (a & c) ^ (b & c);
    const u32 t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
  }
  s[0]+=a; s[1]+=b; s[2]+=c; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
}

void hash_block(trt_hash_ctx* ctx, const u8 blk[64]) {
  if (ctx->alg == TRT_HASH_MD5) md5_block(ctx->state, blk);
  else if (ctx->alg == TRT_HASH_SHA1) sha1_block(ctx->state, blk);
  else if (ctx->alg == TRT_HASH_SHA256) sha256_block(ctx->state, blk);
}

constexpr u32 BCRYPT_ALG_RNG = 0xBC010001u;
constexpr u32 BCRYPT_ALG_SHA256 = 0xBC010002u;
constexpr u32 BCRYPT_ALG_SHA1 = 0xBC010003u;
constexpr u32 BCRYPT_ALG_MD5 = 0xBC010004u;

u32 alg_handle_to_hash(u32 h) {
  switch (h) {
    case BCRYPT_ALG_SHA256: return TRT_HASH_SHA256;
    case BCRYPT_ALG_SHA1:   return TRT_HASH_SHA1;
    case BCRYPT_ALG_MD5:    return TRT_HASH_MD5;
    default:                return TRT_HASH_NONE;
  }
}

bool utf16_ieq_ascii(const u16* w, const char* a) {
  if (!w || !a) return false;
  while (*w && *a) {
    u16 cw = *w;
    u16 ca = (u16)(u8)*a;
    if (cw >= 'a' && cw <= 'z') cw = (u16)(cw - 'a' + 'A');
    if (ca >= 'a' && ca <= 'z') ca = (u16)(ca - 'a' + 'A');
    if (cw != ca) return false;
    ++w; ++a;
  }
  return *w == 0 && *a == 0;
}

struct bcrypt_hash_slot {
  bool used;
  trt_hash_ctx ctx;
};
bcrypt_hash_slot g_bcrypt_hashes[64];

constexpr u32 crypto_bad_data = 0x80090005u;
constexpr u32 crypto_bad_key = 0x80090003u;
constexpr u32 crypto_bad_flags = 0x80090009u;
constexpr u32 crypto_bad_provider = 0x80090001u;  // NTE_BAD_UID
constexpr u32 crypto_bad_type = 0x8009000au;
constexpr u32 crypto_bad_hash = 0x80090002u;
[[maybe_unused]] constexpr u32 crypto_no_backend = 50;
constexpr u64 crypto_provider = 0xC4190001u;

int crypto_fail(u32 error) {
  trt_SetLastError(error);
  return 0;
}

struct rsa_public_blob {
  u32 bits, exponent;
  const u8* modulus;
};

bool read_rsa_blob(const u8* data, u32 size, rsa_public_blob& key) {
  if (size < 20 || data[0] != 6 || data[1] != 2 || data[2] || data[3] ||
      load_le32(data + 8) != 0x31415352u) return false;  // PUBLICKEYBLOB, RSA1
  const u32 alg = load_le32(data + 4);
  key = {load_le32(data + 12), load_le32(data + 16), data + 20};
  return (alg == 0xa400u || alg == 0x2400u) && key.bits >= 384 &&
         key.bits <= 16384 && key.bits % 8 == 0 && size - 20 >= key.bits / 8 &&
         key.exponent >= 3 && (key.exponent & 1);
}

using der_bytes = std::vector<u8>;

void der_field(der_bytes& dest, u8 tag, const u8* bytes, size_t size) {
  dest.push_back(tag);
  if (size < 128) {
    dest.push_back(static_cast<u8>(size));
  } else {
    u8 length[sizeof(size_t)];
    size_t n = 0;
    for (size_t value = size; value; value >>= 8)
      length[n++] = static_cast<u8>(value);
    dest.push_back(static_cast<u8>(0x80 | n));
    while (n) dest.push_back(length[--n]);
  }
  if (size) dest.insert(dest.end(), bytes, bytes + size);
}

void der_field(der_bytes& dest, u8 tag, const der_bytes& bytes) {
  der_field(dest, tag, bytes.data(), bytes.size());
}

void der_base128(der_bytes& dest, u64 value) {
  u8 groups[10];
  unsigned n = 0;
  do {
    groups[n++] = static_cast<u8>(value & 0x7f);
    value >>= 7;
  } while (value);
  while (n > 1) dest.push_back(groups[--n] | 0x80);
  dest.push_back(groups[0]);
}

bool der_oid(const char* text, der_bytes& bytes) {
  if (!text) return false;
  u64 first = 0;
  unsigned part = 0;
  for (const char* cursor = text; ; ++part) {
    if (*cursor < '0' || *cursor > '9') return false;
    u64 value = 0;
    do {
      const unsigned digit = *cursor++ - '0';
      if (value > (UINT64_MAX - digit) / 10 || cursor - text > 256) return false;
      value = value * 10 + digit;
    } while (*cursor >= '0' && *cursor <= '9');
    if (part == 0) {
      if (value > 2) return false;
      first = value;
    } else if (part == 1) {
      if ((first != 2 && value > 39) || value > UINT64_MAX - first * 40)
        return false;
      der_base128(bytes, first * 40 + value);
    } else {
      der_base128(bytes, value);
    }
    if (*cursor == '\0') return part >= 1;
    if (*cursor++ != '.') return false;
  }
}

void der_rsa_integer(der_bytes& dest, const u8* little_endian, size_t size) {
  while (size > 1 && little_endian[size - 1] == 0) --size;
  der_bytes bytes;
  if (little_endian[size - 1] & 0x80) bytes.push_back(0);
  bytes.insert(bytes.end(), std::make_reverse_iterator(little_endian + size),
               std::make_reverse_iterator(little_endian));
  der_field(dest, 0x02, bytes);
}

bool valid_der_blob(const trt_crypt_blob& blob) {
  return blob.size <= 16 * 1024 * 1024 && (blob.bytes || !blob.size);
}

#ifdef _WIN32
struct legacy_key {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_KEY_HANDLE key = nullptr;
  u64 handle = 0;
  u32 rsa_bytes = 0;
  std::array<u8, 16> iv{};

  void reset() {
    if (key) ::BCryptDestroyKey(key);
    if (algorithm) ::BCryptCloseAlgorithmProvider(algorithm, 0);
    *this = {};
  }
};

std::mutex g_legacy_key_mutex;
std::array<legacy_key, 64> g_legacy_keys;
u64 g_next_legacy_key = 0xC7000001u;

legacy_key* find_legacy_key(u64 handle) {
  if (!handle) return nullptr;
  const auto it = std::find_if(g_legacy_keys.begin(), g_legacy_keys.end(),
      [handle](const legacy_key& key) { return key.handle == handle; });
  return it == g_legacy_keys.end() ? nullptr : &*it;
}

bool import_rsa(legacy_key& slot, const rsa_public_blob& key) {
  u8 exponent[4];
  store_be32(exponent, key.exponent);
  const u8* start = exponent;
  while (!*start) ++start;
  const auto exponent_bytes = static_cast<u32>(exponent + 4 - start);
  const u32 modulus_bytes = key.bits / 8;
  BCRYPT_RSAKEY_BLOB header{BCRYPT_RSAPUBLIC_MAGIC, key.bits, exponent_bytes,
                            modulus_bytes, 0, 0};
  std::array<u8, sizeof(header) + 4 + 2048> blob{};
  memcpy(blob.data(), &header, sizeof(header));
  memcpy(blob.data() + sizeof(header), start, exponent_bytes);
  std::reverse_copy(key.modulus, key.modulus + modulus_bytes,
                    blob.data() + sizeof(header) + exponent_bytes);
  if (::BCryptOpenAlgorithmProvider(&slot.algorithm, BCRYPT_RSA_ALGORITHM, nullptr, 0) < 0 ||
      ::BCryptImportKeyPair(slot.algorithm, nullptr, BCRYPT_RSAPUBLIC_BLOB, &slot.key,
          blob.data(), sizeof(header) + exponent_bytes + modulus_bytes, 0) < 0) return false;
  slot.rsa_bytes = modulus_bytes;
  return true;
}

bool import_aes(legacy_key& slot, const u8* key, u32 size) {
  // CNG owns the key object and its lifetime. Keep the algorithm provider
  // open until the corresponding synthetic CryptoAPI key is destroyed.
  WCHAR mode[] = BCRYPT_CHAIN_MODE_CBC;
  return ::BCryptOpenAlgorithmProvider(&slot.algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0) >= 0 &&
      ::BCryptSetProperty(slot.algorithm, BCRYPT_CHAINING_MODE,
                         reinterpret_cast<PUCHAR>(mode), sizeof(mode), 0) >= 0 &&
      ::BCryptGenerateSymmetricKey(slot.algorithm, &slot.key, nullptr, 0,
                                  const_cast<u8*>(key), size, 0) >= 0;
}
#endif
}  // namespace

extern "C" {

int TRT_GUEST_ABI trt_CryptImportKey(u64 provider, const u8* data, u32 size,
                                   u64 public_key, u32 flags, u64* key) {
  if (!key) return crypto_fail(k_err_invalid_parameter);
  *key = 0;
  if (provider != crypto_provider) return crypto_fail(crypto_bad_provider);
  if (flags & ~1u) return crypto_fail(crypto_bad_flags);  // CRYPT_EXPORTABLE
  if (public_key) return crypto_fail(crypto_bad_key);   // wrapped key blobs need a CSP
  if (!data || size < 8) return crypto_fail(crypto_bad_data);
  const bool rsa = data[0] == 6;
  rsa_public_blob public_blob{};
  u32 aes_bytes = 0;
  if (rsa) {
    if (!read_rsa_blob(data, size, public_blob)) return crypto_fail(crypto_bad_data);
  } else if (data[0] == 8) {  // PLAINTEXTKEYBLOB
    if (size < 12 || data[1] != 2 || data[2] || data[3]) return crypto_fail(crypto_bad_data);
    switch (load_le32(data + 4)) {
      case 0x660e: aes_bytes = 16; break;
      case 0x660f: aes_bytes = 24; break;
      case 0x6610: aes_bytes = 32; break;
      default: return crypto_fail(0x80090008u);  // NTE_BAD_ALGID
    }
    if (size != 12 + aes_bytes || load_le32(data + 8) != aes_bytes)
      return crypto_fail(crypto_bad_data);
  } else {
    return crypto_fail(crypto_bad_type);
  }
#ifdef _WIN32
  std::lock_guard lock(g_legacy_key_mutex);
  const auto slot = std::find_if(g_legacy_keys.begin(), g_legacy_keys.end(),
      [](const legacy_key& entry) { return entry.handle == 0; });
  if (slot == g_legacy_keys.end() || g_next_legacy_key > 0xC7ffffffu) return crypto_fail(8);
  if (!(rsa ? import_rsa(*slot, public_blob) : import_aes(*slot, data + 12, aes_bytes))) {
    slot->reset();
    return crypto_fail(crypto_bad_data);
  }
  slot->handle = g_next_legacy_key++;
  *key = slot->handle;
  return 1;
#else
  return crypto_fail(crypto_no_backend);
#endif
}

int TRT_GUEST_ABI trt_CryptEncrypt(u64 handle, u64 hash, int final, u32 flags,
                                  u8* data, u32* size, u32 capacity) {
  if (!size) return crypto_fail(k_err_invalid_parameter);
  if (hash) return crypto_fail(crypto_bad_hash);
#ifdef _WIN32
  std::lock_guard lock(g_legacy_key_mutex);
  auto* key = find_legacy_key(handle);
  if (!key) return crypto_fail(crypto_bad_key);
  const u32 in = *size;
  u32 required;
  ULONG written = 0;
  if (key->rsa_bytes) {
    if (flags & ~0x40u) return crypto_fail(crypto_bad_flags);  // CRYPT_OAEP
    required = key->rsa_bytes;
    const u32 overhead = flags ? 42 : 11;
    if (!final || required < overhead || in > required - overhead)
      return crypto_fail(crypto_bad_data);
    if (!data || capacity < required) {
      *size = required;
      return data ? crypto_fail(234) : 1;
    }
    std::array<u8, 2048> cipher{};
    BCRYPT_OAEP_PADDING_INFO oaep{BCRYPT_SHA1_ALGORITHM, nullptr, 0};
    if (::BCryptEncrypt(key->key, data, in, flags ? &oaep : nullptr, nullptr, 0,
         cipher.data(), required, &written, flags ? BCRYPT_PAD_OAEP : BCRYPT_PAD_PKCS1) < 0)
      return crypto_fail(crypto_bad_data);
    // CryptoAPI represents RSA ciphertext in little-endian order.
    std::reverse_copy(cipher.data(), cipher.data() + written, data);
  } else {
    if (flags) return crypto_fail(crypto_bad_flags);
    if ((!final && in % 16) || (final && in > UINT32_MAX - 16))
      return crypto_fail(crypto_bad_data);
    required = final ? in - in % 16 + 16 : in;
    if (!data || capacity < required) {
      *size = required;
      return data ? crypto_fail(234) : 1;
    }
    if (!required) return 1;
    auto iv = key->iv;
    if (::BCryptEncrypt(key->key, data, in, nullptr, iv.data(), sizeof(iv),
                        data, capacity, &written, final ? BCRYPT_BLOCK_PADDING : 0) < 0)
      return crypto_fail(crypto_bad_data);
    if (final) key->iv.fill(0);
    else memcpy(key->iv.data(), data + written - key->iv.size(), key->iv.size());
  }
  *size = written;
  return 1;
#else
  (void)handle; (void)final; (void)flags; (void)data; (void)capacity;
  return crypto_fail(crypto_no_backend);
#endif
}

int TRT_GUEST_ABI trt_CryptDecrypt(u64 handle, u64 hash, int final, u32 flags,
                                  u8* data, u32* size) {
  if (!size || !data) return crypto_fail(k_err_invalid_parameter);
  if (hash) return crypto_fail(crypto_bad_hash);
  if (flags) return crypto_fail(crypto_bad_flags);
#ifdef _WIN32
  std::lock_guard lock(g_legacy_key_mutex);
  auto* key = find_legacy_key(handle);
  if (!key || key->rsa_bytes) return crypto_fail(crypto_bad_key);
  if (*size % 16 || (final && !*size)) return crypto_fail(crypto_bad_data);
  if (!*size) return 1;
  auto iv = key->iv;
  std::array<u8, 16> next_iv;
  memcpy(next_iv.data(), data + *size - next_iv.size(), next_iv.size());
  ULONG written = 0;
  if (::BCryptDecrypt(key->key, data, *size, nullptr, iv.data(), sizeof(iv),
                      data, *size, &written, final ? BCRYPT_BLOCK_PADDING : 0) < 0)
    return crypto_fail(crypto_bad_data);
  if (final) key->iv.fill(0);
  else key->iv = next_iv;
  *size = written;
  return 1;
#else
  (void)handle; (void)final;
  return crypto_fail(crypto_no_backend);
#endif
}

int TRT_GUEST_ABI trt_CryptDestroyKey(u64 handle) {
#ifdef _WIN32
  std::lock_guard lock(g_legacy_key_mutex);
  if (auto* key = find_legacy_key(handle)) {
    key->reset();
    return 1;
  }
#else
  (void)handle;
#endif
  return crypto_fail(crypto_bad_key);
}

void trt_crypto_keys_reset(void) {
#ifdef _WIN32
  std::lock_guard lock(g_legacy_key_mutex);
  for (auto& key : g_legacy_keys) key.reset();
#endif
}

int TRT_GUEST_ABI trt_CryptEncodeObject(u32 encoding, const char* type,
                                      const void* info, u8* encoded, u32* size) {
  if (!(encoding & 1u) || !type || !info || !size)
    return crypto_fail(k_err_invalid_parameter);
  try {
    der_bytes bytes;
    switch (reinterpret_cast<uintptr_t>(type)) {
      case 8: {  // X509_PUBLIC_KEY_INFO
        const auto& key = *static_cast<const trt_crypt_public_key_info*>(info);
        if (!valid_der_blob(key.parameters) || !valid_der_blob(key.public_key) ||
            key.unused_bits > 7 || (!key.public_key.size && key.unused_bits))
          return crypto_fail(k_err_invalid_parameter);
        der_bytes oid, algorithm, sequence, bits;
        if (!der_oid(key.algorithm, oid)) return crypto_fail(k_err_invalid_parameter);
        der_field(algorithm, 0x06, oid);
        if (key.parameters.size)
          algorithm.insert(algorithm.end(), key.parameters.bytes,
                           key.parameters.bytes + key.parameters.size);
        der_field(sequence, 0x30, algorithm);
        bits.push_back(static_cast<u8>(key.unused_bits));
        if (key.public_key.size) {
          bits.insert(bits.end(), key.public_key.bytes, key.public_key.bytes + key.public_key.size);
          bits.back() &= static_cast<u8>(0xffu << key.unused_bits);
        }
        der_field(sequence, 0x03, bits);
        der_field(bytes, 0x30, sequence);
        break;
      }
      case 19: {  // RSA_CSP_PUBLICKEYBLOB
        const auto* blob = static_cast<const u8*>(info);
        const u32 bits = load_le32(blob + 12);
        rsa_public_blob key{};
        if (bits > 16384 || !read_rsa_blob(blob, 20 + bits / 8, key))
          return crypto_fail(crypto_bad_data);
        u8 exponent[4];
        store_le32(exponent, key.exponent);
        der_bytes sequence;
        der_rsa_integer(sequence, key.modulus, key.bits / 8);
        der_rsa_integer(sequence, exponent, sizeof(exponent));
        der_field(bytes, 0x30, sequence);
        break;
      }
      case 25: {  // X509_OCTET_STRING
        const auto& blob = *static_cast<const trt_crypt_blob*>(info);
        if (!valid_der_blob(blob)) return crypto_fail(k_err_invalid_parameter);
        der_field(bytes, 0x04, blob.bytes, blob.size);
        break;
      }
      default:
        return crypto_fail(0x80092004u);  // CRYPT_E_NOT_FOUND
    }
    const u32 capacity = encoded ? *size : 0;
    *size = static_cast<u32>(bytes.size());
    if (!encoded) return 1;
    if (capacity < *size) return crypto_fail(234);
    memcpy(encoded, bytes.data(), *size);
    return 1;
  } catch (const std::bad_alloc&) {
    return crypto_fail(8);
  }
}

// DXBC uses MD5's compression function with a different final block layout.
// The layout is documented by ComputeHashRetail in DirectXShaderCompiler.
void trt_dxbc_checksum(const u8* bytes, u32 size, u8 digest[16]) {
  u32 state[] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
  u32 remaining = size;
  while (remaining >= 64) {
    md5_block(state, bytes);
    bytes += 64;
    remaining -= 64;
  }

  u8 block[64]{};
  if (remaining >= 56) {
    memcpy(block, bytes, remaining);
    block[remaining] = 0x80;
    md5_block(state, block);
    memset(block, 0, sizeof(block));
  } else {
    memcpy(block + 4, bytes, remaining);
    block[4 + remaining] = 0x80;
  }
  store_le32(block, size << 3);
  store_le32(block + 60, 1u | (size << 1));
  md5_block(state, block);
  for (unsigned i = 0; i < 4; ++i) store_le32(digest + 4 * i, state[i]);
}

void trt_csprng_fill(u8* out, u32 len) {
  if (!out || !len) return;
#ifdef _WIN32
  u32 pos = 0;
  while (pos < len) {
    unsigned int val = 0;
    if (rand_s(&val) != 0) val = (unsigned int)clock() ^ 0x9E3779B9u;
    const u32 n = (len - pos < 4) ? (len - pos) : 4;
    memcpy(out + pos, &val, n);
    pos += n;
  }
#else
  FILE* f = fopen("/dev/urandom", "rb");
  u32 got = 0;
  if (f) {
    got = (u32)fread(out, 1, len, f);
    fclose(f);
  }
  if (got < len) {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    u64 st = (u64)ts.tv_nsec ^ ((u64)ts.tv_sec << 32) ^ 0xA5A55A5Au;
    for (u32 i = got; i < len; ++i) {
      st = st * 6364136223846793005ull + 1442695040888963407ull;
      out[i] = (u8)(st >> 56);
    }
  }
#endif
}

u32 trt_hash_digest_len(u32 alg) {
  switch (alg) {
    case TRT_HASH_MD5:    return 16;
    case TRT_HASH_SHA1:   return 20;
    case TRT_HASH_SHA256: return 32;
    default:              return 0;
  }
}

void trt_hash_init(trt_hash_ctx* ctx, u32 alg) {
  if (!ctx) return;
  memset(ctx, 0, sizeof(*ctx));
  ctx->alg = alg;
  if (alg == TRT_HASH_MD5) {
    ctx->state[0] = 0x67452301u; ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu; ctx->state[3] = 0x10325476u;
  } else if (alg == TRT_HASH_SHA1) {
    ctx->state[0] = 0x67452301u; ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu; ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xc3d2e1f0u;
  } else if (alg == TRT_HASH_SHA256) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
  }
}

void trt_hash_update(trt_hash_ctx* ctx, const u8* data, u32 len) {
  if (!ctx || !data || !len) return;
  ctx->total_bytes += len;
  u32 pos = 0;
  if (ctx->buf_len > 0) {
    const u32 room = 64 - ctx->buf_len;
    const u32 take = len < room ? len : room;
    memcpy(ctx->buf + ctx->buf_len, data, take);
    ctx->buf_len += take;
    pos += take;
    if (ctx->buf_len == 64) {
      hash_block(ctx, ctx->buf);
      ctx->buf_len = 0;
    }
  }
  while (pos + 64 <= len) {
    hash_block(ctx, data + pos);
    pos += 64;
  }
  if (pos < len) {
    memcpy(ctx->buf, data + pos, len - pos);
    ctx->buf_len = len - pos;
  }
}

void trt_hash_final(trt_hash_ctx* ctx, u8* out) {
  if (!ctx || !out) return;
  const u64 bits = ctx->total_bytes * 8ull;
  u8 pad[72];
  memset(pad, 0, sizeof(pad));
  pad[0] = 0x80;
  const u32 rem = ctx->buf_len;
  const u32 pad_len = (rem < 56) ? (56 - rem) : (120 - rem);
  trt_hash_update(ctx, pad, pad_len);
  u8 len_blk[8];
  if (ctx->alg == TRT_HASH_MD5) {
    store_le32(len_blk, (u32)(bits & 0xFFFFFFFFu));
    store_le32(len_blk + 4, (u32)(bits >> 32));
  } else {
    store_be32(len_blk, (u32)(bits >> 32));
    store_be32(len_blk + 4, (u32)(bits & 0xFFFFFFFFu));
  }
  trt_hash_update(ctx, len_blk, 8);
  if (ctx->alg == TRT_HASH_MD5) {
    for (int i = 0; i < 4; ++i) store_le32(out + i * 4, ctx->state[i]);
  } else if (ctx->alg == TRT_HASH_SHA1) {
    for (int i = 0; i < 5; ++i) store_be32(out + i * 4, ctx->state[i]);
  } else if (ctx->alg == TRT_HASH_SHA256) {
    for (int i = 0; i < 8; ++i) store_be32(out + i * 4, ctx->state[i]);
  }
}

u32 TRT_GUEST_ABI trt_BCryptOpenAlgorithmProvider(void** out_alg,
                                                 const u16* alg_id,
                                                 const u16* impl, u32 flags) {
  (void)impl; (void)flags;
  if (!out_alg || !alg_id) return 0xC000000Du;
  u32 h = 0;
  if (utf16_ieq_ascii(alg_id, "RNG")) h = BCRYPT_ALG_RNG;
  else if (utf16_ieq_ascii(alg_id, "SHA256")) h = BCRYPT_ALG_SHA256;
  else if (utf16_ieq_ascii(alg_id, "SHA1")) h = BCRYPT_ALG_SHA1;
  else if (utf16_ieq_ascii(alg_id, "MD5")) h = BCRYPT_ALG_MD5;
  if (!h) {
    char utf8[64];
    trt_utf16_to_utf8(alg_id, utf8, sizeof(utf8));
    char line[128];
    snprintf(line, sizeof(line),
             "bcrypt: BCryptOpenAlgorithmProvider('%s') -> STATUS_NOT_FOUND",
             utf8);
    log_line(line);
    *out_alg = nullptr;
    return 0xC0000225u;
  }
  *out_alg = (void*)(uintptr_t)h;
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptCloseAlgorithmProvider(void* alg, u32 flags) {
  (void)alg; (void)flags;
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptGenRandom(void* alg, u8* buf, u32 len, u32 flags) {
  const u32 h = (u32)(uintptr_t)alg;
  if (!buf && len > 0) return 0xC000000Du;
  if (alg && h != BCRYPT_ALG_RNG && !(flags & 0x2u)) return 0xC0000008u;
  trt_csprng_fill(buf, len);
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptGetProperty(void* obj, const u16* prop, u8* out,
                                        u32 cb_out, u32* cb_res, u32 flags) {
  (void)flags;
  if (!prop) return 0xC000000Du;
  u32 val = 0;
  const u32 h = (u32)(uintptr_t)obj;
  u32 alg = alg_handle_to_hash(h);
  if (!alg && (h >> 16) == 0xBC02u) {
    const u32 idx = h & 0xFFFFu;
    if (idx < 64 && g_bcrypt_hashes[idx].used) alg = g_bcrypt_hashes[idx].ctx.alg;
  }
  if (utf16_ieq_ascii(prop, "HashDigestLength")) {
    val = trt_hash_digest_len(alg);
    if (!val) return 0xC00000BBu;
  } else if (utf16_ieq_ascii(prop, "ObjectLength")) {
    val = (u32)sizeof(trt_hash_ctx);
  } else {
    return 0xC00000BBu;
  }
  if (cb_res) *cb_res = 4;
  if (!out) return 0;
  if (cb_out < 4) return 0xC0000023u;
  memcpy(out, &val, 4);
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptCreateHash(void* alg, void** out_hash,
                                       u8* hash_obj, u32 cb_hash_obj,
                                       u8* secret, u32 cb_secret, u32 flags) {
  (void)hash_obj; (void)cb_hash_obj; (void)secret; (void)cb_secret; (void)flags;
  const u32 ha = alg_handle_to_hash((u32)(uintptr_t)alg);
  if (!out_hash || !ha) return 0xC000000Du;
  for (u32 i = 0; i < 64; ++i) {
    if (!g_bcrypt_hashes[i].used) {
      g_bcrypt_hashes[i].used = true;
      trt_hash_init(&g_bcrypt_hashes[i].ctx, ha);
      *out_hash = (void*)(uintptr_t)(0xBC020000u | i);
      return 0;
    }
  }
  return 0xC000009Au;
}

u32 TRT_GUEST_ABI trt_BCryptHashData(void* hash, const u8* in, u32 cb_in,
                                     u32 flags) {
  (void)flags;
  const u32 h = (u32)(uintptr_t)hash;
  if ((h >> 16) != 0xBC02u || (h & 0xFFFFu) >= 64 ||
      !g_bcrypt_hashes[h & 0xFFFFu].used)
    return 0xC0000008u;
  trt_hash_update(&g_bcrypt_hashes[h & 0xFFFFu].ctx, in, cb_in);
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptFinishHash(void* hash, u8* out, u32 cb_out,
                                       u32 flags) {
  (void)flags;
  const u32 h = (u32)(uintptr_t)hash;
  if ((h >> 16) != 0xBC02u || (h & 0xFFFFu) >= 64 ||
      !g_bcrypt_hashes[h & 0xFFFFu].used)
    return 0xC0000008u;
  trt_hash_ctx* ctx = &g_bcrypt_hashes[h & 0xFFFFu].ctx;
  const u32 need = trt_hash_digest_len(ctx->alg);
  if (!out || cb_out < need) return 0xC0000023u;
  trt_hash_final(ctx, out);
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptDestroyHash(void* hash) {
  const u32 h = (u32)(uintptr_t)hash;
  if ((h >> 16) != 0xBC02u || (h & 0xFFFFu) >= 64) return 0xC0000008u;
  g_bcrypt_hashes[h & 0xFFFFu].used = false;
  return 0;
}

u32 TRT_GUEST_ABI trt_BCryptHash(void* alg, u8* secret, u32 cb_secret,
                                 const u8* in, u32 cb_in, u8* out, u32 cb_out) {
  (void)secret; (void)cb_secret;
  const u32 ha = alg_handle_to_hash((u32)(uintptr_t)alg);
  if (!ha || !out || cb_out < trt_hash_digest_len(ha)) return 0xC000000Du;
  trt_hash_ctx ctx;
  trt_hash_init(&ctx, ha);
  trt_hash_update(&ctx, in, cb_in);
  trt_hash_final(&ctx, out);
  return 0;
}

int trt_bridge_register_bcrypt(void) {
  static const trt_named_fn k_bcrypt_fns[] = {
      {"BCryptOpenAlgorithmProvider", (void*)&trt_BCryptOpenAlgorithmProvider},
      {"BCryptCloseAlgorithmProvider", (void*)&trt_BCryptCloseAlgorithmProvider},
      {"BCryptGenRandom", (void*)&trt_BCryptGenRandom},
      {"BCryptGetProperty", (void*)&trt_BCryptGetProperty},
      {"BCryptCreateHash", (void*)&trt_BCryptCreateHash},
      {"BCryptHashData", (void*)&trt_BCryptHashData},
      {"BCryptFinishHash", (void*)&trt_BCryptFinishHash},
      {"BCryptDestroyHash", (void*)&trt_BCryptDestroyHash},
      {"BCryptHash", (void*)&trt_BCryptHash},
  };
  trt_module_register("bcrypt.dll", TRT_ROUTE_BUILTIN, k_bcrypt_fns,
                      (int)(sizeof(k_bcrypt_fns) / sizeof(k_bcrypt_fns[0])));
  return 0;
}

void* TRT_GUEST_ABI crypt_CertOpenSystemStoreW(void* /*hprov*/, const u16* name) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertOpenSystemStoreW -> NULL (no cert store on console; "
           "store=%s)", name ? "named" : "default");
  log_line(line);
  return nullptr;
}

void* TRT_GUEST_ABI crypt_CertOpenSystemStoreA(void* /*hprov*/, const char* name) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertOpenSystemStoreA -> NULL (no cert store on console; "
           "store=%s)", name ? name : "default");
  log_line(line);
  return nullptr;
}

void* TRT_GUEST_ABI crypt_CertOpenStore(const void* provider, u32 encoding,
                                        void* hprov, u32 flags, const void* para) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertOpenStore -> NULL (no cert store on console)");
  log_line(line);
  (void)provider; (void)encoding; (void)hprov; (void)flags; (void)para;
  return nullptr;
}

int TRT_GUEST_ABI crypt_CertCloseStore(void* store, u32 flags) {
  char line[128];
  snprintf(line, sizeof(line),
           "crypt32: CertCloseStore -> TRUE (no store was ever open)");
  log_line(line);
  (void)store; (void)flags;
  return 1;
}

int TRT_GUEST_ABI crypt_CertAddEncodedCertificateToStore(void* store,
                                                         u32 encoding,
                                                         const u8* cert,
                                                         u32 clen, u32 add,
                                                         void** ctx) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertAddEncodedCertificateToStore -> FALSE (no cert store "
           "on console)");
  log_line(line);
  (void)store; (void)encoding; (void)cert; (void)clen; (void)add;
  if (ctx) *ctx = nullptr;
  return 0;
}

void* TRT_GUEST_ABI crypt_CertGetCertificateChain(void* engine, void* leaf,
                                                  void* time, void* store,
                                                  void* para, u32 flags,
                                                  void* rsv) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertGetCertificateChain -> FALSE (no cert engine on "
           "console)");
  log_line(line);
  (void)engine; (void)leaf; (void)time; (void)store; (void)para; (void)flags;
  (void)rsv;
  return nullptr;
}

int TRT_GUEST_ABI crypt_CertVerifyCertificateChainPolicy(void* policy,
                                                         void* chain,
                                                         void* para,
                                                         void* status) {
  char line[160];
  snprintf(line, sizeof(line),
           "crypt32: CertVerifyCertificateChainPolicy -> FALSE (no chain was "
           "built: no cert engine)");
  log_line(line);
  (void)policy; (void)chain; (void)para; (void)status;
  return 0;
}

void TRT_GUEST_ABI crypt_CertFreeCertificateContext(void* ctx) {
  char line[128];
  snprintf(line, sizeof(line),
           "crypt32: CertFreeCertificateContext -> freed (nothing allocated)");
  log_line(line);
  (void)ctx;
}

void TRT_GUEST_ABI crypt_CertFreeCertificateChain(void* chain) {
  char line[128];
  snprintf(line, sizeof(line),
           "crypt32: CertFreeCertificateChain -> freed (nothing allocated)");
  log_line(line);
  (void)chain;
}

extern void TRT_STDCALL trt_SetLastError(u32 err);

void* TRT_GUEST_ABI crypt_CertEnumCertificatesInStore(void* store,
                                                     void* prev_ctx) {
  (void)store; (void)prev_ctx;
  log_line("crypt32: CertEnumCertificatesInStore -> NULL (empty store)");
  trt_SetLastError(0x80092004u);  // CRYPT_E_NOT_FOUND
  return nullptr;
}

int TRT_GUEST_ABI crypt_CertGetCertificateContextProperty(void* ctx, u32 prop,
                                                          void* data,
                                                          u32* cb_data) {
  (void)ctx; (void)prop; (void)data;
  if (cb_data) *cb_data = 0;
  log_line("crypt32: CertGetCertificateContextProperty -> FALSE (no context)");
  trt_SetLastError(0x80092004u);  // CRYPT_E_NOT_FOUND
  return 0;
}

int TRT_GUEST_ABI crypt_CryptBinaryToStringA(const u8* bin, u32 cb_bin,
                                           u32 flags, char* str, u32* pcch) {
  if (!pcch || (!bin && cb_bin > 0)) {
    trt_SetLastError(87);
    return 0;
  }
  const u32 fmt = flags & 0x0FFFFFFFu;
  const bool nocrlf = (flags & 0x40000000u) != 0 || (flags & 0x80000000u) != 0;
  if (fmt == 0x04u /*CRYPT_STRING_HEX*/ || fmt == 0x0Cu /*CRYPT_STRING_HEXRAW*/) {
    static const char k_hex[] = "0123456789abcdef";
    const bool spaces = (fmt == 0x04u);
    const u32 chars = cb_bin ? (cb_bin * (spaces ? 3u : 2u) - (spaces ? 1u : 0u)) : 0u;
    const u32 need = chars + (nocrlf ? 1u : 3u);
    if (!str) { *pcch = need; return 1; }
    if (*pcch < need) { *pcch = need; trt_SetLastError(234); return 0; }
    u32 pos = 0;
    for (u32 i = 0; i < cb_bin; ++i) {
      if (spaces && i > 0) str[pos++] = ' ';
      str[pos++] = k_hex[(bin[i] >> 4) & 0xFu];
      str[pos++] = k_hex[bin[i] & 0xFu];
    }
    if (!nocrlf) { str[pos++] = '\r'; str[pos++] = '\n'; }
    str[pos] = 0;
    *pcch = pos;
    return 1;
  }
  if (fmt == 0x01u /*CRYPT_STRING_BASE64*/ || fmt == 0x00u /*BASE64HEADER*/) {
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const u32 body_len = ((cb_bin + 2u) / 3u) * 4u;
    const char* hdr = (fmt == 0x00u) ? "-----BEGIN CERTIFICATE-----\r\n" : "";
    const char* ftr = (fmt == 0x00u) ? "-----END CERTIFICATE-----\r\n" : "";
    const u32 hl = (u32)strlen(hdr), fl = (u32)strlen(ftr);
    const u32 crlf_len = (nocrlf || fmt == 0x00u) ? (fmt == 0x00u ? 2u : 0u) : 2u;
    const u32 need = hl + body_len + crlf_len + fl + 1u;
    if (!str) { *pcch = need; return 1; }
    if (*pcch < need) { *pcch = need; trt_SetLastError(234); return 0; }
    u32 pos = 0;
    if (hl) { memcpy(str + pos, hdr, hl); pos += hl; }
    for (u32 i = 0; i < cb_bin; i += 3u) {
      const u32 b0 = bin[i];
      const u32 b1 = (i + 1u < cb_bin) ? bin[i + 1u] : 0u;
      const u32 b2 = (i + 2u < cb_bin) ? bin[i + 2u] : 0u;
      const u32 t = (b0 << 16) | (b1 << 8) | b2;
      str[pos++] = k_b64[(t >> 18) & 0x3Fu];
      str[pos++] = k_b64[(t >> 12) & 0x3Fu];
      str[pos++] = (i + 1u < cb_bin) ? k_b64[(t >> 6) & 0x3Fu] : '=';
      str[pos++] = (i + 2u < cb_bin) ? k_b64[t & 0x3Fu] : '=';
    }
    if (crlf_len) { str[pos++] = '\r'; str[pos++] = '\n'; }
    if (fl) { memcpy(str + pos, ftr, fl); pos += fl; }
    str[pos] = 0;
    *pcch = pos;
    return 1;
  }
  log_line("crypt32: CryptBinaryToStringA unsupported format -> FALSE");
  trt_SetLastError(87);
  return 0;
}

// CertFindCertificateInStore: no cert store exists on the console, so no
// certificate can ever match. NULL = "not found" (real Win32 semantics for an
// empty store); OpenSSL treats it as untrusted and fails TLS by name.
void* TRT_GUEST_ABI crypt_CertFindCertificateInStore(void* /*hCertStore*/,
                                                     u32 /*dwCertEncodingType*/,
                                                     u32 /*dwFindFlags*/,
                                                     u32 /*dwFindType*/,
                                                     const void* /*pvFindPara*/,
                                                     void* /*pPrevCertContext*/) {
  log_line("crypt32: CertFindCertificateInStore -> NULL (store is empty on "
           "console; TLS cert paths fail named)");
  return nullptr;
}

// CertDuplicateCertificateContext: no refcounted store exists on console; treat
// the input context as already owned and return it (identity duplicate).
void* TRT_GUEST_ABI crypt_CertDuplicateCertificateContext(void* pCertContext) {
  return pCertContext;
}

// ---- CryptEncodeObject ---------------------------------------------------
// Telemetry (Master Key): CryptEncodeObject fell through to the OS. The
// struct types games actually encode are the two name forms below; both
// get real DER output. Anything else fails with ERROR_INVALID_PARAMETER,
// the API's own answer for an unknown struct type.
struct crypt32_blob {
  u32 cb;
  u8* pb;
};
struct crypt32_rdn_attr {
  const char* oid;
  u32 value_type;
  crypt32_blob value;
};
struct crypt32_rdn {
  u32 count;
  crypt32_rdn_attr* attrs;
};
struct crypt32_name_info {
  u32 count;
  crypt32_rdn* rdns;
};
struct crypt32_name_value {
  u32 value_type;
  crypt32_blob value;
};

struct der_buf {
  u8 data[8192];
  u32 len = 0;
  bool ok = true;
  void put(u8 b) {
    if (len < sizeof(data)) data[len++] = b;
    else ok = false;
  }
  void putn(const u8* p, u32 n) {
    for (u32 i = 0; i < n; ++i) put(p[i]);
  }
};
static void der_len(der_buf& b, u32 n) {
  if (n < 0x80) {
    b.put((u8)n);
  } else if (n < 256) {
    b.put(0x81);
    b.put((u8)n);
  } else {
    b.put(0x82);
    b.put((u8)(n >> 8));
    b.put((u8)n);
  }
}
static void der_oid(der_buf& out, const char* oid) {
  // Parse "a.b.c..." — content bytes only; caller writes tag + length.
  u32 arcs[16];
  u32 na = 0;
  const char* p = oid;
  while (*p && na < 16) {
    u32 v = 0;
    bool any = false;
    while (*p >= '0' && *p <= '9') {
      v = v * 10 + (u32)(*p - '0');
      ++p;
      any = true;
    }
    if (!any) break;
    arcs[na++] = v;
    if (*p == '.') ++p;
  }
  if (na < 2) {
    out.ok = false;
    return;
  }
  out.put((u8)(arcs[0] * 40 + arcs[1]));
  for (u32 i = 2; i < na; ++i) {
    u32 v = arcs[i];
    u8 tmp[5];
    int n = 0;
    do {
      tmp[n++] = (u8)(v & 0x7F);
      v >>= 7;
    } while (v);
    for (int k = n - 1; k >= 0; --k)
      out.put((u8)(tmp[k] | (k != 0 ? 0x80 : 0)));
  }
}
// Append one RDN attribute value (tag + length + content) to out.
// value_type is CERT_RDN_* (flags live above bit 15 and are masked off).
static void der_rdn_value(der_buf& out, u32 value_type, const u8* blob,
                          u32 blob_len) {
  const u32 t = value_type & 0xFFu;
  if (t == 0 || t == 1) {  // ANY_TYPE / ENCODED_BLOB: already DER
    out.putn(blob, blob_len);
    return;
  }
  u8 tag = 0;
  switch (t) {
    case 2: tag = 0x04; break;   // OCTET_STRING
    case 3: tag = 0x12; break;   // NUMERIC_STRING
    case 4: tag = 0x13; break;   // PRINTABLE_STRING
    case 5: tag = 0x14; break;   // TELETEX_STRING
    case 6: tag = 0x15; break;   // VIDEOTEX_STRING
    case 7: tag = 0x16; break;   // IA5_STRING
    case 8: tag = 0x19; break;   // GRAPHIC_STRING
    case 9: tag = 0x1A; break;   // VISIBLE_STRING
    case 10: tag = 0x1B; break;  // GENERAL_STRING
    case 11: tag = 0x1C; break;  // UNIVERSAL_STRING
    case 13: tag = 0x1E; break;  // UNICODE_STRING -> BMPString
    case 14: tag = 0x0C; break;  // UTF8_STRING
    default: out.ok = false; return;
  }
  out.put(tag);
  if (t == 13) {
    // Blob is UTF-16LE (a trailing NUL pair is not part of the value);
    // BMPString is the same code units big-endian.
    u32 n = blob_len / 2;
    if (n > 0 && blob[blob_len - 1] == 0 && blob[blob_len - 2] == 0) --n;
    der_len(out, n * 2);
    for (u32 i = 0; i < n; ++i) {
      out.put(blob[i * 2 + 1]);
      out.put(blob[i * 2]);
    }
    return;
  }
  der_len(out, blob_len);
  out.putn(blob, blob_len);
}
static bool der_encode_name(const crypt32_name_info* info, der_buf& out) {
  // Encode each RDN into its own buffer, then wrap: Name is a SEQUENCE OF
  // SET OF SEQUENCE { OID, value }.
  der_buf rdns;
  for (u32 r = 0; r < info->count; ++r) {
    der_buf set_body;
    for (u32 a = 0; a < info->rdns[r].count; ++a) {
      const crypt32_rdn_attr& at = info->rdns[r].attrs[a];
      der_buf atv;
      der_buf oid_body;
      der_oid(oid_body, at.oid ? at.oid : "");
      atv.put(0x06);
      der_len(atv, oid_body.len);
      atv.putn(oid_body.data, oid_body.len);
      der_rdn_value(atv, at.value_type, at.value.pb, at.value.cb);
      if (!atv.ok || !oid_body.ok) return false;
      set_body.put(0x30);
      der_len(set_body, atv.len);
      set_body.putn(atv.data, atv.len);
    }
    if (!set_body.ok) return false;
    rdns.put(0x31);
    der_len(rdns, set_body.len);
    rdns.putn(set_body.data, set_body.len);
  }
  if (!rdns.ok) return false;
  out.put(0x30);
  der_len(out, rdns.len);
  out.putn(rdns.data, rdns.len);
  return out.ok;
}

int TRT_GUEST_ABI crypt_CryptEncodeObject(u32 encoding, const char* struct_type,
                                          const void* pv, u8* out,
                                          u32* out_len) {
  (void)encoding;
  if (!out_len || !pv) {
    trt_SetLastError(87);
    return 0;
  }
  const uintptr_t id = (uintptr_t)struct_type;
  der_buf enc;
  bool done = false;
  if (id == 7) {  // X509_NAME
    done = der_encode_name((const crypt32_name_info*)pv, enc);
  } else {
    // Everything else (X509_PUBLIC_KEY_INFO and the rest) belongs to the
    // shipped encoder.
    return trt_CryptEncodeObject(encoding, struct_type, pv, out, out_len);
  }
  if (!done) {
    trt_SetLastError(87);  // unknown struct type / unsupported value type
    return 0;
  }
  if (!out) {
    *out_len = enc.len;
    return 1;
  }
  if (*out_len < enc.len) {
    *out_len = enc.len;
    trt_SetLastError(234);  // ERROR_MORE_DATA
    return 0;
  }
  memcpy(out, enc.data, enc.len);
  *out_len = enc.len;
  return 1;
}

int trt_bridge_register_crypt32(void) {
  static const trt_named_fn k_fns[] = {
      {"CertOpenSystemStoreW", (void*)&crypt_CertOpenSystemStoreW},
      {"CertOpenSystemStoreA", (void*)&crypt_CertOpenSystemStoreA},
      {"CertOpenStore", (void*)&crypt_CertOpenStore},
      {"CryptEncodeObject", (void*)&crypt_CryptEncodeObject},
      {"CertCloseStore", (void*)&crypt_CertCloseStore},
      {"CertAddEncodedCertificateToStore",
       (void*)&crypt_CertAddEncodedCertificateToStore},
      {"CertGetCertificateChain", (void*)&crypt_CertGetCertificateChain},
      {"CertVerifyCertificateChainPolicy",
       (void*)&crypt_CertVerifyCertificateChainPolicy},
      {"CertFreeCertificateContext", (void*)&crypt_CertFreeCertificateContext},
      {"CertDuplicateCertificateContext", (void*)&crypt_CertDuplicateCertificateContext},
      {"CertFindCertificateInStore",
       (void*)&crypt_CertFindCertificateInStore},
      {"CertFreeCertificateChain", (void*)&crypt_CertFreeCertificateChain},
      {"CertEnumCertificatesInStore",
       (void*)&crypt_CertEnumCertificatesInStore},
      {"CertGetCertificateContextProperty",
       (void*)&crypt_CertGetCertificateContextProperty},
      {"CryptBinaryToStringA", (void*)&crypt_CryptBinaryToStringA},
  };
  trt_module_register("crypt32.dll", TRT_ROUTE_BUILTIN, k_fns,
                      (int)(sizeof(k_fns) / sizeof(k_fns[0])));
  return 0;
}

}  // extern "C"
