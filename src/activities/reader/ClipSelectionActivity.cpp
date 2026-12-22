#include "ClipSelectionActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingText.h"
#include "clippings/SelectionGeometry.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "util/AiAssist.h"
#include "util/BookLexiconFormat.h"
#include "util/DictionaryFont.h"
#include "util/DictionaryRegistry.h"
#include "util/WordSelectionInput.h"
#include "vocabulary/VocabularyStore.h"

using Input = WordSelectionInput;

namespace {

constexpr int TOUCH_DRAG_MOVEMENT_PX = 4;
constexpr unsigned long TOUCH_PAGE_ADVANCE_HOLD_MS = 1000;
constexpr int TOUCH_PAGE_END_DWELL_SLOP_PX = 8;
constexpr ClippingResult::Action SELECTION_ACTIONS[] = {ClippingResult::Action::Lookup, ClippingResult::Action::Clip,
                                                        ClippingResult::Action::Bookmark};

const char* cleanWordStart(const char* text) {
  if (!text) return "";
  if (clippingText::hasEmSpacePrefix(text)) text += 3;
  while (*text != '\0' && (*text == ' ' || *text == '\r' || *text == '\n' || *text == '\t' ||
                           (static_cast<uint8_t>(text[0]) == 0xC2 && static_cast<uint8_t>(text[1]) == 0xA0))) {
    text += static_cast<uint8_t>(text[0]) == 0xC2 ? 2 : 1;
  }
  return text;
}

}  // namespace

ClipSelectionActivity::ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             std::vector<std::unique_ptr<Page>> pages, const int marginLeft,
                                             const int marginTop, const int initialX, const int initialY,
                                             const Mode mode)
    : Activity("ClipSelection", renderer, mappedInput),
      pages(std::move(pages)),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      mode(mode) {}

ClipSelectionActivity::ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             std::span<const std::unique_ptr<Page>> borrowedPages, const int marginLeft,
                                             const int marginTop, const Selection selection, const int initialX,
                                             const int initialY)
    : Activity("ClipSelection", renderer, mappedInput),
      borrowedPages(borrowedPages),
      initialSelection(selection),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      mode(Mode::DefinitionLookup) {}

void ClipSelectionActivity::onEnter() {
  Activity::onEnter();
  std::string dictionaryPath;
  lookupAvailable =
      mode == Mode::DefinitionLookup || DictionaryRegistry::resolveBasePath(SETTINGS.dictionaryName, dictionaryPath);
  if (fontId == 0) fontId = SETTINGS.getReaderFontId();
  lineHeight = renderer.getLineHeight(fontId);
  const bool extracted = extractWords();
  if (!extracted && mode == Mode::DefinitionLookup) {
    static constexpr StrId OPTIONS[] = {StrId::STR_BACK};
    actionPopup.show(StrId::STR_DICT_LOW_MEMORY, OPTIONS, 1, 0, [this](int) { cancel(); });
    requestUpdate();
    return;
  }
  if (!extracted || wordCount == 0) {
    if (wordCount == 0) LOG_ERR("CLIP", "No selectable words on current page");
    cancel();
    return;
  }
  uint16_t firstPageRows = 0;
  for (size_t i = 0; i < wordCount; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != 0) break;
    firstPageRows = std::max<uint16_t>(firstPageRows, static_cast<uint16_t>(word.row + 1));
  }
  const int middle = closestInRow(firstPageRows / 2, renderer.getScreenWidth() / 2);
  if (middle >= 0) selected = middle;
  if (initialSelection.valid) {
    for (size_t i = 0; i < wordCount; ++i) {
      const auto& word = words[i];
      // The definition viewer shows the whole range; otherwise (restoring after a lookup) only place the cursor and
      // leave rangeStart unset so the user can freely pick a new word.
      if (mode == Mode::DefinitionLookup && word.pageOffset == initialSelection.firstPage &&
          word.pageWordIndex == initialSelection.firstWord)
        rangeStart = static_cast<int>(i);
      if (word.pageOffset == initialSelection.lastPage && word.pageWordIndex == initialSelection.lastWord)
        selected = static_cast<int>(i);
    }
  }
  currentPageOffset = words[selected].pageOffset;
  if (initialX >= 0) {
    const int hit = wordAt(initialX, initialY);
    if (hit < 0) {
      cancel();
      return;
    }
    selected = rangeStart = hit;
    ignoreInitialTouch = true;
  }
  if (mode != Mode::Clip && lookupAvailable && !mappedInput.hasTouch()) {
    peekEnabled = true;
    if (peekSource) {
      peekDictReady = true;
    } else {
      peekDictReady = peekDict.open(SETTINGS.dictionaryName);
      if (peekDictReady && peekDict.needsIndex()) peekDictReady = peekDict.buildIndex();
    }
    peekLexicon.open(bookLexiconPath);
    runPeek();
  }
  requestUpdate();
}

void ClipSelectionActivity::onExit() {
  logCard();
  Activity::onExit();
}

bool ClipSelectionActivity::extractWords() {
  wordCount = 0;
  size_t capacity = 0;
  if (mode == Mode::DefinitionLookup) {
    for (size_t i = 0; i < pageCount(); ++i) {
      for (const auto& element : pageAt(i).elements) {
        if (element->getTag() == TAG_PageLine) {
          const auto* block = static_cast<const PageLine&>(*element).getBlock();
          if (block && block->valid()) capacity += block->wordCount();
        }
      }
    }
    const size_t bytes = capacity * sizeof(WordBox);
    const auto heap = HalMemory::getDefaultHeap();
    if (capacity > UINT16_MAX || heap.largestBlockBytes < bytes || heap.freeBytes < bytes + 8192) {
      LOG_ERR("DICT", "Low heap for selection (%u bytes)", static_cast<unsigned>(bytes));
      return false;
    }
  } else if (pageCount() > 0) {
    size_t firstPageWords = 0;
    for (const auto& element : pageAt(0).elements) {
      if (element->getTag() == TAG_PageLine) {
        const auto* block = static_cast<const PageLine&>(*element).getBlock();
        if (block && block->valid()) firstPageWords += block->wordCount();
      }
    }
    capacity = std::min<size_t>(UINT16_MAX, std::max<size_t>(MAX_SELECTABLE_WORDS, firstPageWords + 10));
  }
  words = makeUniqueNoThrow<WordBox[]>(capacity);
  if (!words) {
    LOG_ERR("CLIP", "OOM: selection words (%u bytes)", static_cast<unsigned>(capacity * sizeof(WordBox)));
    return false;
  }
  rowCount = 0;
  const bool needsFontPrewarm = renderer.isSdCardFont(fontId);
  bool paragraphStartPending = false;

  for (size_t pageOffset = 0; pageOffset < pageCount(); ++pageOffset) {
    uint16_t pageWordIndex = 0;
    for (const auto& element : pageAt(pageOffset).elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = line.getBlock();
      if (!block || !block->valid()) continue;

      if (needsFontPrewarm && block->wordCount() != 0) {
        uint8_t styleMask = 0;
        for (uint16_t i = 0; i < block->wordCount(); ++i) {
          styleMask |= static_cast<uint8_t>(1U << (static_cast<uint8_t>(block->wordStyle(i)) & 0x03));
        }
        // Borrow the line's packed words to prepare advances before measuring, without copying or truncating text.
        const char* text = block->wordText(0);
        const uint16_t lastWord = block->wordCount() - 1;
        const size_t textLength = block->wordText(lastWord) + block->wordTextLen(lastWord) + 1 - text;
        renderer.ensureSdCardFontReady(fontId, &text, &textLength, 1, false, false, styleMask);
      }

      const size_t lineStart = wordCount;
      const bool isRtl = block->getBlockStyle().isRtl;
      const int8_t characterSpacing = block->getBlockStyle().characterSpacing;
      const size_t remaining = capacity - lineStart;
      size_t rtlWordCount = 0;
      const int lineFont = TextBlock::renderFontId(renderer, block->blockFontId(fontId), fontId);
      const int rubyShift = block->getRubyShift(renderer.getFontAscenderSize(lineFont));
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        if (block->wordStartsParagraph(i)) paragraphStartPending = true;
        const char* text = block->wordText(i);
        if (!clippingText::hasVisibleText(text)) continue;

        const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
        const int wordFont = TextBlock::renderFontId(renderer, block->wordFontId(i, fontId), fontId);
        int width = renderer.getTextAdvanceX(wordFont, text, style, characterSpacing);
        if (width <= 0) continue;
        if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
          width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i)));
        }

        if (!isRtl && wordCount == capacity) break;

        WordBox& word = isRtl ? words[lineStart + (rtlWordCount < remaining ? rtlWordCount : rtlWordCount % remaining)]
                              : words[wordCount++];
        word.x = static_cast<int16_t>(marginLeft + line.xPos + block->wordXpos(i));
        word.y = static_cast<int16_t>(marginTop + line.yPos + rubyShift + block->wordYOffset(renderer, fontId, i));
        word.width = static_cast<int16_t>(width);
        word.height = static_cast<int16_t>(renderer.getLineHeight(wordFont));
        word.row = rowCount;
        word.pageOffset = static_cast<uint8_t>(pageOffset);
        word.pageWordIndex = pageWordIndex++;
        word.startOffset = block->wordSourceRange(i).start;
        word.endOffset = block->wordSourceRange(i).end;
        word.text = text;
        word.paragraphStart = false;
        word.isRtl = isRtl;
        word.discretionaryHyphen = block->wordHasDiscretionaryHyphen(i);
        if (isRtl) ++rtlWordCount;
      }
      if (isRtl) {
        const size_t stored = std::min(remaining, rtlWordCount);
        wordCount = lineStart + stored;
        if (rtlWordCount > remaining) {
          std::rotate(words.get() + lineStart, words.get() + lineStart + rtlWordCount % remaining,
                      words.get() + wordCount);
        }
        std::reverse(words.get() + lineStart, words.get() + wordCount);
      }
      if (wordCount > lineStart && paragraphStartPending) {
        // Whitespace-only tokens are skipped; keep their boundary on the first selectable logical word.
        const auto first =
            std::min_element(words.get() + lineStart, words.get() + wordCount,
                             [](const WordBox& a, const WordBox& b) { return a.startOffset < b.startOffset; });
        first->paragraphStart = true;
        paragraphStartPending = false;
      }
      if (wordCount != lineStart) ++rowCount;
      if (wordCount == capacity) {
        if (mode != Mode::DefinitionLookup) {
          LOG_ERR("CLIP", "Selectable word cap hit (%u); multi-page selection was truncated",
                  static_cast<unsigned>(capacity));
        }
        break;
      }
    }
    if (wordCount == capacity) break;
  }

  return true;
}

int ClipSelectionActivity::closestInRow(const uint16_t row, const int centerX) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].row != row) continue;
    const int distance = std::abs(words[i].x + words[i].width / 2 - centerX);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  return best;
}

int ClipSelectionActivity::wordAt(const int x, int y) const {
  y -= textOffset();
  constexpr int SLOP = 4;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    if (x >= word.x - SLOP && x < word.x + word.width + SLOP && y >= word.y - SLOP && y < word.y + word.height + SLOP) {
      return i;
    }
  }
  return -1;
}

int ClipSelectionActivity::dragWordAt(const int x, int y) const {
  y -= textOffset();
  int best = -1;
  Rect nearest{};
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    const Rect candidate{word.x, word.y, word.width, word.height};
    if (best < 0 || selectionGeometry::nearerWord(candidate, nearest, x, y)) {
      nearest = candidate;
      best = i;
    }
  }
  return best;
}

bool ClipSelectionActivity::selectionContains(const int x, const int y) const {
  const int offset = textOffset();
  const WordBox* previous = nullptr;
  for (int i = std::min(rangeStart, selected); i <= std::max(rangeStart, selected); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    int left = word.x;
    int right = word.x + word.width;
    if (previous && previous->row == word.row) {
      left = std::min(left, static_cast<int>(previous->x));
      right = std::max(right, previous->x + previous->width);
    }
    if (selectionGeometry::contains(Rect{left, word.y + offset, right - left, word.height}, x, y)) return true;
    previous = &word;
  }
  return false;
}

int ClipSelectionActivity::nextPageStartIndexForTouchDrag() const {
  if (!touchDragHasMoved || rangeStart < 0 || selected < rangeStart) return -1;

  const uint8_t currentPage = words[selected].pageOffset;
  for (int i = selected + 1; i < static_cast<int>(wordCount); ++i) {
    if (words[i].pageOffset > currentPage) return i;
  }
  return -1;
}

bool ClipSelectionActivity::isWithinCurrentPageEndDwellSlop(const int x, const int y) const {
  if (selected < 0 || selected >= static_cast<int>(wordCount)) return false;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  if (selectionGeometry::atBottomEdge(safe, lineHeight, x, y)) return true;
  if (selected + 1 < static_cast<int>(wordCount) && words[selected + 1].pageOffset == currentPageOffset) return false;
  const WordBox& word = words[selected];
  const int wordY = word.y + textOffset();
  return word.pageOffset == currentPageOffset && x >= word.x - TOUCH_PAGE_END_DWELL_SLOP_PX &&
         x < word.x + word.width + TOUCH_PAGE_END_DWELL_SLOP_PX && y >= wordY - TOUCH_PAGE_END_DWELL_SLOP_PX &&
         y < wordY + word.height + TOUCH_PAGE_END_DWELL_SLOP_PX;
}

void ClipSelectionActivity::moveVertical(const int direction) {
  const int targetRow = static_cast<int>(words[selected].row) + direction;
  if (targetRow < 0 || targetRow >= rowCount) return;
  const int next = closestInRow(static_cast<uint16_t>(targetRow), words[selected].x + words[selected].width / 2);
  if (next >= 0 && next != selected) {
    selectIndex(next);
  }
}

void ClipSelectionActivity::selectIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(wordCount) || index == selected) return;
  logCard();
  cardMoved = true;
  selected = index;
  currentPageOffset = words[selected].pageOffset;
  schedulePeek();
  requestUpdate();
}

// Records the word the cursor is leaving, if the reader stopped on it or opened its full entry.
void ClipSelectionActivity::logCard() {
  if (!cardLogEnabled || !peekEnabled || selected < 0 || selected >= static_cast<int>(wordCount)) return;
  const bool shown = peekWord == selected && peekDueAt == 0;
  const unsigned long stayed = shown ? millis() - peekShownAt : 0;
  if (!cardEntryOpened && stayed < CARD_LOG_MIN_MS) return;
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.freeBytes < 16 * 1024 || heap.largestBlockBytes < 8 * 1024) return;  // never risk the reader for a record
  CardLookup lookup;
  if (!buildSelectedText(selected, selected, lookup.word)) return;
  if (shown && peekFound) {
    lookup.headword = peekHead;
    lookup.meaning = peekMeaning;
    lookup.prepared = peekPrepared;
    lookup.found = true;
  }
  buildContext(selected, selected, lookup.sentence, 0, CARD_LOG_WORDS_EACH_SIDE);
  lookup.title = cardLogTitle;
  lookup.spine = cardLogSpine;
  lookup.startOffset = words[selected].startOffset;
  lookup.seconds = stayed / 1000;
  lookup.openedEntry = cardEntryOpened;
  lookup.startWord = !cardMoved;
  cardEntryOpened = false;
  if (VocabularyStore::appendCard(lookup)) LOG_DBG("CLIP", "Card lookup recorded (%lu ms)", stayed);
}

void ClipSelectionActivity::schedulePeek() {
  if (!peekEnabled) return;
  peekDueAt = millis() + PEEK_DELAY_MS;
  if (peekDueAt == 0) peekDueAt = 1;
}

namespace {

// Text between <p> and </p>, in order.
std::vector<std::string> peekParagraphs(const std::string& html) {
  std::vector<std::string> out;
  size_t at = 0;
  while ((at = html.find("<p>", at)) != std::string::npos) {
    const size_t end = html.find("</p>", at + 3);
    if (end == std::string::npos) break;
    out.emplace_back(html, at + 3, end - at - 3);
    at = end + 4;
  }
  return out;
}

// Plain text for drawText: tags dropped, the entities the exporter writes decoded.
std::string peekPlain(const std::string& html) {
  std::string out;
  bool tag = false;
  for (size_t i = 0; i < html.size(); ++i) {
    const char c = html[i];
    if (c == '<')
      tag = true;
    else if (c == '>')
      tag = false;
    else if (!tag) {
      static constexpr struct {
        const char* name;
        char value;
      } ENTITIES[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#x27;", '\''}};
      bool decoded = false;
      for (const auto& entity : ENTITIES) {
        if (html.compare(i, strlen(entity.name), entity.name) == 0) {
          out += entity.value;
          i += strlen(entity.name) - 1;
          decoded = true;
          break;
        }
      }
      if (!decoded) out += c;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  while (!out.empty() && out.front() == ' ') out.erase(0, 1);
  return out;
}

bool isSingleArabicLetter(const std::string& token) {
  return token.size() == 2 && (static_cast<uint8_t>(token[0]) & 0xFC) == 0xD8;
}

// Harakat, shadda, sukun, dagger alif and tatweel removed; hamza-carrying alifs written as bare alif.
std::string peekBare(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    const auto c = static_cast<uint8_t>(text[i]);
    if (i + 1 < text.size()) {
      const auto d = static_cast<uint8_t>(text[i + 1]);
      if (c == 0xD9 && ((d >= 0x8B && d <= 0x92) || d == 0xB0 || d == 0x80)) {
        ++i;
        continue;
      }
      if (c == 0xD8 && (d == 0xA2 || d == 0xA3 || d == 0xA5)) {
        out += "\xD8\xA7";
        ++i;
        continue;
      }
    }
    out += static_cast<char>(c);
  }
  return out;
}

// Which preposition a bare word is or carries: 1 في, 2 عن, 3 على, 4 إلى, 5 من, 6 بـ, 7 لـ; 0 none.
// `formula` also accepts dictionary formulas such as بكذا and بالشيء, which only occur in definition labels.
int prepositionClass(const std::string& word, const bool formula) {
  static constexpr const char* SUFFIXES[] = {"", "ه", "ها", "هم", "هما", "هن", "ك", "كم", "ي", "نا"};
  static constexpr struct {
    const char* base;
    int cls;
  } BASES[] = {{"في", 1}, {"عن", 2}, {"علي", 3}, {"الي", 4}, {"من", 5}, {"ب", 6}, {"ل", 7}};
  if (word == "على") return 3;
  if (word == "الى") return 4;
  for (const auto& base : BASES) {
    for (const char* suffix : SUFFIXES) {
      if (word == std::string(base.base) + suffix && !(base.cls >= 3 && base.cls <= 4 && suffix[0] == '\0'))
        return base.cls;
    }
  }
  if (word.rfind("بال", 0) == 0) return 6;
  if (word.rfind("لل", 0) == 0) return 7;
  if (formula && (word == "بكذا" || word == "بفلان")) return 6;
  if (formula && (word == "لكذا" || word == "لفلان")) return 7;
  return 0;
}

// True when a card line is a verb + preposition sense ("رغب عنه: زهد فيه") using preposition class `cls`.
bool lineUsesPreposition(const std::string& line, const int cls) {
  const size_t colon = line.find(':');
  if (colon == std::string::npos || line.rfind("<b>", 0) == 0) return false;
  const std::string label = peekBare(peekPlain(line.substr(0, colon)));
  if (label.rfind("ومن", 0) == 0 || label.rfind("او ", 0) == 0 || label.rfind("عند", 0) == 0 ||
      label.rfind("في ", 0) == 0 || label.rfind("عامية", 0) == 0)
    return false;
  size_t at = label.find(' ');  // the first word is the verb itself
  int words = 1;
  while (at != std::string::npos) {
    size_t next = label.find(' ', at + 1);
    const std::string token = label.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1);
    if (!token.empty() && prepositionClass(token, true) == cls) return true;
    if (++words > 5) return false;
    at = next;
  }
  return false;
}

}  // namespace

// Splits a card into headword, root box, main meaning and the other lines. The card's last line names its source
// (a dictionary, or our own short sharh); the peek leaves it to the full entry.
bool ClipSelectionActivity::splitPeek(const std::string& definition, std::string& main, std::string& rest) {
  auto paragraphs = peekParagraphs(definition);
  if (paragraphs.empty()) return false;
  if (paragraphs.size() > 2) {
    const std::string& last = paragraphs.back();
    if (last.find("<b>") == std::string::npos &&
        (last.find("معجم") != std::string::npos || last.find("من إعدادنا") != std::string::npos))
      paragraphs.pop_back();
  }
  // Readers take the first sense they see: when the next word is a preposition that one of the verb's lines uses,
  // that line becomes the main meaning and the general one moves down.
  // The sense may be a line of its own or one item of the «ومن معانيه: a · b» list.
  if (peekNextPrep != 0 && paragraphs.size() > 2) {
    static const std::string LIST = "ومن معانيه: ";
    static const std::string DOT = " · ";
    std::string promoted;
    for (size_t i = 2; i < paragraphs.size() && promoted.empty(); ++i) {
      std::string& line = paragraphs[i];
      if (line.rfind(LIST, 0) != 0) {
        if (lineUsesPreposition(line, peekNextPrep)) {
          promoted = std::move(line);
          paragraphs.erase(paragraphs.begin() + static_cast<long>(i));
        }
        continue;
      }
      size_t start = LIST.size();
      while (start < line.size()) {
        size_t end = line.find(DOT, start);
        if (end == std::string::npos) end = line.size();
        const std::string item = line.substr(start, end - start);
        if (lineUsesPreposition(item, peekNextPrep)) {
          promoted = item;
          // Remove the item and one separator next to it; drop the line when nothing is left.
          const size_t cutStart = start > LIST.size() ? start - DOT.size() : start;
          const size_t cutEnd = start > LIST.size() || end == line.size() ? end : end + DOT.size();
          line.erase(cutStart, cutEnd - cutStart);
          if (line.size() <= LIST.size()) paragraphs.erase(paragraphs.begin() + static_cast<long>(i));
          break;
        }
        start = end + DOT.size();
      }
    }
    if (!promoted.empty()) paragraphs.insert(paragraphs.begin() + 1, std::move(promoted));
  }
  const std::string& header = paragraphs[0];
  const size_t boldStart = header.find("<b>");
  const size_t boldEnd = header.find("</b>");
  if (boldStart != std::string::npos && boldEnd != std::string::npos && boldEnd > boldStart) {
    peekHead = peekPlain(header.substr(boldStart + 3, boldEnd - boldStart - 3));
    // After the headword: the root as spaced single letters ("ط ل ب"), then "· meta" such as اسم, فعل or عامية.
    std::string after = peekPlain(header.substr(boldEnd + 4));
    std::string root;
    std::string meta;
    size_t at = 0;
    bool inRoot = true;
    while (at < after.size()) {
      size_t next = after.find(' ', at);
      if (next == std::string::npos) next = after.size();
      const std::string token = after.substr(at, next - at);
      at = next + 1;
      if (token.empty()) continue;
      if (inRoot && isSingleArabicLetter(token)) {
        if (!root.empty()) root += ' ';
        root += token;
        continue;
      }
      inRoot = false;
      if (token == ":") continue;
      if (token == "·" && meta.empty()) continue;
      if (!meta.empty()) meta += ' ';
      meta += token;
    }
    if (!root.empty()) {
      peekBox = "الجذر: " + root + (meta.empty() ? "" : " · " + meta);
    } else {
      peekBox = meta;
    }
  } else {
    peekHead = peekPlain(header);
  }
  if (paragraphs.size() > 1) main = "<p>" + paragraphs[1] + "</p>";
  // The other lines, one per entry, separated by '\n' (laid out one by one so each gets a full-width rule).
  for (size_t i = 2; i < paragraphs.size() && i < 2 + MAX_PEEK_LINES; ++i) {
    if (i > 2) rest += '\n';
    rest += "<p>" + paragraphs[i] + "</p>";
  }
  return true;
}

// The nearest word before (-1) or after (1) this one in reading order that has Arabic letters, or -1.
int ClipSelectionActivity::neighbourInText(const int index, const int direction) const {
  if (words[index].startOffset == UINT32_MAX) return -1;
  int best = -1;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].startOffset == UINT32_MAX) continue;
    const bool beyond = direction > 0 ? words[i].startOffset > words[index].startOffset
                                      : words[i].startOffset < words[index].startOffset;
    if (!beyond) continue;
    if (best >= 0 && (direction > 0 ? words[i].startOffset >= words[best].startOffset
                                    : words[i].startOffset <= words[best].startOffset))
      continue;
    if (!bookLexicon::letters(words[i].text).empty()) best = i;
  }
  return best;
}

// Looks the cursor word up and lays its card out. Called with the render lock held.
void ClipSelectionActivity::runPeek() {
  peekDueAt = 0;
  peekWord = selected;
  const unsigned long started = millis();
  peekShownAt = started;
  peekFound = false;
  peekPrepared = false;
  peekMeaning.clear();
  peekRest.clear();
  peekMain.clear();
  peekHead.clear();
  peekBox.clear();
  if ((!peekDictReady && !peekLexicon.isOpen()) || selected < 0 || selected >= static_cast<int>(wordCount)) return;
  std::string text;
  if (!buildSelectedText(selected, selected, text) || text.empty()) return;
  std::string definition;
  std::string headword;
  Dictionary::LookupResult result = Dictionary::LookupResult::NotFound;
  Dictionary& dictionary = peekSource ? *peekSource : peekDict;
  bool prepared = false;
  if (peekLexicon.isOpen()) {
    std::string before;
    std::string after;
    const int previous = neighbourInText(selected, -1);
    const int following = neighbourInText(selected, 1);
    if (previous >= 0) buildSelectedText(previous, previous, before);
    if (following >= 0) buildSelectedText(following, following, after);
    prepared = peekLexicon.lookup(before, text, after, definition);
  }
  if (!prepared && (!peekDictReady || !dictionary.lookup(text.c_str(), definition, headword, &result))) return;
  // The word after the cursor in reading order, for verb + preposition senses.
  peekNextPrep = 0;
  if (!prepared && words[selected].endOffset != UINT32_MAX) {
    int next = -1;
    for (int i = 0; i < static_cast<int>(wordCount); ++i) {
      if (words[i].startOffset == UINT32_MAX || words[i].startOffset <= words[selected].endOffset) continue;
      if (next < 0 || words[i].startOffset < words[next].startOffset) next = i;
    }
    std::string nextText;
    if (next >= 0 && buildSelectedText(next, next, nextText)) {
      // Drop trailing punctuation (، ؛ and ASCII) so "عن،" still counts.
      for (bool trimmed = true; trimmed && !nextText.empty();) {
        trimmed = false;
        if (std::strchr(".,;:!?)\"'", nextText.back())) {
          nextText.pop_back();
          trimmed = true;
        } else if ((nextText.size() >= 2 && static_cast<uint8_t>(nextText[nextText.size() - 2]) == 0xD8 &&
                    (static_cast<uint8_t>(nextText.back()) == 0x8C || static_cast<uint8_t>(nextText.back()) == 0x9B)) ||
                   (nextText.size() >= 2 && static_cast<uint8_t>(nextText[nextText.size() - 2]) == 0xC2 &&
                    static_cast<uint8_t>(nextText.back()) == 0xBB)) {  // ، ؛ »
          nextText.resize(nextText.size() - 2);
          trimmed = true;
        }
      }
      peekNextPrep = prepositionClass(peekBare(nextText), false);
    }
  }
  std::string main;
  std::string rest;
  if (!splitPeek(definition, main, rest)) return;
  if (peekHead.empty()) peekHead = headword;
  if (cardLogEnabled) peekMeaning = peekPlain(main);
  peekPrepared = prepared;

  // The card has its own text sizes: following a large book size would leave room for the headword and little else.
  // A size the family lacks falls back to the reading font.
  const int readerFont = SETTINGS.getReaderFontId();
  const float point = SETTINGS.fontPointSize;
  auto sized = [&](const float target) {
    const int font = renderer.resolveFontVariant(readerFont, (target + 0.01f) / point);
    return font != 0 ? font : readerFont;
  };
  const float base = std::min(PEEK_MAX_POINT_SIZE, point);
  peekHeadFont = sized(base * 1.4f);
  peekMainFont = sized(base * 1.15f);
  peekRestFont = sized(base);

  // Wrapped here and drawn as plain text: the chapter layout engine needs tens of KB of free heap and a file per line.
  const int width = peekRect(false).width - 2 * UITheme::getInstance().getMetrics().contentSidePadding;
  peekMain = renderer.wrappedText(peekMainFont, peekPlain(main).c_str(), width, MAX_PEEK_MAIN_ROWS);
  for (size_t at = 0; at < rest.size();) {
    size_t end = rest.find('\n', at);
    if (end == std::string::npos) end = rest.size();
    auto lines = renderer.wrappedText(peekRestFont, peekPlain(rest.substr(at, end - at)).c_str(), width, MAX_PEEK_ROWS);
    if (!lines.empty()) peekRest.push_back(std::move(lines));
    at = end + 1;
  }
  peekFound = true;
  LOG_INF("CLIP", "Peek card laid out in %lu ms%s", millis() - started, prepared ? " (prepared)" : "");
}

bool ClipSelectionActivity::peekOnTop() const {
  if (!wordCount) return false;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const WordBox& cursor = words[selected];
  return cursor.y + textOffset() + cursor.height / 2 > safe.y + safe.height / 2;
}

Rect ClipSelectionActivity::peekRect(const bool top) const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int middle = safe.y + safe.height / 2;
  int edge = middle;
  // Move the card's edge into the gap between two text rows, so no line of the book shows cut in half.
  const int offset = wordCount ? textOffset() : 0;
  for (size_t i = 0; i < wordCount; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    edge = selectionGeometry::cardEdge(edge, middle, word.y + offset, word.height, top);
  }
  return top ? Rect{safe.x, safe.y, safe.width, edge - safe.y}
             : Rect{safe.x, edge, safe.width, safe.y + safe.height - edge};
}

void ClipSelectionActivity::drawPeek() const {
  const bool top = peekOnTop();
  const Rect card = peekRect(top);
  const int pad = UITheme::getInstance().getMetrics().contentSidePadding;
  constexpr int RULE = 3;
  renderer.fillRect(card.x, card.y, card.width, card.height, false);
  renderer.fillRect(card.x, top ? card.y + card.height - RULE : card.y, card.width, RULE, true);
  const auto clip = renderer.getClipRect();
  const int innerTop = card.y + (top ? 0 : RULE);
  const int innerBottom = card.y + card.height - (top ? RULE : 0);
  renderer.setClipRect(card.x, innerTop, card.width, innerBottom - innerTop);
  const int left = card.x + pad;
  const int right = card.x + card.width - pad;

  if (!peekFound) {
    if (peekWord >= 0 && peekDueAt == 0) {
      const char* message = peekDictReady ? tr(STR_DICT_NOT_FOUND) : tr(STR_DICT_ERROR);
      renderer.drawCenteredText(SETTINGS.getReaderFontId(), card.y + card.height / 2 - lineHeight / 2, message, true);
    }
    renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
    return;
  }

  // Header row: headword on the right (the text runs right to left), root in a rounded box on the left.
  int y = innerTop + 8;
  const int headHeight = renderer.getLineHeight(peekHeadFont);
  const int headWidth = renderer.getTextWidth(peekHeadFont, peekHead.c_str(), EpdFontFamily::BOLD);
  // By advance, not by ink: a mark reaching past its letter would push the line in from the edge.
  const auto rightAligned = [&](const int font, const std::string& text, const EpdFontFamily::Style style) {
    return right - renderer.getTextAdvanceX(font, text.c_str(), style, 0, BidiUtils::BidiBaseDir::AUTO,
                                            GfxRenderer::TextMeasureMode::Rendered);
  };
  renderer.drawText(peekHeadFont, rightAligned(peekHeadFont, peekHead, EpdFontFamily::BOLD), y, peekHead.c_str(), true,
                    EpdFontFamily::BOLD);
  if (!peekBox.empty()) {
    const int boxFont = peekRestFont;
    const int boxHeight = renderer.getLineHeight(boxFont) + 6;
    const int boxY = y + (headHeight - boxHeight) / 2;
    // Too wide next to the headword: drop the pattern, then the type, then the label, and keep the root letters.
    std::string box = peekBox;
    while (!box.empty()) {
      const int boxWidth = renderer.getTextWidth(boxFont, box.c_str()) + 24;
      if (left + boxWidth < right - headWidth - 12) {
        renderer.drawRoundedRect(left, boxY, boxWidth, boxHeight, 2, 8, true);
        renderer.drawText(boxFont, left + 12, boxY + 3, box.c_str(), true);
        break;
      }
      const size_t cut = box.rfind(" · ");
      if (cut != std::string::npos) {
        box.resize(cut);
      } else {
        const size_t label = box.find(": ");
        box.erase(0, label == std::string::npos ? box.size() : label + 2);
      }
    }
  }
  y += headHeight + 2;

  const auto drawLines = [&](const std::vector<std::string>& lines, const int font) {
    for (const auto& line : lines) {
      renderer.drawText(font, rightAligned(font, line, EpdFontFamily::REGULAR), y, line.c_str(), true);
      y += renderer.getLineHeight(font);
    }
  };
  drawLines(peekMain, peekMainFont);
  bool firstLine = true;
  for (const auto& lines : peekRest) {
    // Only whole entries: one that would run under the card's edge is left to the full entry (More).
    const int needed = static_cast<int>(lines.size()) * renderer.getLineHeight(peekRestFont);
    if (y + (firstLine ? 7 : 1) + needed > innerBottom) break;
    if (firstLine) {
      y += 3;
      renderer.drawLine(left, y, right, y, true);
      y += 4;
    } else {
      y += 1;
    }
    firstLine = false;
    drawLines(lines, peekRestFont);
  }
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
}

void ClipSelectionActivity::moveToPage(const int pageOffset) {
  if (pageOffset < 0 || pageOffset >= static_cast<int>(pageCount()) || pageOffset == currentPageOffset) return;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].pageOffset == pageOffset) {
      selectIndex(i);
      return;
    }
  }
}

bool ClipSelectionActivity::buildSelectedText(const int first, const int last, std::string& text) const {
  text.clear();
  text.reserve(CLIPPING_TEXT_MAX);
  const size_t count = last - first + 1;
  auto order = makeUniqueNoThrow<uint16_t[]>(count);
  if (!order) {
    LOG_ERR("CLIP", "OOM: selection export order");
    return false;
  }
  bool allSourcesKnown = true;
  for (size_t i = 0; i < count; ++i) {
    order[i] = static_cast<uint16_t>(first + i);
    allSourcesKnown &= words[order[i]].startOffset != UINT32_MAX && words[order[i]].endOffset != UINT32_MAX;
  }
  // Keep navigation in visual order and export in logical source order.
  if (allSourcesKnown) {
    std::sort(order.get(), order.get() + count, [this](const uint16_t a, const uint16_t b) {
      if (words[a].startOffset == words[b].startOffset) return a < b;
      return words[a].startOffset < words[b].startOffset;
    });
  }
  for (size_t i = 0; i < count; ++i) {
    const WordBox& current = words[order[i]];
    const char* word = cleanWordStart(current.text);
    char separator = '\0';
    if (i > 0) {
      const WordBox& previous = words[order[i - 1]];
      const bool sourceKnown = previous.endOffset != UINT32_MAX && current.startOffset != UINT32_MAX;
      const bool separated = sourceKnown ? current.startOffset > previous.endOffset
                                         : current.row != previous.row || current.x > previous.x + previous.width + 2;
      if (current.paragraphStart) {
        separator = '\n';
      } else if (separated) {
        separator = ' ';
      }
    }
    if (!clippingText::append(text, word, separator, CLIPPING_TEXT_MAX, current.discretionaryHyphen)) {
      return false;
    }
  }
  return true;
}

void ClipSelectionActivity::confirmSelection(const ClippingResult::Action action) {
  if (rangeStart < 0) {
    rangeStart = selected;
    requestUpdate();
    return;
  }

  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  ClippingResult result;
  result.action = action;
  const auto heap = HalMemory::getDefaultHeap();
  // reserve() aborts on OOM; leave room for the sort order and error popup too.
  const size_t requiredHeap = CLIPPING_TEXT_MAX + 1 + (last - first + 1) * sizeof(uint16_t) + 1024;
  const bool lowMemory = heap.largestBlockBytes < CLIPPING_TEXT_MAX + 1 || heap.freeBytes < requiredHeap;
  if (lowMemory || !buildSelectedText(first, last, result.text)) {
    static constexpr StrId OPTIONS[] = {StrId::STR_BACK};
    actionPopup.show(lowMemory ? StrId::STR_MEMORY_ERROR : StrId::STR_CLIPPING_TOO_LONG, OPTIONS, 1, 0, [](int) {});
    requestUpdate();
    return;
  }
  // The surrounding text is only used by Ask AI, for lookups started from the book.
  if (action == ClippingResult::Action::Lookup && mode != Mode::DefinitionLookup && AiAssist::isConfigured()) {
    buildContext(first, last, result.context);
  }
  result.startPageOffset = words[first].pageOffset;
  result.endPageOffset = words[last].pageOffset;
  result.startWordIndex = words[first].pageWordIndex;
  result.endWordIndex = words[last].pageWordIndex;
  result.wordCount = static_cast<uint16_t>(last - first + 1);
  result.cursorAtStart = selected < rangeStart;
  result.startOffset = UINT32_MAX;
  result.endOffset = 0;
  for (int i = first; i <= last; ++i) {
    if (words[i].startOffset == UINT32_MAX || words[i].endOffset == UINT32_MAX) {
      result.startOffset = result.endOffset = UINT32_MAX;
      break;
    }
    result.startOffset = std::min(result.startOffset, words[i].startOffset);
    result.endOffset = std::max(result.endOffset, words[i].endOffset);
  }
  setResult(std::move(result));
  finish();
}

namespace {

// True when a word ends a sentence: . ! ? ؟ ۔ … possibly before closing quotes.
bool endsSentence(const char* word) {
  if (!word) return false;
  size_t n = strlen(word);
  const auto* b = reinterpret_cast<const unsigned char*>(word);
  for (;;) {
    if (n == 0) return false;
    const char last = word[n - 1];
    if (last == '.' || last == '!' || last == '?') return true;
    if (last == '"' || last == '\'' || last == ')' || last == ']') {
      --n;
      continue;
    }
    if (n >= 2 && ((b[n - 2] == 0xD8 && b[n - 1] == 0x9F) || (b[n - 2] == 0xDB && b[n - 1] == 0x94)))
      return true;                                         // ؟ ۔
    if (n >= 2 && b[n - 2] == 0xC2 && b[n - 1] == 0xBB) {  // »
      n -= 2;
      continue;
    }
    if (n >= 3 && b[n - 3] == 0xE2 && b[n - 2] == 0x80) {
      if (b[n - 1] == 0xA6) return true;           // …
      if (b[n - 1] == 0x9D || b[n - 1] == 0x99) {  // ” ’
        n -= 3;
        continue;
      }
    }
    return false;
  }
}

}  // namespace

// Background text around [first, last] on the loaded pages, for Ask AI and the card log: the
// selection's sentence and extraSentences more each way, at most maxWordsEachSide words. A paragraph
// start also counts as a sentence start, so a heading or the end of the
// previous paragraph can be included. Text before the current page is not
// loaded, so the context never reaches back past it.
void ClipSelectionActivity::buildContext(const int first, const int last, std::string& out, const int extraSentences,
                                         const int maxWordsEachSide) const {
  // The context is optional: skip it rather than fail the lookup when the
  // heap cannot hold a second selection-sized buffer.
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.largestBlockBytes < CLIPPING_TEXT_MAX + 1 || heap.freeBytes < CLIPPING_TEXT_MAX + 1 + 2048) {
    out.clear();
    return;
  }
  const auto startsSentence = [this](const int i) {
    return words[i].paragraphStart || (i > 0 && endsSentence(words[i - 1].text));
  };
  int begin = first;
  int starts = 0;
  while (begin > 0 && first - begin < maxWordsEachSide) {
    if (startsSentence(begin) && ++starts > extraSentences) break;
    --begin;
  }
  int end = last;
  int ends = 0;
  while (end + 1 < static_cast<int>(wordCount) && end - last < maxWordsEachSide) {
    if ((endsSentence(words[end].text) || words[end + 1].paragraphStart) && ++ends > extraSentences) break;
    ++end;
  }
  if (!buildSelectedText(begin, end, out)) out.clear();
  out.shrink_to_fit();
}

void ClipSelectionActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

bool ClipSelectionActivity::handleHomeGesture() {
  cancel();
  return true;
}

void ClipSelectionActivity::loopButtons() {
  const uint8_t buttons = selectionInput.pollButtons(mappedInput, millis());
  if (buttons) {
    if (pendingButtonCount < pendingButtons.size()) {
      pendingButtons[pendingButtonCount++] = buttons;
    } else {
      LOG_ERR("CLIP", "Selection button queue full");
    }
  }

  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  if (peekDueAt && pendingButtonCount == 0 && static_cast<long>(millis() - peekDueAt) >= 0) {
    runPeek();
    requestUpdate();
  }
  size_t processed = 0;
  while (processed < pendingButtonCount) {
    if (handleButtons(pendingButtons[processed++])) break;
  }
  std::move(pendingButtons.begin() + processed, pendingButtons.begin() + pendingButtonCount, pendingButtons.begin());
  pendingButtonCount -= processed;
}

void ClipSelectionActivity::loop() {
  if (wordCount == 0 && !actionPopup.isActive()) {
    cancel();
    return;
  }
  if (!mappedInput.hasTouch()) {
    loopButtons();
    return;
  }

  RenderLock lock;
  if (actionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return;

  int touchX = 0;
  int touchY = 0;
  if (ignoreInitialTouch) {
    if (!mappedInput.isScreenTouchHeld(touchX, touchY)) ignoreInitialTouch = false;
    return;
  }
  if (!touchDragSelecting && mappedInput.wasScreenTapped(touchX, touchY)) {
    if (rangeStart >= 0) {
      const int action = actionAt(touchX, touchY);
      if (action >= 0) {
        confirmSelection(SELECTION_ACTIONS[firstAction() + action]);
        return;
      }
      const int first = std::min(rangeStart, selected);
      const int last = std::max(rangeStart, selected);
      const bool onStart = words[first].pageOffset == currentPageOffset &&
                           selectionGeometry::contains(handleRect(first, true), touchX, touchY);
      const bool onEnd = words[last].pageOffset == currentPageOffset &&
                         selectionGeometry::contains(handleRect(last, false), touchX, touchY);
      if (!onStart && !onEnd && !selectionContains(touchX, touchY)) cancel();
    } else {
      const int hit = wordAt(touchX, touchY);
      if (hit < 0) {
        cancel();
      } else {
        selected = rangeStart = hit;
        requestUpdate();
      }
    }
    return;
  }
  if (touchDragSelecting) {
    if (mappedInput.isScreenTouchHeld(touchX, touchY)) {
      const int deltaX = touchX - touchDragStartX;
      const int deltaY = touchY - touchDragStartY;
      touchDragHasMoved = touchDragHasMoved || deltaX >= TOUCH_DRAG_MOVEMENT_PX || deltaX <= -TOUCH_DRAG_MOVEMENT_PX ||
                          deltaY >= TOUCH_DRAG_MOVEMENT_PX || deltaY <= -TOUCH_DRAG_MOVEMENT_PX;

      const int hit = dragWordAt(touchX + dragOffsetX, touchY + dragOffsetY);
      if (hit >= 0) {
        selectIndex(hit);
      }

      // Hold at the bottom edge or on the final word to extend onto the next page.
      const int nextPageStart = nextPageStartIndexForTouchDrag();
      if (nextPageStart >= 0 && (isWithinCurrentPageEndDwellSlop(touchX, touchY) ||
                                 isWithinCurrentPageEndDwellSlop(touchX + dragOffsetX, touchY + dragOffsetY))) {
        const unsigned long now = millis();
        if (touchDragPageEndIndex != nextPageStart) {
          touchDragPageEndIndex = nextPageStart;
          touchDragPageEndHeldSince = now;
        } else if (now - touchDragPageEndHeldSince >= TOUCH_PAGE_ADVANCE_HOLD_MS) {
          touchDragPageEndIndex = -1;
          selectIndex(nextPageStart);
          dragOffsetX = dragOffsetY = 0;
        }
      } else {
        touchDragPageEndIndex = -1;
      }
      return;
    }
    touchDragSelecting = false;
    touchDragHasMoved = false;
    touchDragPageEndIndex = -1;
    requestUpdate();
    return;
  } else if (mappedInput.wasScreenTouchPressed(touchX, touchY)) {
    if (rangeStart >= 0) {
      if (actionAt(touchX, touchY) >= 0) return;
      const int first = std::min(rangeStart, selected);
      const int last = std::max(rangeStart, selected);
      for (int endpoint = 0; endpoint < 2; ++endpoint) {
        const int index = endpoint == 0 ? first : last;
        if (words[index].pageOffset != currentPageOffset) continue;
        const Rect handle = handleRect(index, endpoint == 0);
        if (touchX < handle.x || touchX >= handle.x + handle.width || touchY < handle.y ||
            touchY >= handle.y + handle.height)
          continue;
        selected = index;
        rangeStart = endpoint == 0 ? last : first;
        dragOffsetX = words[index].x + words[index].width / 2 - touchX;
        dragOffsetY = words[index].y + textOffset() + words[index].height / 2 - touchY;
        touchDragSelecting = true;
        touchDragHasMoved = false;
        touchDragStartX = touchX;
        touchDragStartY = touchY;
        touchDragPageEndIndex = -1;
        return;
      }
      return;
    }
    const int hit = wordAt(touchX, touchY);
    if (hit >= 0) {
      selected = rangeStart = hit;
      dragOffsetX = 0;
      dragOffsetY = 0;
      touchDragSelecting = true;
      touchDragHasMoved = false;
      touchDragStartX = touchX;
      touchDragStartY = touchY;
      touchDragPageEndIndex = -1;
      requestUpdate();
    }
    return;
  }

  const uint8_t buttons = Input::buttonEdges(mappedInput);
  if (buttons & (Input::INPUT_BACK | Input::INPUT_CONFIRM)) {
    handleButtons(buttons);
    return;
  }

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Left || swipe == MappedInputManager::SwipeDir::Up) {
    moveToPage(static_cast<int>(currentPageOffset) + 1);
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Right || swipe == MappedInputManager::SwipeDir::Down) {
    moveToPage(static_cast<int>(currentPageOffset) - 1);
    return;
  }

  handleButtons(buttons);
}

bool ClipSelectionActivity::handleButtons(const uint8_t buttons) {
  if (actionPopup.handleButtons(buttons & Input::INPUT_PREVIOUS, buttons & Input::INPUT_NEXT,
                                buttons & Input::INPUT_CONFIRM, buttons & Input::INPUT_BACK,
                                [this] { requestUpdate(); }))
    return true;

  if (buttons & Input::INPUT_BACK) {
    if (rangeStart >= 0 && mode != Mode::DefinitionLookup) {
      rangeStart = -1;
      requestUpdate();
    } else {
      cancel();
    }
    return true;
  }

  if (buttons & Input::INPUT_CONFIRM) {
    if (peekEnabled) cardEntryOpened = true;
    if (peekEnabled) rangeStart = selected;  // the peek has no separate Select step: Confirm opens the full entry
    confirmSelection(isLookup() ? ClippingResult::Action::Lookup : ClippingResult::Action::Clip);
    return true;
  }

  const int next =
      selectionGeometry::horizontalIndex(selected, static_cast<int>(wordCount), buttons & Input::INPUT_LEFT,
                                         buttons & Input::INPUT_RIGHT, words[selected].isRtl);
  if (next != selected) {
    selectIndex(next);
  } else if (buttons & Input::INPUT_UP) {
    moveVertical(-1);
  } else if (buttons & Input::INPUT_DOWN) {
    moveVertical(1);
  }
  return false;
}

Rect ClipSelectionActivity::handleRect(const int index, const bool start) const {
  const WordBox& word = words[index];
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int size = std::max(24, UITheme::getInstance().getMetrics().verticalSpacing * 2);
  const bool left = start != word.isRtl;
  const int edge = left ? word.x : word.x + word.width;
  return Rect{std::clamp(edge - (left ? size : 0), safe.x, safe.x + safe.width - size),
              std::clamp(word.y + textOffset() + word.height, safe.y, safe.y + safe.height - size), size, size};
}

int ClipSelectionActivity::selectionTop() const {
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  int top = renderer.getScreenHeight();
  for (int i = first; i <= last; ++i) {
    if (words[i].pageOffset == currentPageOffset) top = std::min(top, static_cast<int>(words[i].y));
  }
  return top;
}

int ClipSelectionActivity::actionAt(const int x, const int y) const {
  return selectionGeometry::actionAt(actionRect(), UITheme::getInstance().getMetrics().menuSpacing, x, y,
                                     actionCount());
}

Rect ClipSelectionActivity::actionRect() const {
  Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const auto& metrics = UITheme::getInstance().getMetrics();
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int rightEdge = std::min(safe.x + safe.width, renderer.getScreenWidth() - right);
  const int bottomEdge = std::min(safe.y + safe.height, renderer.getScreenHeight() - bottom);
  safe.x = std::max(safe.x, left);
  safe.y = std::max(safe.y, top) + std::max(metrics.topPadding, metrics.verticalSpacing);
  safe.width = rightEdge - safe.x;
  safe.height = bottomEdge - safe.y;
  const int font = uiScaleSpec().smallFontId;
  const int labelWidth =
      std::max({renderer.getTextWidth(font, tr(STR_LOOKUP)), renderer.getTextWidth(font, tr(STR_CLIP)),
                renderer.getTextWidth(font, tr(STR_BOOKMARK_OPTION))});
  const int padding = metrics.menuSpacing;
  const int count = actionCount();
  const int width = std::min(safe.width, count * (labelWidth + padding * 2) + padding * (count + 1));
  const int lines = labelWidth > (width - padding * (count + 1)) / count ? 2 : 1;
  const int height = std::max(36, renderer.getLineHeight(font) * lines + padding * 2);
  int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  while (first < last && words[first].pageOffset < currentPageOffset) ++first;
  return selectionGeometry::actions(safe, selectionTop(), height + padding * 2, metrics.verticalSpacing, width,
                                    words[first].x - padding);
}

int ClipSelectionActivity::textOffset() const {
  if (!mappedInput.hasTouch() && wordCount) {
    const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    const WordBox& cursor = words[selected];
    return selectionGeometry::keepVisible(cursor.y, cursor.height, safe.y, safe.height);
  }
  return 0;
}

int ClipSelectionActivity::textXOffset() const {
  if (mappedInput.hasTouch() || !wordCount) return 0;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const WordBox& cursor = words[selected];
  return selectionGeometry::keepVisible(cursor.x, cursor.width, safe.x, safe.width);
}

void ClipSelectionActivity::ditherGapBetween(const WordBox& a, const WordBox& b, const int offsetX,
                                             const int offset) const {
  if (a.row != b.row || a.pageOffset != b.pageOffset) return;
  const int leftRight = std::min(a.x + a.width, b.x + b.width);
  const int rightLeft = std::max(a.x, b.x);
  if (leftRight < rightLeft) {
    renderer.fillRectDither(leftRight + offsetX, a.y + offset, rightLeft - leftRight, a.height, Color::LightGray,
                            GfxRenderer::DitherMode::PreserveInk);
  }
}

bool ClipSelectionActivity::renderIncremental() {
  if (actionPopup.isActive() || mappedInput.hasTouch()) return false;
  if (lastRenderedPageOffset < 0 || lastRenderedPageOffset != currentPageOffset) return false;
  const int offset = textOffset();
  const int offsetX = textXOffset();
  if (offset != lastRenderedTextOffset || offsetX != lastRenderedTextXOffset) return false;
  if (lastRenderedSelected < 0 || lastRenderedSelected >= static_cast<int>(wordCount)) return false;
  if (selected < 0 || selected >= static_cast<int>(wordCount)) return false;
  const bool startingRange = lastRenderedRangeStart < 0 && rangeStart == selected && selected == lastRenderedSelected;
  if (rangeStart != lastRenderedRangeStart && !startingRange) return false;
  if (peekEnabled && (peekWord != peekRenderedWord || peekOnTop() != peekRenderedTop)) return false;
  if (selected == lastRenderedSelected && rangeStart == lastRenderedRangeStart) return true;

  const int firstOld =
      lastRenderedRangeStart < 0 ? lastRenderedSelected : std::min(lastRenderedRangeStart, lastRenderedSelected);
  const int lastOld =
      lastRenderedRangeStart < 0 ? lastRenderedSelected : std::max(lastRenderedRangeStart, lastRenderedSelected);
  const int firstNew = rangeStart < 0 ? selected : std::min(rangeStart, selected);
  const int lastNew = rangeStart < 0 ? selected : std::max(rangeStart, selected);
  if (words[firstOld].pageOffset != currentPageOffset || words[lastOld].pageOffset != currentPageOffset ||
      words[firstNew].pageOffset != currentPageOffset || words[lastNew].pageOffset != currentPageOffset)
    return false;

  const auto& page = pageAt(currentPageOffset);
  // Cached images bypass the logical clip; their polarity restoration needs a full repaint.
  if (selected != lastRenderedSelected && page.hasImages()) return false;
  int left = INT_MAX, top = INT_MAX, right = INT_MIN, bottom = INT_MIN;
  if (selected != lastRenderedSelected) {
    for (int i = 0; i < static_cast<int>(wordCount); ++i) {
      const auto& word = words[i];
      if (word.pageOffset != currentPageOffset) continue;
      const bool wasSelected = i >= firstOld && i <= lastOld;
      const bool isSelected = i >= firstNew && i <= lastNew;
      if (i != selected && i != lastRenderedSelected && wasSelected == isSelected) continue;
      // Include the adjacent gaps; shrinking a range must remove their highlight too.
      for (int j = std::max(0, i - 1); j <= std::min(static_cast<int>(wordCount) - 1, i + 1); ++j) {
        const auto& neighbor = words[j];
        if (neighbor.pageOffset != currentPageOffset || neighbor.row != word.row) continue;
        left = std::min(left, neighbor.x + offsetX);
        top = std::min(top, neighbor.y + offset);
        right = std::max(right, neighbor.x + offsetX + neighbor.width);
        bottom = std::max(bottom, neighbor.y + offset + neighbor.height);
      }
    }
  }
  // The focus outline sits 3 px outside the word box (drawSelection): repaint that margin too, or moving away
  // leaves pieces of the old outline behind.
  const int outline = UITheme::getInstance().getMetrics().wordFocusBorder + 4;
  left -= outline;
  top -= outline;
  right += outline;
  bottom += outline;
  const auto clip = renderer.getClipRect();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  if (peekEnabled) {  // never paint page text over the card
    const Rect card = peekRect(peekRenderedTop);
    if (peekRenderedTop)
      top = std::max(top, card.y + card.height);
    else
      bottom = std::min(bottom, card.y);
  }
  left = std::max({left, clip[0], safe.x});
  top = std::max({top, clip[1], safe.y});
  right = std::min({right, clip[0] + clip[2], safe.x + safe.width});
  bottom = std::min({bottom, clip[1] + clip[3], safe.y + safe.height});
  if (left < right && top < bottom) {
    renderer.setClipRect(left, top, right - left, bottom - top);
    auto scope = renderer.getFontCacheManager()->createPrewarmScope();
    page.render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
    scope.endScanAndPrewarm();
    renderer.fillRect(left, top, right - left, bottom - top, false);
    page.render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
    drawSelection();
    renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
  }
  const auto labels = mappedInput.mapLabels(tr(STR_BACK),
                                            peekEnabled      ? tr(STR_MORE)
                                            : rangeStart < 0 ? tr(STR_SELECT)
                                                             : (isLookup() ? tr(STR_LOOKUP) : tr(STR_DONE)),
                                            tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  lastRenderedSelected = selected;
  lastRenderedRangeStart = rangeStart;
  return true;
}

void ClipSelectionActivity::drawSelection() const {
  const int offset = textOffset();
  const int offsetX = textXOffset();
  const int first = rangeStart < 0 ? selected : std::min(rangeStart, selected);
  const int last = rangeStart < 0 ? selected : std::max(rangeStart, selected);
  const WordBox* previous = nullptr;
  for (int i = first; i <= last; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    if (previous) ditherGapBetween(*previous, word, offsetX, offset);
    renderer.fillRectDither(word.x + offsetX, word.y + offset, word.width, word.height, Color::LightGray,
                            GfxRenderer::DitherMode::PreserveInk);
    if (const int border = UITheme::getInstance().getMetrics().wordFocusBorder; border > 0 && rangeStart < 0) {
      renderer.drawRoundedRect(word.x + offsetX - 3, word.y + offset - 3, word.width + 6, word.height + 6, border, 8,
                               true);
    }
    previous = &word;
  }
  if (rangeStart >= 0 && mappedInput.hasTouch()) {
    if (words[first].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(first, true), !words[first].isRtl);
    if (words[last].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(last, false), words[last].isRtl);
    if (!touchDragSelecting) GUI.drawSelectionActions(renderer, actionRect(), actionCount(), firstAction());
  } else {
    const WordBox& cursor = words[selected];
    renderer.drawRect(cursor.x + offsetX, cursor.y + offset, cursor.width, cursor.height, true);
  }
}

void ClipSelectionActivity::render(RenderLock&&) {
  if (actionPopup.processRender(renderer, mappedInput)) {
    lastRenderedPageOffset = -1;
    return;
  }

  if (renderIncremental()) {
    return;
  }

  const int offset = textOffset();
  const int offsetX = textXOffset();
  renderer.clearScreen();
  const auto clip = renderer.getClipRect();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  renderer.setClipRect(safe.x, safe.y, safe.width, safe.height);
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  pageAt(currentPageOffset).render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
  scope.endScanAndPrewarm();
  pageAt(currentPageOffset).render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
  if (wordCount != 0) drawSelection();
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
  if (peekEnabled) drawPeek();

  const auto labels = mappedInput.mapLabels(tr(STR_BACK),
                                            peekEnabled      ? tr(STR_MORE)
                                            : rangeStart < 0 ? tr(STR_SELECT)
                                                             : (isLookup() ? tr(STR_LOOKUP) : tr(STR_DONE)),
                                            tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (peekEnabled && lastRenderedPageOffset >= 0) {
    // Card changes repaint half the screen: clear e-ink ghosting as often as the reader does on page turns.
    if (peekUntilFullRefresh == 0) peekUntilFullRefresh = SETTINGS.getRefreshFrequency();
    ReaderUtils::displayWithRefreshCycle(renderer, peekUntilFullRefresh);
  } else {
    renderer.displayBuffer();
  }
  peekRenderedWord = peekWord;
  peekRenderedTop = peekEnabled && peekOnTop();

  lastRenderedPageOffset = currentPageOffset;
  lastRenderedTextOffset = offset;
  lastRenderedTextXOffset = offsetX;
  lastRenderedRangeStart = rangeStart;
  lastRenderedSelected = selected;
}
