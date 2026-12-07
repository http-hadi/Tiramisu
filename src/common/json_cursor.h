#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace longan::detail {

struct json_cursor {
  const std::string& s;
  size_t pos = 0;
  bool strict = false;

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
            if (strict && cp >= 0xD800 && cp <= 0xDFFF) return false;
            append_utf8(r, cp);
            break;
          }
          default:
            if (strict) return false;
            r.push_back(e);
            break;
        }
      } else {
        if (strict && static_cast<unsigned char>(c) < 0x20) return false;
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

}  // namespace longan::detail
