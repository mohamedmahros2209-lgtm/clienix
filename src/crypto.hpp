#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace clienix::crypto {

inline std::vector<uint8_t> sha256_bytes(const uint8_t* data, size_t len) {
  static constexpr uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
  };
  uint32_t h[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
  };

  uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
  size_t padded_len = ((len + 9 + 63) / 64) * 64;
  std::vector<uint8_t> buf(padded_len, 0);
  if (len > 0 && data) std::memcpy(buf.data(), data, len);
  buf[len] = 0x80;
  for (int i = 0; i < 8; ++i) {
    buf[padded_len - 1 - i] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF);
  }

  auto rotr = [](uint32_t v, uint32_t n) { return (v >> n) | (v << (32 - n)); };
  uint32_t w[64]{};

  for (size_t off = 0; off < padded_len; off += 64) {
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(buf[off + i * 4]) << 24) |
             (static_cast<uint32_t>(buf[off + i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(buf[off + i * 4 + 2]) << 8) |
             static_cast<uint32_t>(buf[off + i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      uint32_t ch = (e & f) ^ ((~e) & g);
      uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
      uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = S0 + maj;

      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }

  std::vector<uint8_t> out(32);
  for (int i = 0; i < 8; ++i) {
    out[i * 4] = static_cast<uint8_t>((h[i] >> 24) & 0xFF);
    out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFF);
    out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFF);
    out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFF);
  }
  return out;
}

inline std::vector<uint8_t> sha256_bytes(const std::string& s) {
  return sha256_bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

inline std::string to_hex(const std::vector<uint8_t>& bytes) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(hex[(b >> 4) & 0x0F]);
    out.push_back(hex[b & 0x0F]);
  }
  return out;
}

inline std::vector<uint8_t> from_hex(const std::string& s) {
  std::vector<uint8_t> out;
  auto val = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    int hi = val(s[i]);
    int lo = val(s[i + 1]);
    if (hi < 0 || lo < 0) break;
    out.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  return out;
}

inline std::string sha256_hex(const std::string& s) {
  return to_hex(sha256_bytes(s));
}

inline std::vector<uint8_t> hmac_sha256(const std::vector<uint8_t>& key,
                                        const std::vector<uint8_t>& msg) {
  std::vector<uint8_t> k = key;
  if (k.size() > 64) {
    k = sha256_bytes(k.data(), k.size());
  }
  k.resize(64, 0);
  std::vector<uint8_t> i_pad(64 + msg.size());
  std::vector<uint8_t> o_pad(64 + 32);
  for (size_t i = 0; i < 64; ++i) {
    i_pad[i] = k[i] ^ 0x36;
    o_pad[i] = k[i] ^ 0x5c;
  }
  if (!msg.empty()) std::memcpy(i_pad.data() + 64, msg.data(), msg.size());
  auto inner = sha256_bytes(i_pad.data(), i_pad.size());
  std::memcpy(o_pad.data() + 64, inner.data(), 32);
  return sha256_bytes(o_pad.data(), o_pad.size());
}

inline std::string hmac_sha256_hex(const std::string& key, const std::string& msg) {
  return to_hex(hmac_sha256(
    std::vector<uint8_t>(key.begin(), key.end()),
    std::vector<uint8_t>(msg.begin(), msg.end())));
}

inline std::vector<uint8_t> pbkdf2_hmac_sha256(const std::string& password,
                                               const std::vector<uint8_t>& salt,
                                               uint32_t iterations,
                                               size_t dk_len = 32) {
  std::vector<uint8_t> pwd_bytes(password.begin(), password.end());
  std::vector<uint8_t> dk;
  dk.reserve(dk_len);
  uint32_t block_idx = 1;
  while (dk.size() < dk_len) {
    std::vector<uint8_t> msg = salt;
    msg.push_back(static_cast<uint8_t>((block_idx >> 24) & 0xFF));
    msg.push_back(static_cast<uint8_t>((block_idx >> 16) & 0xFF));
    msg.push_back(static_cast<uint8_t>((block_idx >> 8) & 0xFF));
    msg.push_back(static_cast<uint8_t>(block_idx & 0xFF));

    auto u = hmac_sha256(pwd_bytes, msg);
    auto t = u;
    for (uint32_t i = 1; i < iterations; ++i) {
      u = hmac_sha256(pwd_bytes, u);
      for (size_t j = 0; j < t.size(); ++j) t[j] ^= u[j];
    }
    size_t take = std::min(t.size(), dk_len - dk.size());
    dk.insert(dk.end(), t.begin(), t.begin() + static_cast<ptrdiff_t>(take));
    ++block_idx;
  }
  return dk;
}

inline bool constant_time_equal(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
  }
  return diff == 0;
}

inline std::string random_hex(size_t byte_count) {
  std::vector<uint8_t> buf(byte_count);
#ifdef _WIN32
  HCRYPTPROV prov = 0;
  if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT | CRYPT_SILENT)) {
    CryptGenRandom(prov, static_cast<DWORD>(byte_count), buf.data());
    CryptReleaseContext(prov, 0);
    return to_hex(buf);
  }
#endif
  std::random_device rd;
  for (size_t i = 0; i < byte_count; ++i) {
    buf[i] = static_cast<uint8_t>(rd() & 0xFF);
  }
  return to_hex(buf);
}

inline std::string hash_password(const std::string& password) {
  std::string salt_hex = random_hex(16);
  auto dk = pbkdf2_hmac_sha256(password, from_hex(salt_hex), 100000, 32);
  return "pbkdf2_sha256$100000$" + salt_hex + "$" + to_hex(dk);
}

inline bool verify_password_hash(const std::string& password,
                                 const std::string& stored_hash,
                                 bool& needs_upgrade) {
  needs_upgrade = false;
  if (stored_hash.empty()) return false;
  const std::string prefix = "pbkdf2_sha256$";
  if (stored_hash.rfind(prefix, 0) == 0) {
    size_t p1 = prefix.size();
    size_t p2 = stored_hash.find('$', p1);
    size_t p3 = (p2 == std::string::npos) ? std::string::npos : stored_hash.find('$', p2 + 1);
    if (p2 == std::string::npos || p3 == std::string::npos) return false;
    try {
      uint32_t iters = static_cast<uint32_t>(std::stoul(stored_hash.substr(p1, p2 - p1)));
      std::string salt_hex = stored_hash.substr(p2 + 1, p3 - (p2 + 1));
      std::string expected = stored_hash.substr(p3 + 1);
      auto dk = pbkdf2_hmac_sha256(password, from_hex(salt_hex), iters, 32);
      return constant_time_equal(to_hex(dk), expected);
    } catch (...) {
      return false;
    }
  }
  needs_upgrade = true;
  return constant_time_equal(sha256_hex(password), stored_hash);
}

inline std::string base64_encode(const std::vector<uint8_t>& data) {
  static constexpr char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  for (size_t i = 0; i < data.size(); i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < data.size()) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < data.size()) v |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(b64[(v >> 18) & 0x3F]);
    out.push_back(b64[(v >> 12) & 0x3F]);
    out.push_back(i + 1 < data.size() ? b64[(v >> 6) & 0x3F] : '=');
    out.push_back(i + 2 < data.size() ? b64[v & 0x3F] : '=');
  }
  return out;
}

inline std::vector<uint8_t> base64_decode(const std::string& input) {
  static const int T[256] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
    -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
  };
  std::vector<uint8_t> out;
  int val = 0, valb = -8;
  for (unsigned char c : input) {
    if (c == '=') break;
    int d = T[c];
    if (d == -1) continue;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

inline std::string xor_encode_hex(const std::string& plain, uint8_t key = 0x5A) {
  std::vector<uint8_t> buf(plain.size());
  for (size_t i = 0; i < plain.size(); ++i) {
    buf[i] = static_cast<uint8_t>(plain[i]) ^ static_cast<uint8_t>(key + ((i * 13) & 0xFF));
  }
  return to_hex(buf);
}

inline std::string xor_decode_hex(const std::string& hex_str, uint8_t key = 0x5A) {
  auto bytes = from_hex(hex_str);
  std::string out(bytes.size(), '\0');
  for (size_t i = 0; i < bytes.size(); ++i) {
    out[i] = static_cast<char>(bytes[i] ^ static_cast<uint8_t>(key + ((i * 13) & 0xFF)));
  }
  return out;
}

inline std::string dpapi_protect(const std::string& plain) {
  if (plain.empty()) return "";
#ifdef _WIN32
  DATA_BLOB in_blob{};
  DATA_BLOB out_blob{};
  in_blob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
  in_blob.cbData = static_cast<DWORD>(plain.size());
  if (CryptProtectData(&in_blob, L"CLIENIX", nullptr, nullptr, nullptr, 0, &out_blob)) {
    std::vector<uint8_t> enc(out_blob.pbData, out_blob.pbData + out_blob.cbData);
    LocalFree(out_blob.pbData);
    return "dpapi:" + base64_encode(enc);
  }
#endif
  std::vector<uint8_t> raw(plain.begin(), plain.end());
  return "b64:" + base64_encode(raw);
}

inline std::string dpapi_unprotect(const std::string& token) {
  if (token.empty()) return "";
  if (token.rfind("dpapi:", 0) == 0) {
    auto enc = base64_decode(token.substr(6));
#ifdef _WIN32
    DATA_BLOB in_blob{};
    DATA_BLOB out_blob{};
    in_blob.pbData = enc.empty() ? nullptr : enc.data();
    in_blob.cbData = static_cast<DWORD>(enc.size());
    if (CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr, 0, &out_blob)) {
      std::string dec(reinterpret_cast<const char*>(out_blob.pbData), out_blob.cbData);
      LocalFree(out_blob.pbData);
      return dec;
    }
#endif
    return "";
  }
  if (token.rfind("b64:", 0) == 0) {
    auto raw = base64_decode(token.substr(4));
    return std::string(raw.begin(), raw.end());
  }
  return "";
}

inline std::string get_machine_hwid() {
  std::string seed = "CLIENIX-HWID-FALLBACK";
#ifdef _WIN32
  HKEY hkey = nullptr;
  char guid[128]{};
  DWORD guid_len = sizeof(guid);
  if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY, &hkey) == ERROR_SUCCESS) {
    if (RegQueryValueExA(hkey, "MachineGuid", nullptr, nullptr, reinterpret_cast<LPBYTE>(guid), &guid_len) == ERROR_SUCCESS) {
      seed = std::string(guid);
    }
    RegCloseKey(hkey);
  }
  DWORD serial = 0;
  GetVolumeInformationA("C:\\", nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
  seed += "|" + std::to_string(serial);
#endif
  std::string h = sha256_hex("CLIENIX_HWID_SALT:" + seed);
  std::string up;
  for (size_t i = 0; i < 16 && i < h.size(); ++i) {
    if (i > 0 && i % 4 == 0) up.push_back('-');
    up.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(h[i]))));
  }
  return "CLX-" + up;
}

} // namespace clienix::crypto
