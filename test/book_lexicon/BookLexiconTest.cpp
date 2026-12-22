#include <gtest/gtest.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "BookLexiconFormat.h"

namespace {

using bookLexicon::key;
using bookLexicon::letters;

std::string le(uint64_t value, const int bytes) {
  std::string out;
  for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (8 * i) & 0xFF);
  return out;
}

std::string build(std::vector<std::pair<uint64_t, std::string>> cards) {
  std::sort(cards.begin(), cards.end());
  std::string index = "CPL1" + le(cards.size(), 4);
  std::string text;
  for (const auto& [hash, card] : cards) {
    index += le(hash, 8) + le(8 + 16 * cards.size() + text.size(), 4) + le(card.size(), 4);
    text += card;
  }
  return index + text;
}

bool find(const std::string& data, const char* previous, const char* word, const char* next, std::string& card) {
  return bookLexicon::find(
      [&data](const size_t offset, void* out, const size_t size) {
        if (offset + size > data.size()) return false;
        memcpy(out, data.data() + offset, size);
        return true;
      },
      letters(previous), letters(word), letters(next), card);
}

TEST(BookLexicon, LettersDropHarakatPunctuationAndHamzaSeats) {
  EXPECT_EQ(letters("فَـ«إِنْ»"), "فان");
  EXPECT_EQ(letters("الْفِكْرَةُ:"), "الفكرة");
  EXPECT_EQ(letters("(12) word ﷺ"), "");
  EXPECT_EQ(letters(nullptr), "");
}

// The same value as sharh-kit's wordcards.key(): the two sides must agree byte for byte.
TEST(BookLexicon, HashMatchesTheTool) {
  EXPECT_EQ(key('T', letters("إِلَى،"), letters("«ٱلْقَلْبِ»"), letters("فَـ«إِنْ»")), 0x860CD155061BBC49ULL);
}

TEST(BookLexicon, FindsByContextThenByWord) {
  const std::string data = build({{key('T', "نور", "قلبه", "فيرى"), "spiritual"},
                                  {key('N', "", "قلبه", "ينبض"), "organ"},
                                  {key('P', "في", "عين", ""), "spring"},
                                  {key('W', "", "سارية", ""), "name"}});
  std::string card;
  EXPECT_TRUE(find(data, "نُورِ", "قَلْبِهِ،", "فَيَرَى", card));
  EXPECT_EQ(card, "spiritual");
  EXPECT_TRUE(find(data, "", "قلبه", "ينبض", card));  // first word of a page: no word before it
  EXPECT_EQ(card, "organ");
  EXPECT_TRUE(find(data, "في", "عين", "", card));
  EXPECT_EQ(card, "spring");
  EXPECT_TRUE(find(data, "x", "سارِيَةَ", "y", card));
  EXPECT_EQ(card, "name");
  EXPECT_FALSE(find(data, "كل", "قلبه", "شيء", card));  // unknown place: left to the dictionary
}

TEST(BookLexicon, RejectsDamagedFiles) {
  const std::string data = build({{key('W', "", "علم", ""), "card"}});
  std::string card;
  EXPECT_FALSE(find("", "", "علم", "", card));
  EXPECT_FALSE(find("XXXX" + data.substr(4), "", "علم", "", card));
  EXPECT_FALSE(find(data.substr(0, data.size() - 1), "", "علم", "", card));
  EXPECT_FALSE(find(data.substr(0, 12), "", "علم", "", card));
  EXPECT_FALSE(find("CPL1" + le(0xFFFFFFFF, 4), "", "علم", "", card));
}

}  // namespace
