// UTF-8 decoding and encoding shared by the engine (Controller, Composer, CharModel,
// PersonalModel, UserChoices), so malformed bytes read the same everywhere, and UTF-8 paths.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace ProjectKey {

// Decodes one UTF-8 sequence at `i`, advancing it; malformed bytes decode as U+FFFD.
inline char32_t NextCodePoint(std::string_view s, size_t& i) {
  unsigned char c = static_cast<unsigned char>(s[i++]);
  int extra = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xe ? 2 : (c >> 3) == 0x1e ? 3 : -1;
  if (extra < 0) return 0xfffd;
  char32_t cp = extra == 0 ? c : c & (0x3f >> extra);
  for (int k = 0; k < extra; k++) {
    if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) return 0xfffd;
    cp = cp << 6 | (static_cast<unsigned char>(s[i++]) & 0x3f);
  }
  return cp;
}

inline void AppendUtf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

inline std::string EncodeUtf8(uint32_t cp) {
  std::string out;
  AppendUtf8(out, cp);
  return out;
}

// Paths come and go as UTF-8; a plain std::string would be read in the ANSI code page on Windows.
inline std::filesystem::path Path(const std::string& utf8) {
  return std::u8string(utf8.begin(), utf8.end());
}

inline std::string Utf8(const std::filesystem::path& path) {
  std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

// UTF-16 length of UTF-8 text.
inline uint32_t Utf16Length(const std::string& utf8) {
  uint32_t units = 0;
  for (size_t i = 0; i < utf8.size();) {
    units += NextCodePoint(utf8, i) >= 0x10000 ? 2u : 1u;
  }
  return units;
}

// Bytes of UTF-8 text that hold its first `units` UTF-16 code units, for
// platforms that count in bytes (Fcitx5, Pango); all of it when it is shorter.
inline size_t Utf8Bytes(const std::string& utf8, uint32_t units) {
  size_t i = 0;
  for (uint32_t n = 0; i < utf8.size() && n < units;) {
    char32_t cp = NextCodePoint(utf8, i);
    n += cp >= 0x10000 ? 2 : 1;
  }
  return i;
}

// UTF-16 for text the platforms count in UTF-16 code units, and back.
inline std::u16string ToUtf16(const std::string& s) {
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    char32_t cp = NextCodePoint(s, i);
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out += static_cast<char16_t>(0xd800 + (cp >> 10));
      out += static_cast<char16_t>(0xdc00 + (cp & 0x3ff));
    } else {
      out += static_cast<char16_t>(cp);
    }
  }
  return out;
}

inline std::string ToUtf8(const std::u16string& s) {
  std::string out;
  out.reserve(s.size() * 3);
  for (size_t i = 0; i < s.size(); i++) {
    char32_t cp = s[i];
    if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < s.size() && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
      cp = 0x10000 + ((cp - 0xd800) << 10) + (s[++i] - 0xdc00);
    }
    AppendUtf8(out, static_cast<uint32_t>(cp));
  }
  return out;
}

}  // namespace ProjectKey
