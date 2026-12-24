#include "EntryLayout.h"

#include <BidiUtils.h>
#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string_view>

#include "CrossPointSettings.h"

namespace entryLayout {
namespace {

constexpr float HEAD_POINTS = 22.0f;
constexpr float MAIN_POINTS = 18.0f;
constexpr float BODY_POINTS = 16.0f;
constexpr float SMALL_POINTS = 14.0f;
constexpr float ENGLISH_POINTS = 12.0f;
constexpr size_t MIN_FREE_BLOCK = 6 * 1024;
constexpr size_t MAX_LABEL_WORDS = 3;
constexpr int BULLET = 6;
constexpr int INDENT = 20;

constexpr std::string_view DOT = " · ";
constexpr std::string_view OTHER_MEANINGS = "ومن معانيه: ";
constexpr std::string_view OR = "أو ";
constexpr std::string_view EXAMPLE = "مثال: ";

// The part a word plays, which decides its size.
enum Slot : uint8_t { Body = 0, Head = 1, Main = 2, Small = 3, English = 4 };

struct Word {
  std::string text;
  uint8_t slot;
  bool bold;
  uint32_t start;  // position in the entry: gives the word picker its reading order
};

using Words = std::vector<Word>;

struct Paragraph {
  std::string_view html;
  uint32_t offset;
};

std::vector<Paragraph> paragraphs(const std::string& html) {
  std::vector<Paragraph> out;
  for (size_t at = 0; (at = html.find("<p>", at)) != std::string::npos;) {
    const size_t end = html.find("</p>", at + 3);
    if (end == std::string::npos) break;
    out.push_back({std::string_view(html).substr(at + 3, end - at - 3), static_cast<uint32_t>(at + 3)});
    at = end + 4;
  }
  return out;
}

bool startsWith(const std::string_view text, const std::string_view prefix) {
  return text.substr(0, prefix.size()) == prefix;
}

bool isSource(const std::string_view text) {
  return text.find("<b>") == std::string_view::npos &&
         (text.find("معجم") != std::string_view::npos || text.find("من إعدادنا") != std::string_view::npos);
}

// The headword's paragraph: the selected form and its breakdown may stand above it.
size_t headerIndex(const std::vector<Paragraph>& all) {
  if (all.size() < 2 || !startsWith(all[0].html, "<b>") || all[0].html.find("</b>") + 4 != all[0].html.size()) return 0;
  for (size_t i = 1; i < all.size() && i <= 3; ++i) {
    const auto close = all[i].html.find("</b>");
    if (!startsWith(all[i].html, "<b>") || close == std::string_view::npos) continue;
    return startsWith(all[i].html.substr(close + 4), ":") ? 0 : i;
  }
  return 0;
}

// Splits text into words. Bold tags give bold words, and an example in parentheses gets small text.
void appendWords(Words& out, const std::string_view html, const uint32_t offset, const uint8_t plainSlot,
                 const uint8_t boldSlot) {
  static constexpr struct {
    std::string_view name;
    char value;
  } ENTITIES[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#x27;", '\''}, {"&#39;", '\''}};
  bool bold = false;
  bool wordBold = false;
  int depth = 0;
  bool wordInParens = false;
  std::string word;
  size_t wordStart = 0;
  const auto flush = [&] {
    if (word.empty()) return;
    const uint8_t slot = wordBold                               ? boldSlot
                         : wordInParens && plainSlot != English ? static_cast<uint8_t>(Small)
                                                                : plainSlot;
    out.push_back({std::move(word), slot, wordBold, static_cast<uint32_t>(offset + wordStart)});
    word.clear();
  };
  for (size_t i = 0; i < html.size(); ++i) {
    if (html[i] == '<') {
      const size_t close = html.find('>', i);
      if (close == std::string_view::npos) break;
      const auto tag = html.substr(i, close - i + 1);
      if (tag == "<b>") bold = true;
      if (tag == "</b>") bold = false;
      i = close;
      continue;
    }
    if (html[i] == ' ' || html[i] == '\n' || html[i] == '\t') {
      flush();
      continue;
    }
    char c = html[i];
    size_t next = i;
    if (c == '&') {
      for (const auto& entity : ENTITIES) {
        if (html.compare(i, entity.name.size(), entity.name) == 0) {
          c = entity.value;
          next = i + entity.name.size() - 1;
          break;
        }
      }
    }
    if (c == '(') ++depth;
    if (word.empty()) {
      wordStart = i;
      wordBold = bold;
      wordInParens = depth > 0;
    }
    if (c == ')' && depth > 0) --depth;
    word += c;
    i = next;
  }
  flush();
}

// «تصوف: …» or «وقف على الشيء: …»: a short opening ending in a colon is a label, set in bold.
void boldLabel(Words& words, const size_t from) {
  const size_t last = std::min(words.size(), from + MAX_LABEL_WORDS);
  for (size_t i = from; i < last; ++i) {
    const std::string& text = words[i].text;
    if (words[i].slot == Small || text.find("،") != std::string::npos) return;
    if (text.back() != ':') continue;
    if (i + 1 == words.size()) return;
    for (size_t k = from; k <= i; ++k) words[k].bold = true;
    return;
  }
}

struct Help {
  std::string_view english;
  std::string_view example;
  std::string_view exampleEnglish;
};

// Cuts the English help off a meaning (its form is described at matches()).
Help takeHelp(std::string_view& text) {
  const size_t open = text.find("<i>");
  if (open == std::string_view::npos) return {};
  const size_t close = text.find("</i>", open);
  auto help = text.substr(open + 3, close == std::string_view::npos ? close : close - open - 3);
  text = text.substr(0, open);
  const auto next = [&help] {
    const size_t bar = help.find('|');
    const auto part = help.substr(0, bar);
    help.remove_prefix(bar == std::string_view::npos ? help.size() : bar + 1);
    return part;
  };
  Help out;
  out.english = next();
  out.example = next();
  out.exampleEnglish = next();
  return out;
}

class Builder {
 public:
  Builder(const GfxRenderer& renderer, const Fonts& fonts, const Request& request,
          std::vector<std::unique_ptr<Page>>& pages)
      : renderer(renderer),
        request(request),
        pages(pages),
        fontBySlot{fonts.body, fonts.head, fonts.main, fonts.small, fonts.english} {}

  int y = 0;
  bool ok = true;
  bool full = false;  // the card has no room left

  // `gap` is the space above, dropped at the top of a page; `reserve` keeps the right side free for another word.
  void add(const Words& words, const int gap, const bool bullet, const bool mustFit, const bool rtl = true,
           const int reserve = 0) {
    if (!ok || full || words.empty()) return;
    const int indent = bullet ? INDENT : 0;
    const int width = request.width - indent - reserve;
    prepareFonts(words);
    std::vector<int> widths(words.size());
    for (size_t i = 0; i < words.size(); ++i) widths[i] = measure(words[i]);

    // Break into lines: [first, last) with its height and text width.
    struct Row {
      size_t first, last;
      int height, width;
    };
    std::vector<Row> rows;
    int total = 0;
    for (size_t i = 0; i < words.size(); ++i) {
      const int height = renderer.getLineHeight(fontBySlot[words[i].slot]);
      const int space = renderer.getSpaceWidth(fontBySlot[words[i].slot]);
      if (rows.empty() || rows.back().width + space + widths[i] > width) {
        rows.push_back({i, i + 1, height, widths[i]});
        total += height;
      } else {
        Row& row = rows.back();
        row.last = i + 1;
        row.width += space + widths[i];
        total += std::max(0, height - row.height);
        row.height = std::max(row.height, height);
      }
    }

    const int above = y > 0 ? gap : 0;
    if (y + above + total > request.height) {
      if (request.card && mustFit) {
        full = true;
        return;
      }
      // Keep a meaning on one page when a page can hold it.
      if (!request.card && y > 0 && total <= request.height) newPage();
    }
    if (y > 0) y += gap;
    for (size_t r = 0; r < rows.size(); ++r) {
      if (y > 0 && y + rows[r].height > request.height) {
        if (request.card) {
          full = true;
          return;
        }
        newPage();
      }
      if (!emit(words, widths, rows[r].first, rows[r].last, rows[r].height, rtl ? width - rows[r].width : indent,
                r == 0, rtl))
        return;
      if (bullet && r == 0) {
        const int middle = y - rows[r].height + rows[r].height * 11 / 20;
        addRule(rtl ? request.width - BULLET - 2 : 2, middle - BULLET / 2, BULLET, BULLET);
      }
    }
  }

  // Starts a new page when the next `height` pixels would not fit on this one but would on a fresh one.
  void keepTogether(const int height) {
    if (ok && !request.card && y > 0 && y + height > request.height && height <= request.height) newPage();
  }

  bool fits(const int height) const { return y + height <= request.height; }

  int textWidth(const Words& words) const {
    prepareFonts(words);
    int total = 0;
    for (const auto& word : words) total += measure(word) + renderer.getSpaceWidth(fontBySlot[word.slot]);
    return total;
  }

  int textHeight(const Words& words, const int width) const {
    prepareFonts(words);
    int total = 0;
    int height = 0;
    int used = 0;
    for (const auto& word : words) {
      const int font = fontBySlot[word.slot];
      const int wordWidth = measure(word);
      const int wordHeight = renderer.getLineHeight(font);
      if (height == 0 || used + renderer.getSpaceWidth(font) + wordWidth > width) {
        total += wordHeight;
        height = wordHeight;
        used = wordWidth;
      } else {
        used += renderer.getSpaceWidth(font) + wordWidth;
        total += std::max(0, wordHeight - height);
        height = std::max(height, wordHeight);
      }
    }
    return total;
  }

  void rule(const int gap) {
    if (!ok || full || y == 0 || y + 2 * gap >= request.height) return;
    y += gap;
    addRule(0, y, request.width, 1);
    y += gap;
  }

 private:
  const GfxRenderer& renderer;
  const Request& request;
  std::vector<std::unique_ptr<Page>>& pages;
  int fontBySlot[5];

  static EpdFontFamily::Style style(const Word& word) {
    return word.bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  }

  int measure(const Word& word) const {
    return renderer.getTextAdvanceX(fontBySlot[word.slot], word.text.c_str(), style(word));
  }

  void prepareFonts(const Words& words) const {
    for (uint8_t slot = 0; slot < 5; ++slot) {
      if (!renderer.isSdCardFont(fontBySlot[slot])) continue;
      std::string text;
      uint8_t styles = 0;
      for (const auto& word : words) {
        if (word.slot != slot) continue;
        text += word.text;
        text += ' ';
        styles |= word.bold ? 0x02 : 0x01;
      }
      if (!text.empty()) renderer.ensureSdCardFontReady(fontBySlot[slot], text.c_str(), styles);
    }
  }

  Page* page() {
    if (pages.empty()) newPage();
    return ok ? pages.back().get() : nullptr;
  }

  void newPage() {
    y = 0;
    auto next = makeUniqueNoThrow<Page>();
    if (!next) {
      fail("page");
      return;
    }
    pages.push_back(std::move(next));
  }

  void fail(const char* what) {
    LOG_ERR("ENTRY", "OOM: %s", what);
    ok = false;
  }

  void addRule(const int x, const int top, const int width, const int thickness) {
    Page* target = page();
    if (!target) return;
    auto element = makeUniqueNoThrow<PageHorizontalRule>(static_cast<uint16_t>(width), static_cast<uint8_t>(thickness),
                                                         static_cast<int16_t>(x), static_cast<int16_t>(top));
    if (!element) {
      fail("rule");
      return;
    }
    target->elements.push_back(std::move(element));
  }

  bool emit(const Words& words, const std::vector<int>& widths, const size_t first, const size_t last, const int height,
            const int left, const bool startsParagraph, const bool rtl) {
    if (HalMemory::getDefaultHeap().largestBlockBytes < MIN_FREE_BLOCK) {
      fail("low heap");
      return false;
    }
    Page* target = page();
    if (!target) return false;
    std::vector<std::string> logical;
    logical.reserve(last - first);
    for (size_t i = first; i < last; ++i) logical.push_back(words[i].text);
    std::vector<uint16_t> order;
    if (!BidiUtils::computeVisualWordOrder(logical, rtl, order) || order.size() != logical.size()) {
      order.clear();
      for (size_t i = 0; i < logical.size(); ++i) {
        order.push_back(static_cast<uint16_t>(rtl ? logical.size() - 1 - i : i));
      }
    }
    std::vector<std::string> texts;
    std::vector<int16_t> positions;
    std::vector<EpdFontFamily::Style> styles;
    std::vector<TextBlock::SourceRange> ranges;
    std::vector<uint8_t> slots;
    texts.reserve(order.size());
    positions.reserve(order.size());
    styles.reserve(order.size());
    ranges.reserve(order.size());
    slots.reserve(order.size());
    uint16_t paragraphStart = UINT16_MAX;
    int x = std::max(0, left);
    for (size_t n = 0; n < order.size(); ++n) {
      const Word& word = words[first + order[n]];
      if (order[n] == 0 && startsParagraph) paragraphStart = static_cast<uint16_t>(n);
      positions.push_back(static_cast<int16_t>(x));
      x += widths[first + order[n]];
      // The space belongs to the later of the two words, as when the line was measured.
      if (n + 1 < order.size()) {
        const size_t later = std::max(order[n], order[n + 1]);
        x += renderer.getSpaceWidth(fontBySlot[words[first + later].slot]);
      }
      texts.push_back(std::move(logical[order[n]]));
      styles.push_back(style(word));
      ranges.push_back({word.start, static_cast<uint32_t>(word.start + word.text.size())});
      slots.push_back(word.slot);
    }
    // The line's own font is its tallest one, so it takes no more height than it needs. The others get a slot each.
    int tallest = fontBySlot[words[first].slot];
    for (size_t i = first; i < last; ++i) {
      const int font = fontBySlot[words[i].slot];
      if (renderer.getLineHeight(font) > renderer.getLineHeight(tallest)) tallest = font;
    }
    int32_t others[TextBlock::MAX_WORD_FONTS] = {tallest, tallest, tallest};
    size_t otherCount = 0;
    for (auto& slot : slots) {
      const int font = fontBySlot[slot];
      slot = 0;
      if (font == tallest) continue;
      size_t k = 0;
      while (k < otherCount && others[k] != font) ++k;
      if (k == otherCount) others[otherCount++] = font;
      slot = static_cast<uint8_t>(k + 1);
    }
    BlockStyle block;
    block.isRtl = rtl;
    block.fontId = tallest;
    auto text = makeUniqueNoThrow<TextBlock>(texts, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{},
                                             block, std::vector<std::string>{}, std::vector<TextBlock::LinkSpan>{},
                                             ranges, paragraphStart);
    if (!text || !text->valid() || !text->setWordFonts(slots.data(), others)) {
      fail("line");
      return false;
    }
    auto line = makeUniqueNoThrow<PageLine>(std::move(text), 0, static_cast<int16_t>(y));
    if (!line) {
      fail("line");
      return false;
    }
    target->elements.push_back(std::move(line));
    y += height;
    return true;
  }
};

}  // namespace

Fonts fonts(const GfxRenderer& renderer) {
  const int reader = SETTINGS.getReaderFontId();
  const float point = SETTINGS.fontPointSize;
  // Small reading sizes scale the whole card down with them.
  const float scale = std::min(1.0f, point / BODY_POINTS);
  const auto sized = [&](const float target) {
    const int font = renderer.resolveFontVariant(reader, (target * scale + 0.01f) / point);
    return font != 0 ? font : reader;
  };
  return {sized(HEAD_POINTS), sized(MAIN_POINTS), sized(BODY_POINTS), sized(SMALL_POINTS), sized(ENGLISH_POINTS)};
}

bool matches(const std::string& html) {
  for (size_t at = 0; (at = html.find('<', at)) != std::string::npos; ++at) {
    const std::string_view tag = std::string_view(html).substr(at, 4);
    if (!startsWith(tag, "<p>") && !startsWith(tag, "<b>") && !startsWith(tag, "<i>") && tag != "</p>" &&
        tag != "</b>" && tag != "</i>") {
      return false;
    }
  }
  const auto all = paragraphs(html);
  if (all.size() < 2 || !startsWith(all[0].html, "<b>")) return false;
  for (const auto& paragraph : all) {
    std::string text(paragraph.html);
    text.resize(std::min(text.size(), text.find("<i>")));
    if (text.find("—") != std::string::npos) return false;  // a phrase looked up word by word
    // Skip the tags: their Latin letters would decide the direction.
    std::string plain;
    bool tag = false;
    for (const char c : text) {
      if (c == '<') tag = true;
      if (!tag) plain += c;
      if (c == '>') tag = false;
    }
    if (BidiUtils::detectParagraphLevel(plain.c_str()) != 1) return false;
  }
  return true;
}

std::string withoutEnglish(std::string html) {
  if (html.find("<i>") == std::string::npos || !matches(html)) return html;
  for (size_t open = 0; (open = html.find("<i>", open)) != std::string::npos;) {
    const size_t close = html.find("</i>", open);
    html.erase(open, close == std::string::npos ? close : close + 4 - open);
  }
  return html;
}

bool build(const GfxRenderer& renderer, const std::string& html, const Fonts& fonts, const Request& request,
           std::vector<std::unique_ptr<Page>>& pages) {
  pages.clear();
  auto all = paragraphs(html);
  if (all.empty() || request.width <= INDENT || request.height <= 0) return false;
  Builder out(renderer, fonts, request, pages);
  const int gap = std::max(2, renderer.getLineHeight(fonts.body) / (request.card ? 16 : 6));

  // A meaning with its English below it, never split between pages.
  const auto addMeaning = [&](const Words& words, const std::string_view english, const int above, const bool bullet,
                              const bool mustFit) {
    Words translation;
    appendWords(translation, english, 0, English, English);
    if (!translation.empty()) {
      out.keepTogether(above + out.textHeight(words, request.width - (bullet ? INDENT : 0)) +
                       out.textHeight(translation, request.width));
    }
    out.add(words, above, bullet, mustFit);
    out.add(translation, 0, false, false, false);
  };

  size_t next = 0;
  if (!request.card) {
    const size_t header = headerIndex(all);
    for (; next < header; ++next) {
      Words words;
      appendWords(words, all[next].html, all[next].offset, Small, Small);
      out.add(words, 0, false, false);
    }
    Words words;
    appendWords(words, all[next].html, all[next].offset, Small, Head);
    out.add(words, gap, false, false);
    ++next;
  }

  if (next < all.size()) {
    Words words;
    std::string_view text = all[next].html;
    const auto help = takeHelp(text);
    appendWords(words, text, all[next].offset, Main, Main);
    boldLabel(words, 0);
    addMeaning(words, help.english, gap, false, false);
    if (!request.card && !help.example.empty()) {
      Words example;
      appendWords(example, EXAMPLE, 0, Small, Small);
      for (auto& word : example) word.bold = true;
      appendWords(example, help.example, 0, Small, Small);
      addMeaning(example, help.exampleEnglish, 2 * gap, false, false);
    }
    ++next;
  }

  bool ruled = false;
  // On the card a further meaning is one short English line. Another word stands opposite it on the right, or above it
  // when it is long. A meaning that does not fit is left out; a shorter one after it may still find room.
  const auto addShort = [&](const Words& words, const std::string_view english, const bool otherWord) {
    Words translation;
    appendWords(translation, english, 0, English, English);
    Words word;
    if (otherWord) {
      std::copy_if(words.begin(), words.end(), std::back_inserter(word), [](const Word& w) { return w.slot == Main; });
    }
    const int wordWidth = word.empty() ? 0 : out.textWidth(word);
    const bool beside = wordWidth <= request.width / 2;
    const int reserve = beside && wordWidth > 0 ? wordWidth + INDENT : 0;
    const int wordHeight = word.empty() ? 0 : out.textHeight(word, request.width);
    const int englishHeight = out.textHeight(translation, request.width - INDENT - reserve);
    const int height = beside ? std::max(englishHeight, wordHeight) : englishHeight + wordHeight;
    if (!out.fits((ruled ? 0 : 2 * gap) + 2 * gap + height)) return;
    if (!ruled) out.rule(gap);
    ruled = true;
    const int top = out.y + 2 * gap;
    out.y = top;
    out.add(word, 0, false, true);
    if (beside) out.y = top;
    out.add(translation, 0, true, true, false, reserve);
    out.y = std::max(out.y, top + height);
  };
  for (; next < all.size() && out.ok && !out.full; ++next) {
    std::string_view text = all[next].html;
    uint32_t offset = all[next].offset;
    if (next + 1 == all.size() && isSource(text)) {
      Words words;
      appendWords(words, text, offset, Small, Small);
      // Not worth a page of its own.
      if (out.y + 2 * gap + renderer.getLineHeight(fonts.small) > request.height) break;
      out.rule(gap);
      out.add(words, 0, false, true);
      break;
    }
    const bool otherWord = startsWith(text, OR) || startsWith(text, "<b>");
    if (startsWith(text, OTHER_MEANINGS)) {
      text.remove_prefix(OTHER_MEANINGS.size());
      offset += OTHER_MEANINGS.size();
    }
    // One bullet per meaning. A different word («أو …») starts at the margin, its further meanings below it.
    for (bool first = true; !text.empty(); first = false) {
      const size_t dot = text.find(DOT);
      auto item = text.substr(0, dot);
      const auto english = takeHelp(item).english;
      Words words;
      appendWords(words, item, offset, Body, otherWord ? Main : Body);
      if (first && otherWord && startsWith(item, OR) && !words.empty()) words[0].slot = Small;
      if (!(first && otherWord)) boldLabel(words, 0);
      const int above = english.empty() || request.card ? gap : 2 * gap;
      if (request.card && !english.empty()) {
        addShort(words, english, first && otherWord);
      } else {
        if (!ruled) out.rule(gap);
        ruled = true;
        addMeaning(words, english, first && otherWord ? 2 * above : above, !(first && otherWord), true);
      }
      if (dot == std::string_view::npos) break;
      text.remove_prefix(dot + DOT.size());
      offset += static_cast<uint32_t>(dot + DOT.size());
    }
  }
  if (!out.ok || pages.empty()) {
    pages.clear();
    return false;
  }
  return true;
}

}  // namespace entryLayout
