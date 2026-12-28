// UTF-8 checked, mended and cut between characters. A browser closes its
// WebSocket at the first text message that is not UTF-8, so no text may
// reach it with a character cut in two.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace hfc {

// The bytes of the well-formed character at `i` (1 to 4), 0 if there is none
// (RFC 3629: no overlong forms, no surrogates, nothing above U+10FFFF).
inline std::size_t utf8CharAt(const char* s, std::size_t n, std::size_t i) {
  const auto c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) return 1;
  std::size_t len;
  uint32_t cp, min;
  if ((c & 0xE0) == 0xC0) len = 2, cp = c & 0x1F, min = 0x80;
  else if ((c & 0xF0) == 0xE0) len = 3, cp = c & 0x0F, min = 0x800;
  else if ((c & 0xF8) == 0xF0) len = 4, cp = c & 0x07, min = 0x10000;
  else return 0;
  if (n - i < len) return 0;
  for (std::size_t k = 1; k < len; ++k) {
    const auto d = static_cast<unsigned char>(s[i + k]);
    if ((d & 0xC0) != 0x80) return 0;
    cp = (cp << 6) | (d & 0x3F);
  }
  return cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? 0 : len;
}

inline bool validUtf8(const char* s, std::size_t n) {
  for (std::size_t i = 0; i < n;) {
    const std::size_t len = utf8CharAt(s, n, i);
    if (!len) return false;
    i += len;
  }
  return true;
}
inline bool validUtf8(const std::string& s) { return validUtf8(s.data(), s.size()); }

// The same text, each byte that belongs to no character replaced by U+FFFD.
inline std::string mendUtf8(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (std::size_t i = 0; i < s.size();) {
    const std::size_t len = utf8CharAt(s.data(), s.size(), i);
    if (len) out.append(s, i, len);
    else out += "\xEF\xBF\xBD";
    i += len ? len : 1;
  }
  return out;
}

// Characters, not bytes (a byte that belongs to none counts as one).
inline std::size_t utf8Length(const std::string& s) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < s.size(); ++count) {
    const std::size_t len = utf8CharAt(s.data(), s.size(), i);
    i += len ? len : 1;
  }
  return count;
}

// At most the first `chars` characters.
inline std::string utf8Cut(const std::string& s, std::size_t chars) {
  std::size_t i = 0;
  for (; i < s.size() && chars > 0; --chars) {
    const std::size_t len = utf8CharAt(s.data(), s.size(), i);
    i += len ? len : 1;
  }
  return s.substr(0, i);
}

}  // namespace hfc
