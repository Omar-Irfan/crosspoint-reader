#include "DictionaryDefinitionActivity.h"

#include <BidiUtils.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TxtToHtml.h>
#include <Utf8.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <utility>

#include "CrossPointSettings.h"
#include "HapticFeedback.h"
#include "ReaderUtils.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UITheme.h"
#include "util/ArabicBreakdown.h"
#include "util/DictHtmlPages.h"
#include "util/DictionaryFont.h"
#include "util/DictionaryGloss.h"
#include "util/EntryLayout.h"
#include "util/HtmlToPlainText.h"
#include "util/StringUtils.h"

namespace {

// Longest measurable/drawable span. Wrapped lines stay under the screen width
// (far below this); only pathological unbreakable tokens are split at this cap.
constexpr size_t MAX_LINE_BYTES = 191;
// A blank line only separates two meanings: a fraction of a line is enough.
constexpr int BLANK_LINE_DIVISOR = 4;
constexpr size_t HEAP_HEADROOM = 8 * 1024;
// Ways a word may split shown on its definition (بسم: بَسَمَ, or بِ + سم).
constexpr size_t BREAKDOWN_READINGS = 2;
constexpr unsigned long MESSAGE_DURATION_MS = 1500;

// Styled-path ceiling: the laid-out Pages keep the whole definition resident
// (TextBlock arenas ≈ text + ~7 bytes/word plus per-line objects), roughly
// doubling the string's footprint while this activity is stacked over the
// reader and word-select. Bigger definitions take the span-based plain-text
// path, which holds no per-page copies.
constexpr size_t MAX_STYLED_HTML_BYTES = 16 * 1024;

}  // namespace

namespace {

void appendParagraph(std::string& html, const std::string_view text) {
  html += "<p>";
  TxtToHtml::appendEscapedHtml(html, text);
  html += "</p>";
}

}  // namespace

void DictionaryDefinitionActivity::onEnter() {
  Activity::onEnter();
  initialLayoutFailed = !prepareDefinition(content);
  if (initialLayoutFailed) {
    content.lines.clear();
    showMessage(StrId::STR_DICT_LOW_MEMORY);
  }
  requestUpdate();
}

bool DictionaryDefinitionActivity::prepareDefinition(Definition& next) {
  std::replace(next.text.begin(), next.text.end(), '\0', '\n');
  if (htmlDefinition && layoutEntryPages(next)) return true;
  if (htmlDefinition) next.text = entryLayout::withoutEnglish(std::move(next.text));
  if (htmlDefinition && next.text.size() <= MAX_STYLED_HTML_BYTES && layoutHtmlPages(next)) return true;
  if (htmlDefinition) {
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseSdFontCaches();
    next.text = htmlToPlainText(std::move(next.text), DICTIONARY_PLAIN_HEADWORD_MARKER);
  }
  return wrapText(next);
}

void DictionaryDefinitionActivity::onExit() {
  Activity::onExit();
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->releaseSdFontCaches();
  }
}

DictionaryDefinitionActivity::BodyArea DictionaryDefinitionActivity::bodyArea() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto orientation = renderer.getOrientation();
  const bool isLandscape = orientation == GfxRenderer::Orientation::LandscapeClockwise ||
                           orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = isLandscape ? metrics.sideButtonHintsWidth : 0;
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int contentLeft =
      std::max(left, orientation == GfxRenderer::Orientation::LandscapeClockwise ? hintGutterWidth : 0);
  const int contentRight =
      std::max(right, orientation == GfxRenderer::Orientation::LandscapeCounterClockwise ? hintGutterWidth : 0);
  const int x = contentLeft + metrics.contentSidePadding;
  const int y = std::max(top, isInverted ? metrics.buttonHintsHeight : 0) + metrics.topPadding + metrics.headerHeight +
                metrics.verticalSpacing;
  const int bottomArea = std::max(bottom, metrics.buttonHintsHeight) + metrics.verticalSpacing;
  return {x, y, renderer.getScreenWidth() - contentLeft - contentRight - 2 * metrics.contentSidePadding,
          renderer.getScreenHeight() - y - bottomArea};
}

// Entries of the Arabic lexicon have a fixed shape, so they get their own compact layout.
bool DictionaryDefinitionActivity::layoutEntryPages(Definition& next) {
  if (!entryLayout::matches(next.text)) return false;
  const BodyArea body = bodyArea();
  if (!entryLayout::build(renderer, next.text, entryLayout::fonts(renderer), {body.width, body.height, false},
                          next.pages)) {
    return false;
  }
  std::string{}.swap(next.text);
  next.totalPages = static_cast<int>(next.pages.size());
  next.currentPage = 0;
  return true;
}

// Styled path: lay the HTML definition out through the EPUB chapter parser
// into reader-identical Pages. Frees `definition` on success (the page arenas
// own the text); any failure leaves state untouched for the plain-text path.
bool DictionaryDefinitionActivity::layoutHtmlPages(Definition& next) {
  auto& definition = next.text;
  auto& pages = next.pages;
  const BodyArea body = bodyArea();
  if (body.width <= 0 || body.height <= 0) {
    LOG_ERR("DHTML", "Invalid definition viewport: %dx%d", body.width, body.height);
    return false;
  }
  if (!buildDictionaryHtmlPages(renderer, definition, static_cast<uint16_t>(body.width),
                                static_cast<uint16_t>(body.height), pages)) {
    return false;
  }
  definition.clear();
  definition.shrink_to_fit();
  next.totalPages = static_cast<int>(pages.size());
  next.currentPage = 0;
  return true;
}

int DictionaryDefinitionActivity::measureSpan(const int fontId, const char* text, size_t len,
                                              const EpdFontFamily::Style family) const {
  char buf[MAX_LINE_BYTES + 1];
  len = std::min(len, MAX_LINE_BYTES);
  memcpy(buf, text, len);
  buf[len] = '\0';
  return renderer.getTextAdvanceX(fontId, buf, family);
}

bool DictionaryDefinitionActivity::reserveLines(Definition& next, const size_t count) {
  if (next.lines.capacity() >= count) return true;
  const size_t bytes = count * sizeof(Line);
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.largestBlockBytes < bytes || heap.freeBytes < bytes + HEAP_HEADROOM) {
    LOG_ERR("DICT", "Low heap for wrapped lines (%u bytes)", static_cast<unsigned>(bytes));
    return false;
  }
  next.lines.reserve(count);
  return true;
}

bool DictionaryDefinitionActivity::prepareFont(std::string& definition, const int fontId) {
  if (!renderer.isSdCardFont(fontId)) return true;
  const bool hasRtl =
      std::any_of(definition.begin(), definition.end(), [](unsigned char c) { return c >= 0xD6 && c <= 0xDB; });
  if (!hasRtl) {
    renderer.ensureSdCardFontReady(fontId, definition.c_str(), 0x03 /* REGULAR + BOLD */);
  } else {
    // Font preparation builds shaped RTL text; bound it to the measured span size.
    for (size_t start = 0; start < definition.size();) {
      if (HalMemory::getDefaultHeap().largestBlockBytes < HEAP_HEADROOM) {
        LOG_ERR("DICT", "Low heap for definition font preparation");
        return false;
      }
      size_t end = std::min(start + MAX_LINE_BYTES, definition.size());
      while (end > start + 1 && end < definition.size() && (definition[end] & 0xC0) == 0x80) end--;
      const char saved = definition[end];
      definition[end] = '\0';
      renderer.ensureSdCardFontReady(fontId, definition.c_str() + start, 0x03 /* REGULAR + BOLD */);
      definition[end] = saved;
      start = end;
    }
  }
  if (HalMemory::getDefaultHeap().largestBlockBytes < HEAP_HEADROOM) {
    LOG_ERR("DICT", "Low heap after definition font preparation");
    return false;
  }
  return true;
}

bool DictionaryDefinitionActivity::wrapText(Definition& next) {
  auto& definition = next.text;
  auto& lines = next.lines;
  lines.clear();
  if (!reserveLines(next, definition.size() / 32 + 8)) return false;

  const int fontId = dictionaryfont::fontId(renderer);
  if (!prepareFont(definition, fontId)) return false;

  const BodyArea body = bodyArea();
  const int maxWidth = body.width;
  const int spaceWidth = renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR);
  const int lineHeight = renderer.getLineHeight(fontId);

  const char* text = definition.c_str();
  const uint32_t n = static_cast<uint32_t>(definition.size());
  uint32_t lineStart = 0;
  uint32_t lineEnd = 0;  // one past the last token byte on the current line
  int lineWidth = 0;
  bool lineBold = false;

  const auto flushLine = [&](uint32_t nextStart) {
    if (lines.size() == lines.capacity() && !reserveLines(next, lines.capacity() * 2)) return false;
    lines.push_back({lineStart, static_cast<uint16_t>(lineEnd - lineStart), 0, lineBold});
    lineStart = nextStart;
    lineEnd = nextStart;
    lineWidth = 0;
    lineBold = false;
    return true;
  };

  uint32_t i = 0;
  while (i < n) {
    // A marker at the start of a line makes that whole line bold. It stands
    // for a <h2> in the HTML path, and for a synonym's headword label in the
    // plain-text path.
    if (lineEnd == lineStart && i == lineStart && text[i] == DICTIONARY_PLAIN_HEADWORD_MARKER) {
      lineStart = ++i;
      lineEnd = lineStart;
      lineBold = true;
      continue;
    }
    const char c = text[i];
    if (c == '\n' || c == '\0') {
      if (!flushLine(i + 1)) return false;
      i++;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r') {
      i++;
      continue;
    }

    // Token: run of non-whitespace bytes, capped at the measure buffer.
    const uint32_t tokenStart = i;
    while (i < n && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n' && text[i] != '\0' &&
           i - tokenStart < MAX_LINE_BYTES) {
      i++;
    }
    // If the byte cap cut the token mid-UTF-8-sequence, back off to the last
    // complete codepoint so measure/draw never see a partial sequence. A
    // natural stop lands on whitespace or the terminating NUL, never on a
    // continuation byte, so this is a no-op there.
    while (i - tokenStart > 1 && (text[i] & 0xC0) == 0x80) i--;
    const uint32_t tokenLen = i - tokenStart;
    const int tokenWidth =
        measureSpan(fontId, text + tokenStart, tokenLen, lineBold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);

    if (lineEnd == lineStart) {
      lineStart = tokenStart;
      lineEnd = tokenStart + tokenLen;
      lineWidth = tokenWidth;
    } else if (lineWidth + spaceWidth + tokenWidth <= maxWidth &&
               tokenStart + tokenLen - lineStart <= UINT16_MAX) {  // span len must fit Line::len
      lineEnd = tokenStart + tokenLen;
      lineWidth += spaceWidth + tokenWidth;
    } else {
      if (!flushLine(tokenStart)) return false;
      lineEnd = tokenStart + tokenLen;
      lineWidth = tokenWidth;
    }

    // An unbreakable token wider than the screen is now alone on the line
    // (any previous content was flushed above): split it at the widest
    // fitting UTF-8 boundary and carry the remainder forward.
    while (lineWidth > maxWidth && lineEnd - lineStart > 1) {
      const uint32_t len = lineEnd - lineStart;
      uint32_t lastFit = 0;
      for (uint32_t f = 1; f <= len; f++) {
        if (f == len || (text[lineStart + f] & 0xC0) != 0x80) {  // codepoint boundary
          if (measureSpan(fontId, text + lineStart, f, lineBold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR) >
              maxWidth)
            break;
          lastFit = f;
        }
      }
      if (lastFit == 0) {
        // Even a single over-wide glyph must make progress; consume its whole
        // UTF-8 sequence rather than splitting it into invalid fragments.
        lastFit = 1;
        while (lastFit < len && (text[lineStart + lastFit] & 0xC0) == 0x80) lastFit++;
      }
      const uint32_t rest = lineStart + lastFit;
      lineEnd = rest;
      if (!flushLine(rest)) return false;
      lineEnd = rest + (len - lastFit);
      lineWidth = measureSpan(fontId, text + lineStart, lineEnd - lineStart,
                              lineBold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    }
  }
  if (lineEnd > lineStart && !flushLine(n)) return false;

  // Trim trailing blank lines so the last page is not empty padding.
  while (!lines.empty() && lines.back().len == 0) lines.pop_back();

  // Place the lines and split them into pages.
  next.pageStarts.assign(1, 0);
  int y = 0;
  for (size_t row = 0; row < lines.size(); ++row) {
    if (lines[row].len == 0) {
      if (y > 0) y += lineHeight / BLANK_LINE_DIVISOR;
      continue;
    }
    if (y > 0 && y + lineHeight > body.height) {
      next.pageStarts.push_back(static_cast<uint32_t>(row));
      y = 0;
    }
    lines[row].y = static_cast<uint16_t>(y);
    y += lineHeight;
  }
  next.totalPages = static_cast<int>(next.pageStarts.size());
  next.currentPage = 0;
  return true;
}

// A phrase that is not an entry is glossed word by word. Only one definition
// is held at a time (each is reduced to a short snippet before the next
// lookup), so the peak is one lookup plus the gloss text: at most MAX_WORDS
// snippets of MAX_SNIPPET_BYTES.
bool DictionaryDefinitionActivity::buildGloss(Dictionary& dictionary, const std::string& phrase, const bool html,
                                              std::string& out, Dictionary::LookupResult& result) {
  std::vector<std::string> words;
  DictionaryGloss::splitWords(phrase, words);
  if (words.size() < 2) return false;
  out.clear();
  const size_t reserveBytes = words.size() * (DictionaryGloss::MAX_SNIPPET_BYTES + 64);
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.freeBytes < reserveBytes + HEAP_HEADROOM || heap.largestBlockBytes < reserveBytes) {
    result = Dictionary::LookupResult::LowMemory;
    return false;
  }
  out.reserve(reserveBytes);
  // A heading per word, then its snippet: bold paragraphs in HTML, marker lines in plain text.
  const auto openHeading = [&] { out += html ? "<p><b>" : std::string(1, DICTIONARY_PLAIN_HEADWORD_MARKER); };
  const auto closeHeading = [&] { out += html ? "</b></p>" : "\n"; };
  const auto append = [&](const std::string_view text) {
    if (html) {
      TxtToHtml::appendEscapedHtml(out, text);
    } else {
      out += text;
    }
  };
  int glossed = 0;
  for (const auto& word : words) {
    std::string definition;
    std::string headword;
    auto wordResult = Dictionary::LookupResult::NotFound;
    const std::string cleaned = Dictionary::cleanWord(word.c_str());
    openHeading();
    append(cleaned);
    const bool wordFound = dictionary.lookup(word.c_str(), definition, headword, &wordResult);
    definition = entryLayout::withoutEnglish(std::move(definition));
    if (!wordFound) {
      if (wordResult == Dictionary::LookupResult::LowMemory) {
        result = wordResult;  // report low memory, not "Not found"
        out.clear();
        return false;
      }
      append(" \xE2\x80\x94");  // em dash: in every reader font, unlike an arrow
      closeHeading();
      continue;
    }
    ++glossed;
    if (headword != cleaned) {
      append(" \xE2\x80\x94 ");
      append(headword);
    }
    const auto readings = ArabicBreakdown::analyze(cleaned, 1);
    const std::string stem = readings.empty() ? std::string{} : readings.front().stem;
    if (!readings.empty()) append(ArabicBreakdown::rootSuffix(readings.front()));
    closeHeading();
    const std::string plain = dictionary.definitionsAreHtml()
                                  ? htmlToPlainText(std::move(definition), DICTIONARY_PLAIN_HEADWORD_MARKER)
                                  : std::move(definition);
    std::string source;
    const std::string snippet = DictionaryGloss::snippet(plain, DICTIONARY_PLAIN_HEADWORD_MARKER, &source, stem);
    if (snippet.empty()) continue;
    if (html) out += "<p>";
    if (!source.empty()) {  // which dictionary of a merged set the meaning came from
      append("[");
      append(source);
      append("] ");
    }
    append(snippet);
    out += html ? "</p>" : "\n";
  }
  if (glossed == 0) {
    out.clear();
    result = Dictionary::LookupResult::NotFound;
    return false;
  }
  result = Dictionary::LookupResult::Found;
  return true;
}

// Puts what was selected (when the entry shown is another form of it, or a
// phrase) and the word's breakdown above the definition. Skipped when the
// heap cannot hold the combined text next to the current one.
void DictionaryDefinitionActivity::prependLookupHeader(const char* query, const std::string& headword, const bool html,
                                                       std::string& text) {
  const std::string selected = Dictionary::cleanWord(query);
  std::vector<std::string> lines;
  if (StringUtils::asciiCaseCmp(selected.c_str(), headword.c_str()) != 0 || selected.find(' ') != std::string::npos) {
    lines.push_back(selected);
  }
  for (const auto& reading : ArabicBreakdown::analyze(selected, BREAKDOWN_READINGS)) {
    lines.push_back(ArabicBreakdown::line(reading));
  }
  if (lines.empty()) return;

  std::string header;
  for (size_t i = 0; i < lines.size(); ++i) {
    const bool bold = i == 0 && lines[0] == selected;
    if (html) {
      header += bold ? "<p><b>" : "<p>";
      TxtToHtml::appendEscapedHtml(header, lines[i]);
      header += bold ? "</b></p>" : "</p>";
    } else {
      if (bold) header += DICTIONARY_PLAIN_HEADWORD_MARKER;
      header += lines[i];
      header += '\n';
    }
  }
  if (!html) header += '\n';
  // One exact allocation (an insert could double the string's capacity).
  const size_t combinedBytes = header.size() + text.size();
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.largestBlockBytes < combinedBytes + HEAP_HEADROOM) return;
  header.reserve(combinedBytes);
  header += text;
  text.swap(header);
}

bool DictionaryDefinitionActivity::lookupOrGloss(Dictionary& dictionary, const char* word, const bool html,
                                                 std::string& text, std::string& headword,
                                                 Dictionary::LookupResult& result, bool* glossed) {
  if (glossed) *glossed = false;
  if (dictionary.lookup(word, text, headword, &result)) {
    // A lexicon entry names its own headword and root, and has its own layout.
    if (!html || !entryLayout::matches(text)) prependLookupHeader(word, headword, html, text);
    return true;
  }
  if (result != Dictionary::LookupResult::NotFound || !buildGloss(dictionary, word, html, text, result)) return false;
  headword = word;
  prependLookupHeader(word, headword, html, text);
  if (glossed) *glossed = true;
  return true;
}

void DictionaryDefinitionActivity::showMessage(const StrId nextMessage) {
  message = nextMessage;
  messageTime = millis();
  messageVisible = true;
  requestUpdate();
}

void DictionaryDefinitionActivity::loop() {
  if (initialLayoutFailed) {
    if (millis() - messageTime >= MESSAGE_DURATION_MS) finish();
    return;
  }
  const int totalPages = content.totalPages;
  int sx = 0;
  int sy = 0;
  const bool longPress = fromBook && mappedInput.wasScreenLongPress(sx, sy);
  const bool headerLongPress = longPress && HeaderBackTapTarget::containsUnpadded(sx, sy);
  if (headerLongPress || mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (fromBook && (headerLongPress || mappedInput.getHeldTime() >= ReaderUtils::GO_BACK_OR_HOME_MS)) {
      ActivityResult result;
      result.isCancelled = true;
      setResult(std::move(result));
    }
    finish();
    return;
  }

  // Page navigation must keep polling input while the render task refreshes the display.
  auto currentPage = std::atomic_ref(content.currentPage);
  // Definitions have no reader menu, so center taps remain page turns.
  const auto touch = ReaderUtils::detectTouchPageTurn(renderer, mappedInput, false, /*reserveReaderMenuTap=*/false);
  if (touch.prev || touch.next) {
    const bool canTurn = touch.prev ? currentPage > 0 : currentPage + 1 < totalPages;
    if (canTurn) {
      haptic_feedback::touchAction();
      if (touch.prev)
        currentPage--;
      else
        currentPage++;
      requestUpdate();
    }
    return;
  }

  // Page buttons follow the side-button layout; front buttons use the reader's orientation mapping.
  const auto frontButtons = ReaderUtils::getFrontPageTurnButtons(mappedInput);
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::PageForward, frontButtons.next},
                                       [this, &currentPage] {
                                         if (currentPage + 1 < content.totalPages) {
                                           currentPage++;
                                           requestUpdate();
                                         }
                                       });

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::PageBack, frontButtons.previous},
                                       [this, &currentPage] {
                                         if (currentPage > 0) {
                                           currentPage--;
                                           requestUpdate();
                                         }
                                       });
}

// Draws the current page: a styled Page when the HTML layout succeeded,
// otherwise the wrapped line spans (copied into a stack buffer for NUL
// termination). Called twice per render: once in font-cache scan mode, once
// for the real paint.
void DictionaryDefinitionActivity::drawBody(const int fontId, const int x, const int startY,
                                            const int currentPage) const {
  const auto& pages = content.pages;
  const auto& lines = content.lines;
  const auto& definition = content.text;
  if (!pages.empty()) {
    pages[currentPage]->render(renderer, fontId, x, startY);
    return;
  }
  const int width = bodyArea().width;
  char buf[MAX_LINE_BYTES + 1];
  const auto [firstLine, lastLine] = content.pageLines(currentPage);
  for (int i = firstLine; i < lastLine; i++) {
    if (lines[i].len == 0) continue;
    const size_t len = utf8SafeTruncateBuffer(definition.c_str() + lines[i].start,
                                              std::min(static_cast<size_t>(lines[i].len), MAX_LINE_BYTES));
    memcpy(buf, definition.c_str() + lines[i].start, len);
    buf[len] = '\0';
    const auto style = lines[i].bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    // Arabic starts at the right margin. Same measure as the word picker, so its boxes sit on the text.
    const bool rtl = BidiUtils::detectParagraphLevel(buf) == 1;
    const int lineX = rtl ? x + std::max(0, width - renderer.getTextAdvanceX(fontId, buf, style)) : x;
    renderer.drawText(fontId, lineX, startY + lines[i].y, buf, true, style);
  }
}

void DictionaryDefinitionActivity::render(RenderLock&&) {
  const int currentPage = std::atomic_ref(content.currentPage).load();
  const int totalPages = content.totalPages;
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? metrics.sideButtonHintsWidth : 0;
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;
  const int contentWidth = renderer.getScreenWidth() - hintGutterWidth;
  const int contentY = isInverted ? metrics.buttonHintsHeight : 0;

  char counter[32] = {};
  if (totalPages > 1) {
    snprintf(counter, sizeof(counter), "%d/%d", currentPage + 1, totalPages);
  }
  GUI.drawHeader(renderer, Rect{contentX, contentY + metrics.topPadding, contentWidth, metrics.headerHeight},
                 content.headword.c_str(), counter[0] ? counter : nullptr);

  // Body: two-pass draw inside a prewarm scope (same pattern as the reader's
  // renderContents) so SD-card font glyphs load from SD in one batch instead
  // of one on-demand overflow read per character on every page turn.
  const int fontId = dictionaryfont::fontId(renderer);
  const BodyArea body = bodyArea();
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  drawBody(fontId, body.x, body.y, currentPage);  // scan pass: records codepoints only
  scope.endScanAndPrewarm();
  drawBody(fontId, body.x, body.y, currentPage);

  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), "", (currentPage > 0 ? "<" : ""), (currentPage + 1 < totalPages ? ">" : ""));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (messageVisible) {
    GUI.drawPopup(renderer, I18N.get(message));
    return;
  }
  renderer.displayBuffer();
}
