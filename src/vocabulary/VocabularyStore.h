#pragma once

#include <cstdint>
#include <optional>
#include <string>

struct VocabularyContext {
  std::string title;
  std::string author;
  std::string series;
  std::optional<float> seriesIndex;
  std::string chapter;
  uint16_t page = 0;
  uint16_t spine = 0;
  uint32_t startOffset = UINT32_MAX;
};

// One word whose card the reader stopped on.
struct CardLookup {
  std::string word;
  std::string headword;
  std::string meaning;   // the main meaning the card showed
  std::string sentence;  // the words around it
  std::string title;
  uint16_t spine = 0;
  uint32_t startOffset = UINT32_MAX;
  uint32_t seconds = 0;     // how long the cursor stayed
  bool found = false;       // the card had an entry
  bool prepared = false;    // the meaning came from the book, not the dictionary
  bool openedEntry = false;  // the full entry was opened from the card
  bool startWord = false;   // the cursor was placed here by the reader, not moved here
};

class VocabularyStore {
 public:
  static constexpr const char* FILE_PATH = "/Vocabulary.txt";
  static constexpr const char* CARD_FILE_PATH = "/Lookups.txt";

  // A failed export must never prevent a successful dictionary lookup.
  static bool append(const VocabularyContext& context, const std::string& word, const std::string& headword,
                     const std::string& definition, bool htmlDefinition);

  static bool appendCard(const CardLookup& lookup);
};
