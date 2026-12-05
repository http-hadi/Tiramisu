// tiramisu/src/host/steam_protocol.h
// Cross-platform pure Steam protocol & parsing helpers (no WinRT/Windows deps
// so Linux offline tests and the UWP host share one exact implementation):
//   * Base64 / Base64URL + JWT sub/exp extraction
//   * Protobuf wire codec (incl. sign-extended int32 for client_sessionid)
//   * CM packet header framing + EMsg 147 ServiceMethodResponse unwrapping
//   * Depot manifest binary container + FileMapping/ChunkData parser
//   * Adler-32 (zero seed), LZMA1 raw decoder, CDN server filtering
//   * Steam Store catalog search & appdetails JSON parser
#ifndef TIRAMISU_HOST_STEAM_PROTOCOL_H
#define TIRAMISU_HOST_STEAM_PROTOCOL_H

#include "../trt/steam_library.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace longan {

// ---- Base64 / Base64URL ----
inline int steam_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

inline std::string steam_b64_encode(const uint8_t* data, size_t len) {
  static const char k_tbl[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t a = data[i];
    const uint32_t b = (i + 1 < len) ? data[i + 1] : 0;
    const uint32_t c = (i + 2 < len) ? data[i + 2] : 0;
    const uint32_t tri = (a << 16) | (b << 8) | c;
    out.push_back(k_tbl[(tri >> 18) & 0x3F]);
    out.push_back(k_tbl[(tri >> 12) & 0x3F]);
    out.push_back((i + 1 < len) ? k_tbl[(tri >> 6) & 0x3F] : '=');
    out.push_back((i + 2 < len) ? k_tbl[tri & 0x3F] : '=');
  }
  return out;
}

inline std::vector<uint8_t> steam_b64_decode(const std::string& in) {
  std::vector<uint8_t> out;
  uint32_t val = 0;
  int valb = -8;
  for (unsigned char c : in) {
    if (c == '=' || std::isspace(c)) continue;
    int d = steam_b64_val(c);
    if (d < 0) continue;
    val = (val << 6) + (uint32_t)d;
    valb += 6;
    if (valb >= 0) {
      out.push_back((uint8_t)((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

// ---- Minimal strict JSON scanner (shared by JWT & Steam Store parsing) ----
namespace detail {

struct json_cursor {
  const std::string& s;
  size_t pos = 0;

  void skip_ws() {
    while (pos < s.size() &&
           (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
      ++pos;
  }

  bool consume(char ch) {
    skip_ws();
    if (pos < s.size() && s[pos] == ch) {
      ++pos;
      return true;
    }
    return false;
  }

  static void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
      out.push_back((char)cp);
    } else if (cp < 0x800) {
      out.push_back((char)(0xC0 | (cp >> 6)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back((char)(0xE0 | (cp >> 12)));
      out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
      out.push_back((char)(0xF0 | (cp >> 18)));
      out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    }
  }

  bool read_string(std::string* out) {
    skip_ws();
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    std::string r;
    while (pos < s.size()) {
      char c = s[pos++];
      if (c == '"') {
        if (out) *out = std::move(r);
        return true;
      }
      if (c == '\\') {
        if (pos >= s.size()) return false;
        char e = s[pos++];
        switch (e) {
          case '"': r.push_back('"'); break;
          case '\\': r.push_back('\\'); break;
          case '/': r.push_back('/'); break;
          case 'b': r.push_back('\b'); break;
          case 'f': r.push_back('\f'); break;
          case 'n': r.push_back('\n'); break;
          case 'r': r.push_back('\r'); break;
          case 't': r.push_back('\t'); break;
          case 'u': {
            if (pos + 4 > s.size()) return false;
            uint32_t cp = 0;
            for (int i = 0; i < 4; ++i) {
              char h = s[pos++];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp |= (uint32_t)(h - '0');
              else if (h >= 'a' && h <= 'f') cp |= (uint32_t)(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp |= (uint32_t)(h - 'A' + 10);
              else return false;
            }
            if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= s.size() &&
                s[pos] == '\\' && s[pos + 1] == 'u') {
              uint32_t lo = 0;
              bool ok = true;
              for (int i = 0; i < 4; ++i) {
                char h = s[pos + 2 + i];
                lo <<= 4;
                if (h >= '0' && h <= '9') lo |= (uint32_t)(h - '0');
                else if (h >= 'a' && h <= 'f') lo |= (uint32_t)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') lo |= (uint32_t)(h - 'A' + 10);
                else { ok = false; break; }
              }
              if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                pos += 6;
                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
              }
            }
            append_utf8(r, cp);
            break;
          }
          default: r.push_back(e); break;
        }
      } else {
        r.push_back(c);
      }
    }
    return false;
  }

  bool read_raw_number(std::string* out) {
    skip_ws();
    size_t start = pos;
    if (pos < s.size() && s[pos] == '-') ++pos;
    bool any_digit = false;
    while (pos < s.size() && std::isdigit((unsigned char)s[pos])) {
      any_digit = true;
      ++pos;
    }
    if (!any_digit) {
      pos = start;
      return false;
    }
    if (pos < s.size() && s[pos] == '.') {
      ++pos;
      while (pos < s.size() && std::isdigit((unsigned char)s[pos])) ++pos;
    }
    if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
      ++pos;
      if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
      while (pos < s.size() && std::isdigit((unsigned char)s[pos])) ++pos;
    }
    if (out) *out = s.substr(start, pos - start);
    return true;
  }

  bool read_bool(bool* out) {
    skip_ws();
    if (s.compare(pos, 4, "true") == 0) {
      pos += 4;
      if (out) *out = true;
      return true;
    }
    if (s.compare(pos, 5, "false") == 0) {
      pos += 5;
      if (out) *out = false;
      return true;
    }
    return false;
  }

  bool read_null() {
    skip_ws();
    if (s.compare(pos, 4, "null") == 0) {
      pos += 4;
      return true;
    }
    return false;
  }

  bool skip_value(int depth = 0) {
    if (depth > 32) return false;
    skip_ws();
    if (pos >= s.size()) return false;
    char c = s[pos];
    if (c == '"') return read_string(nullptr);
    if (c == 't' || c == 'f') return read_bool(nullptr);
    if (c == 'n') return read_null();
    if (c == '{') {
      ++pos;
      if (consume('}')) return true;
      while (true) {
        if (!read_string(nullptr) || !consume(':')) return false;
        if (!skip_value(depth + 1)) return false;
        if (consume('}')) return true;
        if (!consume(',')) return false;
      }
    }
    if (c == '[') {
      ++pos;
      if (consume(']')) return true;
      while (true) {
        if (!skip_value(depth + 1)) return false;
        if (consume(']')) return true;
        if (!consume(',')) return false;
      }
    }
    return read_raw_number(nullptr);
  }
};

inline std::string decode_jwt_payload(const std::string& jwt) {
  const size_t p1 = jwt.find('.');
  if (p1 == std::string::npos) return {};
  const size_t p2 = jwt.find('.', p1 + 1);
  if (p2 == std::string::npos) return {};
  auto raw = steam_b64_decode(jwt.substr(p1 + 1, p2 - p1 - 1));
  return std::string(raw.begin(), raw.end());
}

}  // namespace detail

inline uint64_t steam_extract_steamid_from_jwt(const std::string& jwt) {
  const std::string payload = detail::decode_jwt_payload(jwt);
  if (payload.empty()) return 0;
  detail::json_cursor jc{payload, 0};
  if (!jc.consume('{') || jc.consume('}')) return 0;
  while (true) {
    std::string k;
    if (!jc.read_string(&k) || !jc.consume(':')) return 0;
    if (k == "sub") {
      std::string sub;
      if (jc.read_string(&sub)) return strtoull(sub.c_str(), nullptr, 10);
      return 0;
    }
    if (!jc.skip_value()) return 0;
    if (jc.consume('}')) break;
    if (!jc.consume(',')) return 0;
  }
  return 0;
}

inline int64_t steam_extract_jwt_exp(const std::string& jwt) {
  const std::string payload = detail::decode_jwt_payload(jwt);
  if (payload.empty()) return 0;
  detail::json_cursor jc{payload, 0};
  if (!jc.consume('{') || jc.consume('}')) return 0;
  while (true) {
    std::string k;
    if (!jc.read_string(&k) || !jc.consume(':')) return 0;
    if (k == "exp") {
      std::string num;
      if (jc.read_raw_number(&num)) return strtoll(num.c_str(), nullptr, 10);
      return 0;
    }
    if (!jc.skip_value()) return 0;
    if (jc.consume('}')) break;
    if (!jc.consume(',')) return 0;
  }
  return 0;
}

inline bool steam_is_jwt_expired(const std::string& jwt, int64_t now_unix,
                                 int64_t leeway_sec = 60) {
  const int64_t exp = steam_extract_jwt_exp(jwt);
  return exp > 0 && now_unix + leeway_sec >= exp;
}

// ---- Protobuf Wire Codec ----
struct pb_writer {
  std::vector<uint8_t> buf;
  void write_varint(uint64_t v) {
    while (v >= 0x80) {
      buf.push_back((uint8_t)((v & 0x7F) | 0x80));
      v >>= 7;
    }
    buf.push_back((uint8_t)v);
  }
  void write_tag(uint32_t field, uint32_t wt) {
    write_varint(((uint64_t)field << 3) | wt);
  }
  void write_uint32(uint32_t field, uint32_t v) {
    write_tag(field, 0);
    write_varint(v);
  }
  void write_int32(uint32_t field, int32_t v) {
    write_tag(field, 0);
    // Protobuf encodes negative int32 as a 10-byte sign-extended 64-bit varint.
    write_varint(static_cast<uint64_t>(static_cast<int64_t>(v)));
  }
  void write_uint64(uint32_t field, uint64_t v) {
    write_tag(field, 0);
    write_varint(v);
  }
  void write_fixed64(uint32_t field, uint64_t v) {
    write_tag(field, 1);
    for (int i = 0; i < 8; ++i) buf.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
  }
  void write_fixed32(uint32_t field, uint32_t v) {
    write_tag(field, 5);
    for (int i = 0; i < 4; ++i) buf.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
  }
  void write_bytes(uint32_t field, const void* data, size_t len) {
    write_tag(field, 2);
    write_varint(len);
    const uint8_t* p = (const uint8_t*)data;
    buf.insert(buf.end(), p, p + len);
  }
  void write_string(uint32_t field, const std::string& s) {
    write_bytes(field, s.data(), s.size());
  }
};

struct pb_reader {
  const uint8_t* p;
  size_t len;
  size_t pos = 0;
  bool read_varint(uint64_t* out) {
    uint64_t v = 0;
    int shift = 0;
    while (pos < len) {
      uint8_t b = p[pos++];
      if (shift < 64) v |= (uint64_t)(b & 0x7F) << shift;
      if ((b & 0x80) == 0) {
        *out = v;
        return true;
      }
      shift += 7;
      if (shift >= 70) return false;
    }
    return false;
  }
  bool next(uint32_t* field, uint32_t* wt) {
    if (pos >= len) return false;
    uint64_t tag = 0;
    if (!read_varint(&tag)) return false;
    *field = (uint32_t)(tag >> 3);
    *wt = (uint32_t)(tag & 7);
    return true;
  }
  bool read_fixed64(uint64_t* out) {
    if (pos + 8 > len) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (uint64_t)p[pos + i] << (i * 8);
    pos += 8;
    *out = v;
    return true;
  }
  bool read_fixed32(uint32_t* out) {
    if (pos + 4 > len) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= (uint32_t)p[pos + i] << (i * 8);
    pos += 4;
    *out = v;
    return true;
  }
  bool read_bytes(const uint8_t** out_p, size_t* out_len) {
    uint64_t l = 0;
    if (!read_varint(&l) || l > len - pos) return false;
    *out_p = p + pos;
    *out_len = (size_t)l;
    pos += (size_t)l;
    return true;
  }
  bool skip(uint32_t wt) {
    uint64_t dummy = 0;
    const uint8_t* dp = nullptr;
    size_t dl = 0;
    if (wt == 0) return read_varint(&dummy);
    if (wt == 1) return read_fixed64(&dummy);
    if (wt == 2) return read_bytes(&dp, &dl);
    if (wt == 5) {
      uint32_t d32 = 0;
      return read_fixed32(&d32);
    }
    return false;
  }
};

// CMsgClientPICSAccessTokenResponse exposes app tokens in field 3. Fields
// 1 and 2 are reserved for package results, which are a different namespace.
inline uint64_t parse_pics_app_access_token(const std::vector<uint8_t>& body,
                                           uint32_t requested_app) {
  pb_reader response{body.data(), body.size()};
  uint64_t result = 0;
  while (response.pos < response.len) {
    uint32_t field, wire;
    if (!response.next(&field, &wire)) return 0;
    if (field != 3 || wire != 2) {
      if (!response.skip(wire)) return 0;
      continue;
    }
    const uint8_t* data;
    size_t size;
    if (!response.read_bytes(&data, &size)) return 0;
    pb_reader app{data, size};
    uint64_t id = 0, token = 0;
    while (app.pos < app.len) {
      if (!app.next(&field, &wire)) return 0;
      if (wire == 0 && (field == 1 || field == 2)) {
        if (!app.read_varint(field == 1 ? &id : &token)) return 0;
      } else if (!app.skip(wire)) {
        return 0;
      }
    }
    if (id == requested_app) result = token;
  }
  return result;
}

struct pics_app_info_reply {
  std::string buffer;
  bool missing_token = false;
  bool response_pending = false;
};

inline bool parse_pics_app_info(const std::vector<uint8_t>& body,
                               uint32_t requested_app, pics_app_info_reply* out) {
  *out = {};
  pb_reader response{body.data(), body.size()};
  while (response.pos < response.len) {
    uint32_t field, wire;
    if (!response.next(&field, &wire)) return false;
    if (field == 6 && wire == 0) {
      uint64_t pending;
      if (!response.read_varint(&pending)) return false;
      out->response_pending = pending != 0;
      continue;
    }
    if (field != 1 || wire != 2) {
      if (!response.skip(wire)) return false;
      continue;
    }
    const uint8_t* data;
    size_t size;
    if (!response.read_bytes(&data, &size)) return false;
    pb_reader app{data, size};
    uint64_t id = 0, missing_token = 0;
    const uint8_t* buffer = nullptr;
    size_t buffer_size = 0;
    while (app.pos < app.len) {
      if (!app.next(&field, &wire)) return false;
      if (wire == 0 && (field == 1 || field == 3)) {
        if (!app.read_varint(field == 1 ? &id : &missing_token)) return false;
      } else if (field == 5 && wire == 2) {
        if (!app.read_bytes(&buffer, &buffer_size)) return false;
      } else if (!app.skip(wire)) {
        return false;
      }
    }
    if (id == requested_app) {
      out->missing_token = missing_token != 0;
      if (buffer_size) out->buffer.assign(reinterpret_cast<const char*>(buffer), buffer_size);
    }
  }
  return true;
}

// ---- CM Packet Framing & Service Response Unwrapping ----
struct cm_packet_view {
  uint32_t emsg = 0;
  bool is_proto = false;
  uint64_t steamid = 0;
  int32_t session_id = 0;
  bool has_session_id = false;
  uint64_t jobid_source = 0;
  uint64_t jobid_target = 0;
  std::string target_job_name;
  int32_t eresult = 2;
  bool has_eresult = false;
  const uint8_t* body = nullptr;
  size_t body_len = 0;
};

inline std::vector<uint8_t> cm_build_proto_packet(
    uint32_t emsg, uint64_t steamid, int32_t session_id, uint64_t job_id,
    const std::string& target_job_name, const pb_writer& extra_header,
    const pb_writer& body) {
  pb_writer hdr;
  if (steamid != 0) hdr.write_fixed64(1, steamid);
  if (session_id != 0) hdr.write_int32(2, session_id);
  if (job_id != 0) hdr.write_fixed64(10, job_id);
  if (!target_job_name.empty()) hdr.write_string(12, target_job_name);
  hdr.buf.insert(hdr.buf.end(), extra_header.buf.begin(), extra_header.buf.end());

  std::vector<uint8_t> pkt;
  uint32_t raw_emsg = emsg | 0x80000000u;
  uint32_t hlen = (uint32_t)hdr.buf.size();
  pkt.resize(8 + hlen + body.buf.size());
  std::memcpy(pkt.data(), &raw_emsg, 4);
  std::memcpy(pkt.data() + 4, &hlen, 4);
  if (hlen > 0) std::memcpy(pkt.data() + 8, hdr.buf.data(), hlen);
  if (!body.buf.empty())
    std::memcpy(pkt.data() + 8 + hlen, body.buf.data(), body.buf.size());
  return pkt;
}

inline bool cm_parse_packet_header(const uint8_t* pkt, size_t pkt_len,
                                   cm_packet_view* out) {
  if (!pkt || pkt_len < 4 || !out) return false;
  *out = {};
  uint32_t raw_emsg = 0;
  std::memcpy(&raw_emsg, pkt, 4);
  out->is_proto = (raw_emsg & 0x80000000u) != 0;
  out->emsg = raw_emsg & 0x7FFFFFFFu;
  if (!out->is_proto) {
    out->body = pkt + 4;
    out->body_len = pkt_len - 4;
    return true;
  }
  if (pkt_len < 8) return false;
  uint32_t hlen = 0;
  std::memcpy(&hlen, pkt + 4, 4);
  if ((size_t)hlen > pkt_len - 8) return false;
  pb_reader hr{pkt + 8, hlen};
  uint32_t f = 0, wt = 0;
  while (hr.next(&f, &wt)) {
    if (f == 1 && wt == 1) {
      hr.read_fixed64(&out->steamid);
    } else if (f == 2 && wt == 0) {
      uint64_t s = 0;
      if (hr.read_varint(&s)) {
        out->session_id = static_cast<int32_t>(static_cast<uint32_t>(s));
        out->has_session_id = true;
      }
    } else if (f == 10 && wt == 1) {
      hr.read_fixed64(&out->jobid_source);
    } else if (f == 11 && wt == 1) {
      hr.read_fixed64(&out->jobid_target);
    } else if (f == 12 && wt == 2) {
      const uint8_t* np = nullptr;
      size_t nl = 0;
      if (hr.read_bytes(&np, &nl)) out->target_job_name.assign((const char*)np, nl);
    } else if (f == 13 && wt == 0) {
      uint64_t e = 0;
      if (hr.read_varint(&e)) {
        out->eresult = static_cast<int32_t>(static_cast<uint32_t>(e));
        out->has_eresult = true;
      }
    } else {
      if (!hr.skip(wt)) break;
    }
  }
  out->body = pkt + 8 + hlen;
  out->body_len = pkt_len - 8 - hlen;
  return true;
}

// EMsg 147 (ServiceMethodResponse) carries the raw protobuf response directly
// in the packet body and puts target_job_name / eresult in CMsgProtoBufHeader.
// Only legacy EMsg 5496 wraps the payload inside CMsgClientServiceMethodLegacyResponse.
inline bool cm_unwrap_service_response(const uint8_t* pkt_body, size_t pkt_len,
                                       bool legacy_wrapper, int32_t header_eresult,
                                       bool has_header_eresult,
                                       std::vector<uint8_t>* response,
                                       std::string* err) {
  if (has_header_eresult && header_eresult != 1) {
    if (err) {
      *err = "service error (eresult=" + std::to_string(header_eresult) + ")";
    }
    return false;
  }
  if (!legacy_wrapper) {
    if (!pkt_body || pkt_len == 0) {
      if (err) {
        *err = "service response missing (eresult=" +
               std::to_string(has_header_eresult ? header_eresult : 2) + ")";
      }
      return false;
    }
    response->assign(pkt_body, pkt_body + pkt_len);
    return true;
  }
  pb_reader r{pkt_body, pkt_len};
  uint32_t f = 0, wt = 0;
  bool got = false;
  while (r.next(&f, &wt)) {
    if (f == 2 && wt == 2) {
      const uint8_t* p = nullptr;
      size_t n = 0;
      if (r.read_bytes(&p, &n)) {
        response->assign(p, p + n);
        got = true;
      }
    } else {
      if (!r.skip(wt)) break;
    }
  }
  if (!got) {
    if (err) {
      *err = "legacy service response missing (eresult=" +
             std::to_string(has_header_eresult ? header_eresult : 2) + ")";
    }
    return false;
  }
  return true;
}

// ---- Compression & Integrity Helpers ----
inline uint32_t adler32_steam(const uint8_t* data, size_t len) {
  constexpr uint32_t kBase = 65521;
  constexpr size_t kNmax = 5552;
  uint32_t a = 0, b = 0;
  while (len > 0) {
    const size_t n = len < kNmax ? len : kNmax;
    len -= n;
    for (size_t i = 0; i < n; ++i) {
      a += data[i];
      b += a;
    }
    data += n;
    a %= kBase;
    b %= kBase;
  }
  return (b << 16) | a;
}

inline bool lzma1_decode_raw(const uint8_t props[5], const uint8_t* src,
                             size_t src_len, uint32_t out_size,
                             std::vector<uint8_t>* out) {
  uint8_t p0 = props[0];
  if (p0 >= 9 * 5 * 5) return false;
  int lc = p0 % 9;
  p0 /= 9;
  int lp = p0 % 5;
  int pb = p0 / 5;
  uint32_t dict_size = (uint32_t)props[1] | ((uint32_t)props[2] << 8) |
                       ((uint32_t)props[3] << 16) | ((uint32_t)props[4] << 24);
  if (dict_size < 4096) dict_size = 4096;
  if (src_len < 5) return false;

  struct rc_t {
    const uint8_t* buf;
    size_t len;
    size_t pos;
    uint32_t range;
    uint32_t code;
    void norm() {
      if (range < (1u << 24)) {
        range <<= 8;
        code = (code << 8) | (pos < len ? buf[pos++] : 0);
      }
    }
    int bit(uint16_t* prob) {
      norm();
      uint32_t bound = (range >> 11) * (*prob);
      if (code < bound) {
        range = bound;
        *prob += (uint16_t)((2048 - *prob) >> 5);
        return 0;
      } else {
        range -= bound;
        code -= bound;
        *prob -= (uint16_t)(*prob >> 5);
        return 1;
      }
    }
    uint32_t direct(int n) {
      uint32_t res = 0;
      for (int i = n; i > 0; --i) {
        norm();
        range >>= 1;
        uint32_t t = (uint32_t)(code - range) >> 31;
        code -= range & (t - 1);
        res = (res << 1) | (1 - t);
      }
      return res;
    }
    uint32_t bittree(uint16_t* probs, int n) {
      uint32_t m = 1;
      for (int i = 0; i < n; ++i) m = (m << 1) | bit(&probs[m]);
      return m - (1u << n);
    }
    uint32_t rev_bittree(uint16_t* probs, int n) {
      uint32_t m = 1, sym = 0;
      for (int i = 0; i < n; ++i) {
        int b = bit(&probs[m]);
        m = (m << 1) | b;
        sym |= (uint32_t)b << i;
      }
      return sym;
    }
  } rc{src, src_len, 5, 0xFFFFFFFFu, 0};
  for (int i = 0; i < 5; ++i) rc.code = (rc.code << 8) | src[i];

  struct len_dec {
    uint16_t choice = 1024;
    uint16_t choice2 = 1024;
    uint16_t low[16][8];
    uint16_t mid[16][8];
    uint16_t high[256];
    len_dec() {
      std::fill(&low[0][0], &low[0][0] + 16 * 8, 1024);
      std::fill(&mid[0][0], &mid[0][0] + 16 * 8, 1024);
      std::fill(high, high + 256, 1024);
    }
    uint32_t dec(rc_t& r, int pos_state) {
      if (r.bit(&choice) == 0) return r.bittree(low[pos_state], 3);
      if (r.bit(&choice2) == 0) return 8 + r.bittree(mid[pos_state], 3);
      return 16 + r.bittree(high, 8);
    }
  };

  std::vector<uint16_t> lit_probs((1u << (lc + lp)) * 0x300, 1024);
  uint16_t is_match[192], is_rep[12], is_rep_g0[12], is_rep_g1[12], is_rep_g2[12],
      is_rep0_long[192];
  std::fill(is_match, is_match + 192, 1024);
  std::fill(is_rep, is_rep + 12, 1024);
  std::fill(is_rep_g0, is_rep_g0 + 12, 1024);
  std::fill(is_rep_g1, is_rep_g1 + 12, 1024);
  std::fill(is_rep_g2, is_rep_g2 + 12, 1024);
  std::fill(is_rep0_long, is_rep0_long + 192, 1024);
  uint16_t pos_slot[4][64], pos_decoders[115], align_probs[16];
  std::fill(&pos_slot[0][0], &pos_slot[0][0] + 4 * 64, 1024);
  std::fill(pos_decoders, pos_decoders + 115, 1024);
  std::fill(align_probs, align_probs + 16, 1024);
  len_dec match_len, rep_len;

  out->clear();
  out->reserve(out_size);
  uint32_t rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
  int state = 0;
  const uint32_t pb_mask = (1u << pb) - 1;
  const uint32_t lp_mask = (1u << lp) - 1;

  while (out->size() < out_size) {
    int pos_state = (int)(out->size() & pb_mask);
    if (rc.bit(&is_match[(state << 4) + pos_state]) == 0) {
      uint8_t prev = out->empty() ? 0 : out->back();
      uint32_t lidx = ((out->size() & lp_mask) << lc) + (prev >> (8 - lc));
      uint16_t* probs = &lit_probs[lidx * 0x300];
      uint32_t sym = 1;
      if (state >= 7) {
        uint8_t match_b =
            (out->size() >= rep0 + 1) ? (*out)[out->size() - rep0 - 1] : 0;
        do {
          int mb = (match_b >> 7) & 1;
          match_b <<= 1;
          int b = rc.bit(&probs[((1 + mb) << 8) + sym]);
          sym = (sym << 1) | b;
          if (mb != b) break;
        } while (sym < 0x100);
      }
      while (sym < 0x100) sym = (sym << 1) | rc.bit(&probs[sym]);
      out->push_back((uint8_t)sym);
      state = (state < 4) ? 0 : (state < 10 ? state - 3 : state - 6);
    } else {
      uint32_t len = 0;
      if (rc.bit(&is_rep[state]) == 1) {
        if (rc.bit(&is_rep_g0[state]) == 0) {
          if (rc.bit(&is_rep0_long[(state << 4) + pos_state]) == 0) {
            state = state < 7 ? 9 : 11;
            if (out->size() < rep0 + 1) return false;
            out->push_back((*out)[out->size() - rep0 - 1]);
            continue;
          }
        } else {
          uint32_t dist = 0;
          if (rc.bit(&is_rep_g1[state]) == 0) {
            dist = rep1;
          } else {
            if (rc.bit(&is_rep_g2[state]) == 0) {
              dist = rep2;
            } else {
              dist = rep3;
              rep3 = rep2;
            }
            rep2 = rep1;
          }
          rep1 = rep0;
          rep0 = dist;
        }
        len = rep_len.dec(rc, pos_state) + 2;
        state = state < 7 ? 8 : 11;
      } else {
        rep3 = rep2;
        rep2 = rep1;
        rep1 = rep0;
        len = match_len.dec(rc, pos_state) + 2;
        state = state < 7 ? 7 : 10;
        int len_st = len < 6 ? (int)(len - 2) : 3;
        uint32_t slot = rc.bittree(pos_slot[len_st], 6);
        if (slot < 4) {
          rep0 = slot;
        } else {
          int num_direct = (int)((slot >> 1) - 1);
          rep0 = (2u | (slot & 1u)) << num_direct;
          if (slot < 14) {
            rep0 += rc.rev_bittree(pos_decoders + rep0 - slot, num_direct);
          } else {
            rep0 += rc.direct(num_direct - 4) << 4;
            rep0 += rc.rev_bittree(align_probs, 4);
            if (rep0 == 0xFFFFFFFFu) break;
          }
        }
      }
      if (out->size() < rep0 + 1) return false;
      for (uint32_t i = 0; i < len && out->size() < out_size; ++i) {
        out->push_back((*out)[out->size() - rep0 - 1]);
      }
    }
  }
  return out->size() == out_size;
}

// ---- Depot Manifest Structures & Parser ----
struct depot_chunk_t {
  uint8_t sha[20];
  uint32_t crc = 0;
  uint64_t offset = 0;
  uint32_t cb_orig = 0;
  uint32_t cb_comp = 0;
};

struct depot_file_t {
  std::string filename;
  uint64_t size = 0;
  uint32_t flags = 0;
  std::vector<depot_chunk_t> chunks;
};

inline constexpr uint32_t kDepotDirectory = 0x40;
inline constexpr uint32_t kDepotSymlink = 0x200;

inline bool depot_file_has_complete_chunks(depot_file_t* file) {
  std::sort(file->chunks.begin(), file->chunks.end(),
            [](const auto& a, const auto& b) { return a.offset < b.offset; });
  uint64_t size = 0;
  for (const auto& chunk : file->chunks) {
    if (chunk.offset != size || chunk.cb_orig == 0 ||
        chunk.cb_orig > file->size - size)
      return false;
    size += chunk.cb_orig;
  }
  return size == file->size &&
         size <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
}

using steam_decrypt_fn = std::function<bool(
    const uint8_t* cipher, size_t len, const uint8_t key[32], std::vector<uint8_t>* plain)>;
using steam_unzip_fn = std::function<bool(
    const uint8_t* raw, size_t len, std::vector<uint8_t>* out, std::string* err)>;

inline bool parse_manifest_blob_core(const std::vector<uint8_t>& blob,
                                     const uint8_t depot_key[32],
                                     const steam_decrypt_fn& decrypt_fn,
                                     const steam_unzip_fn& unzip_fn,
                                     std::vector<depot_file_t>* files,
                                     std::string* err) {
  std::vector<uint8_t> inner;
  if (blob.size() >= 2 && blob[0] == 'P' && blob[1] == 'K') {
    if (!unzip_fn || !unzip_fn(blob.data(), blob.size(), &inner, err)) {
      if (err && err->empty()) *err = "manifest zip extract failed";
      return false;
    }
  } else {
    inner = blob;
  }

  const uint8_t* payload = nullptr;
  size_t payload_len = 0;
  bool filenames_encrypted = false;
  size_t off = 0;
  while (off + 8 <= inner.size()) {
    uint32_t magic = 0, blen = 0;
    std::memcpy(&magic, inner.data() + off, 4);
    std::memcpy(&blen, inner.data() + off + 4, 4);
    off += 8;
    if (magic == 0x32C415ABu) break;
    if (blen > inner.size() - off) break;
    if (magic == 0x71F617D0u) {
      payload = inner.data() + off;
      payload_len = blen;
    } else if (magic == 0x1F4812BEu) {
      pb_reader mr{inner.data() + off, blen};
      uint32_t f = 0, wt = 0;
      while (mr.next(&f, &wt)) {
        if (f == 4 && wt == 0) {
          uint64_t v = 0;
          mr.read_varint(&v);
          filenames_encrypted = (v != 0);
        } else {
          if (!mr.skip(wt)) break;
        }
      }
    }
    off += blen;
  }
  if (!payload || payload_len == 0) {
    if (err) *err = "manifest missing protobuf payload";
    return false;
  }

  pb_reader pr{payload, payload_len};
  uint32_t f = 0, wt = 0;
  while (pr.next(&f, &wt)) {
    if (f == 1 && wt == 2) {
      const uint8_t* fp = nullptr;
      size_t fl = 0;
      if (!pr.read_bytes(&fp, &fl)) break;
      pb_reader fr{fp, fl};
      depot_file_t df;
      uint32_t ff = 0, fwt = 0;
      while (fr.next(&ff, &fwt)) {
        if (ff == 1 && fwt == 2) {
          const uint8_t* sp = nullptr;
          size_t sl = 0;
          if (fr.read_bytes(&sp, &sl)) df.filename.assign((const char*)sp, sl);
        } else if (ff == 2 && fwt == 0) {
          fr.read_varint(&df.size);
        } else if (ff == 3 && fwt == 0) {
          uint64_t v = 0;
          if (fr.read_varint(&v)) df.flags = (uint32_t)v;
        } else if (ff == 6 && fwt == 2) {
          const uint8_t* cp = nullptr;
          size_t cl = 0;
          if (!fr.read_bytes(&cp, &cl)) break;
          pb_reader cr{cp, cl};
          depot_chunk_t ck{};
          uint32_t cf = 0, cwt = 0;
          while (cr.next(&cf, &cwt)) {
            if (cf == 1 && cwt == 2) {
              const uint8_t* shp = nullptr;
              size_t shl = 0;
              if (cr.read_bytes(&shp, &shl) && shl == 20)
                std::memcpy(ck.sha, shp, 20);
            } else if (cf == 2 && cwt == 5) {
              cr.read_fixed32(&ck.crc);
            } else if (cf == 3 && cwt == 0) {
              cr.read_varint(&ck.offset);
            } else if (cf == 4 && cwt == 0) {
              uint64_t v = 0;
              if (cr.read_varint(&v)) ck.cb_orig = (uint32_t)v;
            } else if (cf == 5 && cwt == 0) {
              uint64_t v = 0;
              if (cr.read_varint(&v)) ck.cb_comp = (uint32_t)v;
            } else {
              if (!cr.skip(cwt)) break;
            }
          }
          df.chunks.push_back(ck);
        } else {
          if (!fr.skip(fwt)) break;
        }
      }
      if (filenames_encrypted && !df.filename.empty()) {
        auto enc = steam_b64_decode(df.filename);
        std::vector<uint8_t> dec;
        if (!decrypt_fn || !decrypt_fn(enc.data(), enc.size(), depot_key, &dec)) {
          if (err) *err = "could not decrypt manifest path";
          return false;
        }
        while (!dec.empty() && dec.back() == 0) dec.pop_back();
        df.filename.assign(dec.begin(), dec.end());
      }
      if (!trt_steam_normalize_content_path(df.filename, &df.filename)) {
        if (err) *err = "invalid relative depot path";
        return false;
      }
      const auto key = trt_steam_depot_path_key(df.filename);
      if (key == ".tiramisu" || key.compare(0, 10, ".tiramisu\\") == 0) {
        if (err) *err = "depot tries to write Tiramisu's install metadata";
        return false;
      }
      files->push_back(std::move(df));
    } else {
      if (!pr.skip(wt)) break;
    }
  }
  return !files->empty();
}

// ---- CDN Server Filtering ----
struct steam_cdn_server {
  std::string type;
  std::string host;
  std::string vhost;
  std::string https_support;
  int weighted_load = 0;
  std::vector<uint32_t> allowed_app_ids;
};

inline void select_cdn_servers(const std::vector<steam_cdn_server>& candidates,
                               uint32_t app_id, size_t max_hosts,
                               std::vector<std::string>* out_hosts,
                               std::vector<std::string>* out_vhosts) {
  out_hosts->clear();
  out_vhosts->clear();
  struct ranked_cdn {
    int rank;
    int load;
    size_t idx;
  };
  std::vector<ranked_cdn> picked;
  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto& s = candidates[i];
    if (s.host.empty() || s.https_support == "unavailable") continue;
    if (!s.allowed_app_ids.empty() &&
        std::find(s.allowed_app_ids.begin(), s.allowed_app_ids.end(), app_id) ==
            s.allowed_app_ids.end()) {
      continue;
    }
    int rank = 2;
    if (s.type == "SteamCache") rank = 0;
    else if (s.type == "CDN") rank = 1;
    else if (s.type == "OpenCache") rank = 3;
    picked.push_back({rank, s.weighted_load, i});
  }
  std::stable_sort(picked.begin(), picked.end(),
                   [](const ranked_cdn& a, const ranked_cdn& b) {
                     if (a.rank != b.rank) return a.rank < b.rank;
                     return a.load < b.load;
                   });
  for (const auto& p : picked) {
    if (out_hosts->size() >= max_hosts) break;
    const auto& s = candidates[p.idx];
    out_hosts->push_back(s.host);
    out_vhosts->push_back(s.vhost.empty() ? s.host : s.vhost);
  }
}

// ---- Steam Store Catalog Search JSON Parser ----
struct steam_store_entry {
  uint32_t app_id = 0;
  std::string title;
  std::string price_str;
  std::string tiny_image;
  bool windows = true;
  std::string controller_support;
  bool owned = false;
  bool installed = false;
  bool downloading = false;
  bool queued = false;
  float download_pct = 0.0f;
  std::string status_text;
  bool discounted = false;
  int discount_percent = 0;
  std::string original_price_str;
  std::string short_description;
  std::string genres;
};

inline std::string clean_steam_store_text(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '&') {
      if (raw.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 4; continue; }
      if (raw.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 5; continue; }
      if (raw.compare(i, 6, "&apos;") == 0 || raw.compare(i, 5, "&#39;") == 0) {
        out.push_back('\'');
        i += (raw[i + 1] == '#') ? 4 : 5;
        continue;
      }
      if (raw.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 3; continue; }
      if (raw.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 3; continue; }
      if (raw.compare(i, 6, "&nbsp;") == 0) { out.push_back(' '); i += 5; continue; }
    }
    if (raw[i] == '<') {
      const size_t close = raw.find('>', i);
      if (close != std::string::npos && close - i <= 16) {
        if (!out.empty() && out.back() != ' ') out.push_back(' ');
        i = close;
        continue;
      }
    }
    out.push_back(raw[i]);
  }
  return out;
}

inline std::string format_steam_price(int final_cents, const std::string& currency) {
  if (final_cents <= 0) return "Free";
  char buf[48];
  const int whole = final_cents / 100;
  const int frac = final_cents % 100;
  if (currency == "USD") snprintf(buf, sizeof(buf), "$%d.%02d", whole, frac);
  else if (currency == "EUR") snprintf(buf, sizeof(buf), "EUR %d.%02d", whole, frac);
  else if (currency == "GBP") snprintf(buf, sizeof(buf), "GBP %d.%02d", whole, frac);
  else if (!currency.empty())
    snprintf(buf, sizeof(buf), "%d.%02d %s", whole, frac, currency.c_str());
  else snprintf(buf, sizeof(buf), "$%d.%02d", whole, frac);
  return buf;
}

inline bool parse_store_search_json(const std::string& json_text,
                                    std::vector<steam_store_entry>* out,
                                    std::string* err = nullptr) {
  if (!out) return false;
  out->clear();
  detail::json_cursor jc{json_text, 0};
  if (!jc.consume('{')) {
    if (err) *err = "invalid Steam store search JSON";
    return false;
  }
  if (jc.consume('}')) return true;

  bool found_items = false;
  while (true) {
    std::string key;
    if (!jc.read_string(&key) || !jc.consume(':')) {
      if (err) *err = "malformed Steam store search JSON";
      return false;
    }
    if (key == "items") {
      found_items = true;
      if (!jc.consume('[')) {
        if (!jc.skip_value()) return false;
      } else if (!jc.consume(']')) {
        while (true) {
          if (!jc.consume('{')) {
            if (!jc.skip_value()) return false;
          } else if (!jc.consume('}')) {
            steam_store_entry entry;
            std::string item_type;
            std::string currency;
            int final_cents = -1;
            bool has_price = false;
            while (true) {
              std::string ik;
              if (!jc.read_string(&ik) || !jc.consume(':')) return false;
              if (ik == "id") {
                std::string num;
                if (!jc.read_raw_number(&num)) return false;
                entry.app_id = (uint32_t)strtoul(num.c_str(), nullptr, 10);
              } else if (ik == "name") {
                if (!jc.read_string(&entry.title)) return false;
              } else if (ik == "type") {
                if (!jc.read_string(&item_type)) return false;
              } else if (ik == "tiny_image") {
                jc.skip_ws();
                if (jc.pos < json_text.size() && json_text[jc.pos] == '"') {
                  if (!jc.read_string(&entry.tiny_image)) return false;
                } else if (!jc.skip_value()) return false;
              } else if (ik == "controller_support") {
                jc.skip_ws();
                if (jc.pos < json_text.size() && json_text[jc.pos] == '"') {
                  if (!jc.read_string(&entry.controller_support)) return false;
                } else if (!jc.skip_value()) return false;
              } else if (ik == "platforms") {
                if (jc.consume('{')) {
                  if (!jc.consume('}')) {
                    while (true) {
                      std::string pk;
                      if (!jc.read_string(&pk) || !jc.consume(':')) return false;
                      if (pk == "windows") {
                        bool w = true;
                        if (!jc.read_bool(&w)) { if (!jc.skip_value()) return false; }
                        else entry.windows = w;
                      } else if (!jc.skip_value()) return false;
                      if (jc.consume('}')) break;
                      if (!jc.consume(',')) return false;
                    }
                  }
                } else if (!jc.skip_value()) return false;
              } else if (ik == "price") {
                if (jc.consume('{')) {
                  has_price = true;
                  if (!jc.consume('}')) {
                    while (true) {
                      std::string pk;
                      if (!jc.read_string(&pk) || !jc.consume(':')) return false;
                      if (pk == "currency") {
                        if (!jc.read_string(&currency)) return false;
                      } else if (pk == "final") {
                        std::string num;
                        if (!jc.read_raw_number(&num)) return false;
                        final_cents = atoi(num.c_str());
                      } else if (!jc.skip_value()) return false;
                      if (jc.consume('}')) break;
                      if (!jc.consume(',')) return false;
                    }
                  }
                } else if (!jc.skip_value()) return false;
              } else {
                if (!jc.skip_value()) return false;
              }
              if (jc.consume('}')) break;
              if (!jc.consume(',')) return false;
            }
            if (entry.app_id != 0 && !entry.title.empty() &&
                (item_type.empty() || item_type == "app")) {
              entry.price_str = has_price
                                    ? format_steam_price(final_cents, currency)
                                    : "Steam Store";
              out->push_back(std::move(entry));
            }
          }
          if (jc.consume(']')) break;
          if (!jc.consume(',')) return false;
        }
      }
    } else {
      if (!jc.skip_value()) {
        if (err) *err = "malformed Steam store search JSON";
        return false;
      }
    }
    if (jc.consume('}')) break;
    if (!jc.consume(',')) {
      if (err) *err = "malformed Steam store search JSON";
      return false;
    }
  }
  return found_items;
}

inline bool parse_store_appdetails_json(const std::string& json_text,
                                        uint32_t app_id,
                                        steam_store_entry* out) {
  if (!out || app_id == 0) return false;
  *out = {};
  const std::string id_key = std::to_string(app_id);
  detail::json_cursor jc{json_text, 0};
  if (!jc.consume('{') || jc.consume('}')) return false;
  while (true) {
    std::string k;
    if (!jc.read_string(&k) || !jc.consume(':')) return false;
    if (k == id_key && jc.consume('{')) {
      bool ok = false;
      steam_store_entry entry;
      entry.app_id = app_id;
      bool is_free = false;
      std::string price_fmt;
      std::string item_type;
      if (!jc.consume('}')) {
        while (true) {
          std::string ek;
          if (!jc.read_string(&ek) || !jc.consume(':')) return false;
          if (ek == "success") {
            if (!jc.read_bool(&ok)) return false;
          } else if (ek == "data" && jc.consume('{')) {
            if (!jc.consume('}')) {
              while (true) {
                std::string dk;
                if (!jc.read_string(&dk) || !jc.consume(':')) return false;
                if (dk == "name") {
                  if (!jc.read_string(&entry.title)) return false;
                } else if (dk == "type") {
                  if (!jc.read_string(&item_type)) return false;
                } else if (dk == "is_free") {
                  if (!jc.read_bool(&is_free)) return false;
                } else if (dk == "controller_support") {
                  jc.skip_ws();
                  if (jc.pos < json_text.size() && json_text[jc.pos] == '"') {
                    if (!jc.read_string(&entry.controller_support)) return false;
                  } else if (!jc.skip_value()) return false;
                } else if (dk == "short_description") {
                  jc.skip_ws();
                  if (jc.pos < json_text.size() && json_text[jc.pos] == '"') {
                    std::string raw_desc;
                    if (!jc.read_string(&raw_desc)) return false;
                    entry.short_description = clean_steam_store_text(raw_desc);
                  } else if (!jc.skip_value()) return false;
                } else if (dk == "genres" && jc.consume('[')) {
                  if (!jc.consume(']')) {
                    while (true) {
                      if (jc.consume('{')) {
                        if (!jc.consume('}')) {
                          while (true) {
                            std::string gk;
                            if (!jc.read_string(&gk) || !jc.consume(':')) return false;
                            if (gk == "description") {
                              std::string gdesc;
                              if (!jc.read_string(&gdesc)) return false;
                              if (!gdesc.empty()) {
                                if (!entry.genres.empty()) entry.genres += ", ";
                                entry.genres += gdesc;
                              }
                            } else if (!jc.skip_value()) return false;
                            if (jc.consume('}')) break;
                            if (!jc.consume(',')) return false;
                          }
                        }
                      } else if (!jc.skip_value()) return false;
                      if (jc.consume(']')) break;
                      if (!jc.consume(',')) return false;
                    }
                  }
                } else if (dk == "price_overview" && jc.consume('{')) {
                  if (!jc.consume('}')) {
                    while (true) {
                      std::string pk;
                      if (!jc.read_string(&pk) || !jc.consume(':')) return false;
                      if (pk == "final_formatted") {
                        if (!jc.read_string(&price_fmt)) return false;
                      } else if (pk == "initial_formatted") {
                        if (!jc.read_string(&entry.original_price_str)) return false;
                      } else if (pk == "discount_percent") {
                        std::string num;
                        if (!jc.read_raw_number(&num)) return false;
                        entry.discount_percent = atoi(num.c_str());
                        entry.discounted = (entry.discount_percent > 0);
                      } else if (!jc.skip_value()) return false;
                      if (jc.consume('}')) break;
                      if (!jc.consume(',')) return false;
                    }
                  }
                } else if (dk == "platforms" && jc.consume('{')) {
                  if (!jc.consume('}')) {
                    while (true) {
                      std::string pk;
                      if (!jc.read_string(&pk) || !jc.consume(':')) return false;
                      if (pk == "windows") {
                        if (!jc.read_bool(&entry.windows)) return false;
                      } else if (!jc.skip_value()) return false;
                      if (jc.consume('}')) break;
                      if (!jc.consume(',')) return false;
                    }
                  }
                } else if (!jc.skip_value()) return false;
                if (jc.consume('}')) break;
                if (!jc.consume(',')) return false;
              }
            }
          } else if (!jc.skip_value()) return false;
          if (jc.consume('}')) break;
          if (!jc.consume(',')) return false;
        }
      }
      if (ok && !entry.title.empty() &&
          (item_type.empty() || item_type == "game" || item_type == "dlc")) {
        entry.price_str = !price_fmt.empty() ? price_fmt
                          : (is_free ? "Free" : "Steam Store");
        *out = std::move(entry);
        return true;
      }
      return false;
    } else if (!jc.skip_value()) return false;
    if (jc.consume('}')) break;
    if (!jc.consume(',')) return false;
  }
  return false;
}

inline bool parse_store_featured_items_array(detail::json_cursor& jc,
                                             std::vector<steam_store_entry>* out) {
  if (!jc.consume('[')) return jc.skip_value();
  if (jc.consume(']')) return true;
  while (true) {
    if (!jc.consume('{')) {
      if (!jc.skip_value()) return false;
    } else if (!jc.consume('}')) {
      steam_store_entry entry;
      std::string currency;
      std::string item_type_str;
      int item_type_num = 0;
      bool has_type_num = false;
      int orig_cents = 0;
      int final_cents = 0;
      bool has_orig = false;
      bool has_final = false;
      while (true) {
        std::string fk;
        if (!jc.read_string(&fk) || !jc.consume(':')) return false;
        jc.skip_ws();
        if (fk == "id") {
          std::string num;
          if (!jc.read_raw_number(&num)) return false;
          entry.app_id = (uint32_t)strtoul(num.c_str(), nullptr, 10);
        } else if (fk == "name") {
          if (jc.pos < jc.s.size() && jc.s[jc.pos] == '"') {
            if (!jc.read_string(&entry.title)) return false;
          } else if (!jc.skip_value()) return false;
        } else if (fk == "type") {
          if (jc.pos < jc.s.size() && jc.s[jc.pos] == '"') {
            if (!jc.read_string(&item_type_str)) return false;
          } else if (jc.pos < jc.s.size() &&
                     (std::isdigit((unsigned char)jc.s[jc.pos]) || jc.s[jc.pos] == '-')) {
            std::string num;
            if (!jc.read_raw_number(&num)) return false;
            item_type_num = atoi(num.c_str());
            has_type_num = true;
          } else if (!jc.skip_value()) return false;
        } else if (fk == "discounted") {
          if (!jc.read_bool(&entry.discounted)) {
            if (!jc.skip_value()) return false;
          }
        } else if (fk == "discount_percent") {
          if (jc.pos < jc.s.size() &&
              (std::isdigit((unsigned char)jc.s[jc.pos]) || jc.s[jc.pos] == '-')) {
            std::string num;
            if (!jc.read_raw_number(&num)) return false;
            entry.discount_percent = atoi(num.c_str());
          } else if (!jc.skip_value()) return false;
        } else if (fk == "original_price") {
          if (jc.pos < jc.s.size() &&
              (std::isdigit((unsigned char)jc.s[jc.pos]) || jc.s[jc.pos] == '-')) {
            std::string num;
            if (!jc.read_raw_number(&num)) return false;
            orig_cents = atoi(num.c_str());
            has_orig = true;
          } else if (!jc.skip_value()) return false;
        } else if (fk == "final_price") {
          if (jc.pos < jc.s.size() &&
              (std::isdigit((unsigned char)jc.s[jc.pos]) || jc.s[jc.pos] == '-')) {
            std::string num;
            if (!jc.read_raw_number(&num)) return false;
            final_cents = atoi(num.c_str());
            has_final = true;
          } else if (!jc.skip_value()) return false;
        } else if (fk == "currency") {
          if (jc.pos < jc.s.size() && jc.s[jc.pos] == '"') {
            if (!jc.read_string(&currency)) return false;
          } else if (!jc.skip_value()) return false;
        } else if (fk == "windows_available") {
          if (!jc.read_bool(&entry.windows)) {
            if (!jc.skip_value()) return false;
          }
        } else if (fk == "controller_support") {
          if (jc.pos < jc.s.size() && jc.s[jc.pos] == '"') {
            if (!jc.read_string(&entry.controller_support)) return false;
          } else if (!jc.skip_value()) return false;
        } else if (!jc.skip_value()) {
          return false;
        }
        if (jc.consume('}')) break;
        if (!jc.consume(',')) return false;
      }
      const bool is_app =
          (!has_type_num || item_type_num == 0) &&
          (item_type_str.empty() || item_type_str == "app");
      if (entry.app_id != 0 && !entry.title.empty() && is_app) {
        entry.price_str = has_final
                              ? format_steam_price(final_cents, currency)
                              : "Steam Store";
        if (entry.discounted && entry.discount_percent > 0 && has_orig &&
            orig_cents > 0 && (!has_final || orig_cents > final_cents)) {
          entry.original_price_str = format_steam_price(orig_cents, currency);
        }
        const bool dup = std::any_of(out->begin(), out->end(),
            [&](const steam_store_entry& e) { return e.app_id == entry.app_id; });
        if (!dup) out->push_back(std::move(entry));
      }
    }
    if (jc.consume(']')) break;
    if (!jc.consume(',')) return false;
  }
  return true;
}

inline bool parse_store_featured_json(const std::string& json_text,
                                      std::vector<steam_store_entry> out_kinds[3],
                                      std::string* err = nullptr) {
  if (!out_kinds) return false;
  for (int i = 0; i < 3; ++i) out_kinds[i].clear();
  detail::json_cursor jc{json_text, 0};
  if (!jc.consume('{')) {
    if (err) *err = "invalid Steam featured categories JSON";
    return false;
  }
  if (jc.consume('}')) return false;

  bool any_category = false;
  while (true) {
    std::string key;
    if (!jc.read_string(&key) || !jc.consume(':')) {
      if (err) *err = "malformed Steam featured categories JSON";
      return false;
    }
    int kind_idx = -1;
    if (key == "top_sellers") kind_idx = 0;
    else if (key == "specials") kind_idx = 1;
    else if (key == "new_releases") kind_idx = 2;

    if (kind_idx >= 0 && jc.consume('{')) {
      any_category = true;
      if (!jc.consume('}')) {
        while (true) {
          std::string ck;
          if (!jc.read_string(&ck) || !jc.consume(':')) {
            if (err) *err = "malformed Steam featured category";
            return false;
          }
          if (ck == "items") {
            if (!parse_store_featured_items_array(jc, &out_kinds[kind_idx])) {
              if (err) *err = "malformed Steam featured items array";
              return false;
            }
          } else if (!jc.skip_value()) {
            if (err) *err = "malformed Steam featured category field";
            return false;
          }
          if (jc.consume('}')) break;
          if (!jc.consume(',')) {
            if (err) *err = "malformed Steam featured category";
            return false;
          }
        }
      }
    } else if (!jc.skip_value()) {
      if (err) *err = "malformed Steam featured categories JSON";
      return false;
    }
    if (jc.consume('}')) break;
    if (!jc.consume(',')) {
      if (err) *err = "malformed Steam featured categories JSON";
      return false;
    }
  }
  if (!any_category && err && err->empty()) {
    *err = "Steam featured categories response missing expected sections";
  }
  return any_category;
}

}  // namespace longan

#endif  // TIRAMISU_HOST_STEAM_PROTOCOL_H
