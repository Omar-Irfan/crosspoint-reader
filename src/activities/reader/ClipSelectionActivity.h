#pragma once

#include <Epub/Page.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "components/OptionPopup.h"
#include "components/themes/BaseTheme.h"
#include "util/BookLexicon.h"
#include "util/Dictionary.h"
#include "util/WordSelectionInput.h"

class ClipSelectionActivity final : public Activity {
 public:
  // Words picked inside a dictionary entry peek with the entry's own, already open, dictionary.
  // The font the borrowed pages were laid out with, when it is not the reading font.
  void setFont(const int id) { fontId = id; }
  void setPeekDictionary(Dictionary& dictionary) { peekSource = &dictionary; }
  // Meanings prepared for this book (see BookLexicon); the peek shows them before asking the dictionary.
  void setBookLexicon(std::string path) { bookLexiconPath = std::move(path); }
  // Words the peek card rests on are recorded for this book (see VocabularyStore::appendCard).
  void enableCardLog(std::string title, const uint16_t spine) {
    cardLogTitle = std::move(title);
    cardLogSpine = spine;
    cardLogEnabled = true;
  }
  enum class Mode : uint8_t { Clip, Lookup, DefinitionLookup };

  struct Selection {
    uint16_t firstPage = 0;
    uint16_t lastPage = 0;
    uint16_t firstWord = 0;
    uint16_t lastWord = 0;
    bool valid = false;
  };

  ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                        std::vector<std::unique_ptr<Page>> pages, int marginLeft, int marginTop, int initialX = -1,
                        int initialY = -1, Mode mode = Mode::Clip);

  // The definition viewer retains these pages until this child exits.
  ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                        std::span<const std::unique_ptr<Page>> borrowedPages, int marginLeft, int marginTop,
                        Selection selection, int initialX = -1, int initialY = -1);

  // Restore a previous selection (page offsets relative to the first page) on enter.
  void setInitialSelection(const Selection& selection) { initialSelection = selection; }

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool isReaderActivity() const override { return true; }
  bool handleHomeGesture() override;

 private:
  struct WordBox {
    int16_t x = 0;
    int16_t y = 0;
    int16_t width = 0;
    int16_t height = 0;
    uint16_t row = 0;
    uint8_t pageOffset = 0;
    uint16_t pageWordIndex = 0;
    uint32_t startOffset = UINT32_MAX;
    uint32_t endOffset = UINT32_MAX;
    const char* text = nullptr;
    bool paragraphStart = false;
    bool isRtl = false;
    bool discretionaryHyphen = false;
  };

  static constexpr size_t MAX_SELECTABLE_WORDS = 240;

  bool extractWords();
  size_t pageCount() const { return borrowedPages.empty() ? pages.size() : borrowedPages.size(); }
  const Page& pageAt(size_t index) const { return *(borrowedPages.empty() ? pages[index] : borrowedPages[index]); }
  bool isLookup() const { return mode != Mode::Clip; }
  int firstAction() const { return lookupAvailable ? 0 : 1; }
  int actionCount() const { return mode == Mode::DefinitionLookup ? 1 : 3 - firstAction(); }
  int actionAt(int x, int y) const;
  int closestInRow(uint16_t row, int centerX) const;
  int wordAt(int x, int y) const;
  int dragWordAt(int x, int y) const;
  bool selectionContains(int x, int y) const;
  int nextPageStartIndexForTouchDrag() const;
  bool isWithinCurrentPageEndDwellSlop(int x, int y) const;
  void moveVertical(int direction);
  void selectIndex(int index);
  void moveToPage(int pageOffset);
  void confirmSelection(ClippingResult::Action action = ClippingResult::Action::Clip);
  void loopButtons();
  bool handleButtons(uint8_t buttons);
  Rect handleRect(int index, bool start) const;
  Rect actionRect() const;
  int selectionTop() const;
  int textOffset() const;
  int textXOffset() const;
  void cancel();
  void buildContext(int first, int last, std::string& out, int extraSentences = 1, int maxWordsEachSide = 60) const;
  bool buildSelectedText(int first, int last, std::string& text) const;
  void drawSelection() const;
  bool renderIncremental();
  void ditherGapBetween(const WordBox& a, const WordBox& b, int offsetX, int offset) const;

  // Peek card (Lookup mode, button boards): the meaning of the word under the cursor fills a half-page card
  // by itself shortly after the cursor stops; Confirm opens the full entry, Back returns to the page.
  static constexpr unsigned long PEEK_DELAY_MS = 250;
  static constexpr size_t MAX_PEEK_LINES = 8;
  static constexpr float PEEK_MAX_POINT_SIZE = 16.0f;
  static constexpr int MAX_PEEK_MAIN_ROWS = 4;
  static constexpr int MAX_PEEK_ROWS = 3;
  // The card also appears on words passed on the way to another one; only a stop this long is a lookup.
  static constexpr unsigned long CARD_LOG_MIN_MS = 2000;
  static constexpr int CARD_LOG_WORDS_EACH_SIDE = 12;
  void logCard();
  bool peekActive() const { return peekEnabled; }
  void schedulePeek();
  void runPeek();
  bool peekOnTop() const;
  Rect peekRect(bool top) const;
  void drawPeek() const;
  int neighbourInText(int index, int direction) const;
  bool splitPeek(const std::string& definition, std::string& main, std::string& rest);

  std::vector<std::unique_ptr<Page>> pages;
  std::span<const std::unique_ptr<Page>> borrowedPages;
  Selection initialSelection;
  const int marginLeft;
  const int marginTop;
  const int initialX;
  const int initialY;
  const Mode mode;
  bool lookupAvailable = false;
  OptionPopup actionPopup;
  // ponytail: retain 16 button frames during refresh; increase only if overflow is observed.
  std::array<uint8_t, 16> pendingButtons{};
  size_t pendingButtonCount = 0;
  WordSelectionInput selectionInput;
  int fontId = 0;
  int lineHeight = 0;
  std::unique_ptr<WordBox[]> words;
  size_t wordCount = 0;
  int selected = 0;
  int rangeStart = -1;
  uint8_t currentPageOffset = 0;
  uint16_t rowCount = 0;
  bool touchDragSelecting = false;
  bool ignoreInitialTouch = false;
  int dragOffsetX = 0;
  int dragOffsetY = 0;
  bool touchDragHasMoved = false;
  int touchDragStartX = 0;
  int touchDragStartY = 0;
  int touchDragPageEndIndex = -1;
  unsigned long touchDragPageEndHeldSince = 0;
  int lastRenderedSelected = -1;
  int lastRenderedRangeStart = -1;
  int lastRenderedPageOffset = -1;
  int lastRenderedTextOffset = 0;
  int lastRenderedTextXOffset = 0;
  bool peekEnabled = false;
  bool peekDictReady = false;
  std::string bookLexiconPath;
  BookLexicon peekLexicon;
  Dictionary peekDict;
  Dictionary* peekSource = nullptr;  // an already-open dictionary to use instead of peekDict
  unsigned long peekDueAt = 0;
  int peekWord = -1;
  bool peekFound = false;
  bool peekPrepared = false;
  std::string peekMeaning;  // plain text of the main meaning, kept for the card log
  unsigned long peekShownAt = 0;
  bool cardLogEnabled = false;
  bool cardMoved = false;        // the cursor left the word it was placed on
  bool cardEntryOpened = false;  // Confirm opened the full entry
  std::string cardLogTitle;
  uint16_t cardLogSpine = 0;
  // The card's parts: headword, the boxed root (or a label such as عامية), the main meaning, then the other lines.
  std::string peekHead;
  int peekNextPrep = 0;  // preposition class of the word after the cursor (see prepositionClass), 0 = none
  std::string peekBox;
  std::vector<std::string> peekMain;  // the main meaning, wrapped
  int peekHeadFont = 0;
  int peekMainFont = 0;
  int peekRestFont = 0;
  bool peekRenderedTop = false;
  int peekRenderedWord = -2;
  int peekUntilFullRefresh = 0;  // card changes left before a ghost-clearing refresh (the reader's refresh setting)
  std::vector<std::vector<std::string>> peekRest;  // the other lines, each wrapped
};
