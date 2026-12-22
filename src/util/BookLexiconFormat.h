#pragma once

#include <Utf8.h>

#include <cstdint>
#include <cstring>
#include <string>

// Format and lookup of the word cards a book can carry (META-INF/crosspoint-lexicon.bin), written by the Mac tool that
// built the EPUB. A place in the book is found by the word and its two neighbours, letters only, so layout does not
// matter. Little-endian: "CPL1", u32 keys, then per key u64 hash, u32 offset, u32 length (sorted by hash), then cards.
namespace bookLexicon {

constexpr size_t HEADER_SIZE = 8;
constexpr size_t RECORD_SIZE = 16;
constexpr uint32_t MAX_KEYS = 1000000;
constexpr uint32_t MAX_CARD_BYTES = 8192;

// Arabic letters only (no harakat, tatweel or punctuation), every alif bare.
inline std::string letters(const char* text) {
  std::string out;
  const auto* p = reinterpret_cast<const unsigned char*>(text ? text : "");
  while (*p) {
    const auto* start = p;
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0x0622 || cp == 0x0623 || cp == 0x0625 || cp == 0x0671) {
      out += "\xD8\xA7";
    } else if ((cp >= 0x0621 && cp <= 0x063A) || (cp >= 0x0641 && cp <= 0x064A)) {
      out.append(reinterpret_cast<const char*>(start), static_cast<size_t>(p - start));
    }
  }
  return out;
}

inline uint64_t key(const char kind, const std::string& previous, const std::string& word, const std::string& next) {
  uint64_t hash = 0xCBF29CE484222325ULL;  // FNV-1a
  const auto add = [&hash](const char c) { hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001B3ULL; };
  add(kind);
  for (const char c : previous) add(c);
  add('\x1F');
  for (const char c : word) add(c);
  add('\x1F');
  for (const char c : next) add(c);
  return hash;
}

inline uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}

// readAt(offset, buffer, size) -> bool. The arguments are already reduced with letters().
template <typename ReadAt>
bool find(ReadAt&& readAt, const std::string& previous, const std::string& word, const std::string& next,
          std::string& card) {
  uint8_t record[RECORD_SIZE];
  if (word.empty() || !readAt(0, record, HEADER_SIZE) || memcmp(record, "CPL1", 4) != 0) return false;
  const uint32_t count = le32(record + 4);
  if (count > MAX_KEYS) return false;
  // Most specific first. A book stores a key only when all its places want the same card, so any hit is right.
  const uint64_t keys[] = {key('T', previous, word, next), key('N', "", word, next), key('P', previous, word, ""),
                           key('W', "", word, "")};
  for (const uint64_t wanted : keys) {
    uint32_t low = 0;
    uint32_t high = count;
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      if (!readAt(HEADER_SIZE + static_cast<size_t>(middle) * RECORD_SIZE, record, RECORD_SIZE)) return false;
      const uint64_t hash = static_cast<uint64_t>(le32(record + 4)) << 32 | le32(record);
      if (hash == wanted) {
        const uint32_t length = le32(record + 12);
        if (length == 0 || length > MAX_CARD_BYTES) return false;
        card.resize(length);
        return readAt(le32(record + 8), card.data(), length);
      }
      if (hash < wanted) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
  }
  return false;
}

}  // namespace bookLexicon
