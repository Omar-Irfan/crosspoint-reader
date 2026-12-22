#pragma once

#include <Epub/Page.h>
#include <I18n.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"
#include "util/Dictionary.h"

// Paged viewer for one dictionary definition. HTML definitions are laid out
// through the EPUB chapter parser into styled Pages; anything else (plain
// text, or HTML too damaged to parse) is word-wrapped once on entry and each
// page renders spans of the original string, so no per-line copies are held.
class DictionaryDefinitionActivity final : public Activity {
 public:
  explicit DictionaryDefinitionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string headword,
                                        std::string definition, bool htmlDefinition = false)
      : Activity("DictionaryDefinition", renderer, mappedInput),
        content{.headword = std::move(headword), .text = std::move(definition)},
        htmlDefinition(htmlDefinition) {}

  // Opened for a word of the book: holding Back (or the header) returns to the page, past the word picker.
  void setFromBook() { fromBook = true; }

  // Looks word up; a phrase that is not an entry is glossed word by word
  // instead (see DictionaryGloss), as HTML when html is set, otherwise as
  // plain text with headword-marker lines. glossed reports which happened.
  static bool lookupOrGloss(Dictionary& dictionary, const char* word, bool html, std::string& text,
                            std::string& headword, Dictionary::LookupResult& result, bool* glossed = nullptr);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  // Puts what was selected, when the entry shown is another form of it, and the word's breakdown above the entry.
  static void prependLookupHeader(const char* query, const std::string& headword, bool html, std::string& text);

  // One wrapped display line: a byte span of `definition`. Wrapping keeps
  // lines under the screen width, so uint16_t length is ample.
  struct Line {
    uint32_t start;
    uint16_t len;
    uint16_t y;  // from the top of the body
    bool bold;
  };

  // Usable body-text area between the header and the button hints.
  struct BodyArea {
    int x;
    int y;
    int width;
    int height;
  };

  BodyArea bodyArea() const;

  struct Definition {
    std::string headword;
    std::string text;
    std::vector<std::unique_ptr<Page>> pages;
    std::vector<Line> lines;
    std::vector<uint32_t> pageStarts;  // first line of each plain-text page
    int currentPage = 0;
    int totalPages = 1;

    // Lines [first, second) of a plain-text page.
    std::pair<int, int> pageLines(const int page) const {
      const int count = static_cast<int>(lines.size());
      if (page < 0 || page >= static_cast<int>(pageStarts.size())) return {count, count};
      return {static_cast<int>(pageStarts[page]),
              page + 1 < static_cast<int>(pageStarts.size()) ? static_cast<int>(pageStarts[page + 1]) : count};
    }
  };

  bool prepareDefinition(Definition& next);
  bool layoutHtmlPages(Definition& next);
  bool layoutEntryPages(Definition& next);
  bool wrapText(Definition& next);
  bool prepareFont(std::string& definition, int fontId);
  bool reserveLines(Definition& next, size_t count);
  int measureSpan(int fontId, const char* text, size_t len, EpdFontFamily::Style family = EpdFontFamily::REGULAR) const;
  void drawBody(int fontId, int x, int startY, int currentPage) const;
  // False when no word is found; result is then LowMemory or NotFound.
  static bool buildGloss(Dictionary& dictionary, const std::string& phrase, bool html, std::string& out,
                         Dictionary::LookupResult& result);
  void showMessage(StrId message);

  Definition content;
  const bool htmlDefinition;
  bool fromBook = false;
  StrId message = StrId::STR_DICT_NOT_FOUND;
  unsigned long messageTime = 0;
  bool messageVisible = false;
  bool initialLayoutFailed = false;
  ButtonNavigator buttonNavigator;
};
