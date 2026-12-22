"""Run production definition layout, entry text and Back handling with bounded host stubs.

Run: python3 test/test_recursive_dictionary.py (requires a C++20 compiler).
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
viewer = (ROOT / "src/activities/reader/DictionaryDefinitionActivity.cpp").read_text()
header = (ROOT / "src/activities/reader/DictionaryDefinitionActivity.h").read_text()
selector = (ROOT / "src/activities/reader/ClipSelectionActivity.h").read_text()


def block(source, signature, semicolon=False):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end + int(semicolon)]


methods = "\n".join(block(viewer, signature) for signature in (
    "bool DictionaryDefinitionActivity::prepareDefinition",
    "bool DictionaryDefinitionActivity::layoutHtmlPages",
    "int DictionaryDefinitionActivity::measureSpan",
    "bool DictionaryDefinitionActivity::reserveLines",
    "bool DictionaryDefinitionActivity::wrapText",
    "bool DictionaryDefinitionActivity::prepareFont",
))
structs = "\n".join(block(header, f"struct {name} {{", True) for name in (
    "Line", "BodyArea", "Definition"
))
location = block((ROOT / "src/util/Dictionary.h").read_text(), "struct DictLocation {", True)
entry = block((ROOT / "src/util/Dictionary.h").read_text(), "struct DictEntry {", True)
entry_list = block((ROOT / "src/util/Dictionary.h").read_text(), "class DictEntryList {", True)
marker = next(line for line in (ROOT / "src/util/Dictionary.h").read_text().splitlines()
              if "DICTIONARY_PLAIN_HEADWORD_MARKER =" in line)
selection = block(selector, "struct Selection {", True)
constants = viewer.split("namespace {", 1)[1].split("}  // namespace", 1)[0]
# The harness copies every constant but only some methods; clang's -Wall flags the unused ones.
constants = re.sub(r"^constexpr ", "[[maybe_unused]] constexpr ", constants, flags=re.MULTILINE)
viewer_loop = block(viewer, "void DictionaryDefinitionActivity::loop()")
back_handler = viewer_loop.split("  int sx = 0;", 1)[1].split(
    "  // Page navigation must keep polling", 1
)[0]
back_handler = "  int sx = 0;" + back_handler
lookup_source = (ROOT / "src/activities/reader/DictionaryWordSelectActivity.cpp").read_text()
definition_result = block(lookup_source, "[this](const ActivityResult& result)")
reader_source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
return_selection_for = block(reader_source, "ClipSelectionActivity::Selection lookupReturnSelectionFor")
lookup_result = block(reader_source.split("startActivityForResult(std::move(lookup)", 1)[1],
                      "[this](const ActivityResult& result)")
reader_constants = (ROOT / "src/activities/reader/ReaderUtils.h").read_text().split("namespace ReaderUtils {", 1)[1].split(
    "constexpr unsigned long SKIP_HOLD_MS", 1
)[0]
entry_source = (ROOT / "src/util/EntryLayout.cpp").read_text()
card_source = (ROOT / "src/activities/reader/ClipSelectionActivity.cpp").read_text()
entry_text = "\n".join([block(entry_source, "struct Paragraph {", True), block(entry_source, "struct Help {", True)] + [
    block(entry_source, name) for name in (
        "std::vector<Paragraph> paragraphs(", "bool startsWith(", "Help takeHelp(", "bool matches(",
        "std::string withoutEnglish(")])
card_text = "\n".join(block(card_source, name) for name in (
    "std::vector<std::string> peekParagraphs(", "std::string peekPlain(", "std::string peekBare(",
    "int prepositionClass(", "bool lineUsesPreposition(", "std::string promoteSense("))
harness = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <BidiUtils.h>
#include <Utf8.h>
#include <Memory.h>
#include "activities/ActivityResult.h"
#include "components/HeaderBackTapTarget.h"
#define LOG_ERR(...) ((void)0)
template<typename... Args> void logDebug(Args&&...) {}
#define LOG_DBG(...) logDebug(__VA_ARGS__)

''' + constants + '\nnamespace ReaderUtils {\n' + reader_constants + '}\n' + marker + '\n' + r'''

struct RenderLock { ~RenderLock() {} };
unsigned long millis() { return 0; }
struct HalMemory {
  struct Heap { size_t freeBytes = 1024 * 1024, largestBlockBytes = 1024 * 1024; };
  static inline size_t available = 1024 * 1024;
  static Heap getDefaultHeap() { return {available, available}; }
  static Heap getInternalHeap() { return getDefaultHeap(); }
};
struct EpdFontFamily { enum Style { REGULAR, BOLD }; };
struct BlockStyle { bool isRtl = false; };
struct TextBlock {
  struct SourceRange { uint32_t start, end; };
  struct LinkSpan {};
  std::vector<std::string> words;
  std::vector<int16_t> positions;
  std::vector<SourceRange> ranges;
  TextBlock(const std::vector<std::string>& words, const std::vector<int16_t>& positions,
            const std::vector<EpdFontFamily::Style>&, const std::vector<uint8_t>&,
            const std::vector<uint16_t>&, BlockStyle, std::vector<std::string>, std::vector<LinkSpan>,
            const std::vector<SourceRange>& ranges) : words(words), positions(positions), ranges(ranges) {}
  bool valid() const { return true; }
};
struct PageElement { virtual ~PageElement() = default; };
struct PageLine : PageElement {
  std::unique_ptr<TextBlock> block;
  int y;
  PageLine(std::unique_ptr<TextBlock> block, int, int y) : block(std::move(block)), y(y) {}
};
struct Page { std::vector<std::unique_ptr<PageElement>> elements; };
struct FontCacheManager {
  bool released = false;
  void releaseSdFontCaches() { released = true; }
};
struct Renderer {
  FontCacheManager cache;
  size_t maxPreparedBytes = 0;
  size_t prepareCalls = 0;
  int preparedStyles = 0;
  FontCacheManager* getFontCacheManager() { return &cache; }
  int getTextAdvanceX(int, const char* text, EpdFontFamily::Style) const {
    const auto* ptr = reinterpret_cast<const unsigned char*>(text);
    int width = 0;
    while (*ptr) { utf8NextCodepoint(&ptr); ++width; }
    return width;
  }
  bool isSdCardFont(int) const { return true; }
  void ensureSdCardFontReady(int, const char* text, int styles) {
    cache.released = false;
    maxPreparedBytes = std::max(maxPreparedBytes, std::strlen(text));
    ++prepareCalls;
    preparedStyles = styles;
  }
  int getSpaceWidth(int, EpdFontFamily::Style) const { return 1; }
  int getLineHeight(int, float = 1.0f) const { return 10; }
};
struct Settings {
  bool touchReaderControls = true;
  int getReaderFontId() const { return 0; }
} SETTINGS;
namespace dictionaryfont {
template <class Renderer> int fontId(const Renderer&) { return SETTINGS.getReaderFontId(); }
}  // namespace dictionaryfont
struct MappedInputManager {
  enum class Button { Back };
  bool touch = false;
  bool hasTouch() const { return touch; }
  bool released = false;
  unsigned long heldMs = 0;
  bool longPress = false;
  bool contactSuppressed = false;
  int touchX = 0, touchY = 0;
  bool wasReleased(Button) const { return released; }
  unsigned long getHeldTime() const { return heldMs; }
  bool wasScreenLongPress(int& x, int& y) {
    if (!longPress) return false;
    longPress = false;
    contactSuppressed = true;
    x = touchX;
    y = touchY;
    return true;
  }
};
struct ClipSelectionActivity {
''' + selection + r'''
};
''' + return_selection_for + r'''
bool styledAvailable = false;
bool buildDictionaryHtmlPages(Renderer& renderer, const std::string&, uint16_t, uint16_t,
                               std::vector<std::unique_ptr<Page>>& pages) {
  renderer.cache.released = false;
  if (!styledAvailable) return false;
  for (int i = 0; i < 4; ++i) pages.push_back(std::make_unique<Page>());
  return true;
}
std::string htmlToPlainText(std::string text, char) { return text; }
namespace entryLayout {
''' + entry_text + '\n}\nnamespace card {\n' + card_text + r'''
}
struct DictionaryDefinitionActivity {
''' + structs + r'''
  Renderer renderer;
  MappedInputManager mappedInput;
  bool htmlDefinition = false;
  Definition content;
  bool fromBook = false;
  bool finished = false;
  bool selectionOpened = false;
  ClipSelectionActivity::Selection pendingLookupSelection;
  ClipSelectionActivity::Selection lookupReturnSelection;
  ActivityResult result;
  BodyArea bodyArea() const { return {0, 0, 12, 20}; }
  void requestUpdate() {}
  void finish() { finished = true; }
  void setResult(ActivityResult&& next) { result = std::move(next); }
  void openDictionaryWordSelect() { selectionOpened = true; }
  void handleBack() { ''' + back_handler + r''' }
  void onDefinitionResult(const ActivityResult& child) { (''' + definition_result + r''')(child); }
  void onLookupResult(const ActivityResult& child) { (''' + lookup_result + r''')(child); }
  bool prepareDefinition(Definition&);
  bool layoutHtmlPages(Definition&);
  bool layoutEntryPages(Definition&) { return false; }  // lexicon entries: not exercised here
  bool reserveLines(Definition&, size_t);
  bool wrapText(Definition&);
  bool prepareFont(std::string&, int);
  int measureSpan(int, const char*, size_t, EpdFontFamily::Style = EpdFontFamily::REGULAR) const;
};
''' + methods + r'''
int main() {
  {
    DictionaryDefinitionActivity rtlView;
    std::string rtl;
    for (size_t i = 0; i < 1000; ++i) rtl += "\xD8\xA8";
    const std::string original = rtl;
    assert(rtlView.prepareFont(rtl, 0));
    assert(rtl == original && rtlView.renderer.maxPreparedBytes <= MAX_LINE_BYTES);
    assert(rtlView.renderer.prepareCalls > 1 && rtlView.renderer.preparedStyles == 0x03);
    HalMemory::available = 0;
    assert(!rtlView.prepareFont(rtl, 0) && rtl == original);
    HalMemory::available = 1024 * 1024;
  }
  // Plain text and styled HTML both lay out; styled pages own the text.
  {
    DictionaryDefinitionActivity view;
    view.content.text = "one two\n你好世\nthree four\nfive six\nseven eight";
    assert(view.prepareDefinition(view.content));
    assert(view.content.pages.empty() && view.content.totalPages == 3 && view.content.lines[1].y == 10);
    view.content = {};
    view.htmlDefinition = styledAvailable = true;
    view.content.text = "<p>text</p>";
    assert(view.prepareDefinition(view.content) && view.content.pages.size() == 4 && view.content.text.empty());
    styledAvailable = false;
  }
  // English help: kept for the full page, removed for the card, and never taken for part of the Arabic.
  {
    const std::string arabic = "<p><b>رغب</b> ر غ ب · فعل</p><p>أحبّ</p><p>ومن معانيه: رغب في الشيء: أراده · رغب عنه: تركه</p>";
    const std::string full = "<p><b>رغب</b> ر غ ب · فعل</p><p>أحبّ<i>To like — a lot|رَغِبَ الولدُ في اللعب.|The boy wanted to play.</i></p>"
        "<p>ومن معانيه: رغب في الشيء: أراده<i>To want it</i> · رغب عنه: تركه<i>To turn away: leave it</i></p>";
    assert(entryLayout::matches(full) && entryLayout::withoutEnglish(full) == arabic);
    assert(entryLayout::withoutEnglish("<p>an <i>italic</i> word</p>") == "<p>an <i>italic</i> word</p>");
    std::string_view meaning = "أحبّ<i>To like|مثال|Example</i>";
    const auto help = entryLayout::takeHelp(meaning);
    assert(meaning == "أحبّ" && help.english == "To like" && help.example == "مثال" && help.exampleEnglish == "Example");
    meaning = "أحبّ<i>To like</i>";
    const auto only = entryLayout::takeHelp(meaning);
    assert(only.english == "To like" && only.example.empty() && only.exampleEnglish.empty());
    // The sense of the next word's preposition moves up with its English.
    const auto about = card::promoteSense(full, 2);
    assert(about.find("<p>رغب عنه: تركه<i>To turn away: leave it</i></p><p>أحبّ<i>") != std::string::npos);
    assert(about.find("ومن معانيه: رغب في الشيء: أراده<i>To want it</i></p>") != std::string::npos);
    assert(card::promoteSense(full, 0) == full && card::promoteSense(full, 5) == full);
  }
  // Short Back returns to the word picker; long Back, on release, cancels the entire flow.
  for (const unsigned long heldMs : {999ul, 1000ul, 2000ul}) {
    DictionaryDefinitionActivity backView;
    backView.fromBook = true;
    backView.mappedInput.heldMs = heldMs;
    backView.handleBack();
    assert(!backView.finished);
    backView.mappedInput.released = true;
    backView.handleBack();
    assert(backView.finished && backView.result.isCancelled == (heldMs >= 1000));
    DictionaryDefinitionActivity parent, reader;
    parent.onDefinitionResult(backView.result);
    assert(parent.finished && parent.result.isCancelled == (heldMs >= 1000));
    reader.onLookupResult(parent.result);
    assert(reader.selectionOpened == (heldMs < 1000));
  }
  // A non-dictionary viewer still closes normally, even after a long hold.
  DictionaryDefinitionActivity parent, reader;
  parent.mappedInput.released = true;
  parent.mappedInput.heldMs = 2000;
  parent.handleBack();
  assert(parent.finished && !parent.result.isCancelled);
  reader.onLookupResult(parent.result);
  assert(reader.selectionOpened);
  // Lookup exits reopen book selection only on buttons-only devices.
  for (const bool touch : {false, true}) {
    for (const bool cancelled : {false, true}) {
      for (const bool controlsEnabled : {false, true}) {
        SETTINGS.touchReaderControls = controlsEnabled;
        DictionaryDefinitionActivity lookupParent, bookReader;
        ActivityResult exitResult;
        exitResult.isCancelled = cancelled;
        lookupParent.onDefinitionResult(exitResult);
        bookReader.mappedInput.touch = touch;
        ClippingResult clipped;
        clipped.action = ClippingResult::Action::Lookup;
        clipped.startWordIndex = 3;
        clipped.endWordIndex = 5;
        bookReader.lookupReturnSelection = lookupReturnSelectionFor(clipped);
        bookReader.onLookupResult(lookupParent.result);
        assert(bookReader.selectionOpened == (!touch && !cancelled));
        // The restored range is handed to the reopened selection only when it opens.
        assert(bookReader.pendingLookupSelection.valid == bookReader.selectionOpened);
        if (bookReader.selectionOpened) {
          assert(bookReader.pendingLookupSelection.firstWord == 3 && bookReader.pendingLookupSelection.lastWord == 5);
        }
      }
    }
  }
  // A clipping that spans pages cannot be restored; a single-page one keeps its word range.
  ClippingResult multiPage;
  multiPage.startPageOffset = 0;
  multiPage.endPageOffset = 1;
  multiPage.startWordIndex = 3;
  multiPage.endWordIndex = 5;
  assert(!lookupReturnSelectionFor(multiPage).valid);
  ClippingResult singlePage = multiPage;
  singlePage.endPageOffset = 0;
  const auto restored = lookupReturnSelectionFor(singlePage);
  assert(restored.valid && restored.firstPage == 0 && restored.lastPage == 0 && restored.firstWord == 3 &&
         restored.lastWord == 5);
  // Header long-press exits independently of text-selection settings; a body long-press does nothing.
  HeaderBackTapTarget::set(4, 4, 32, 32);
  const struct { int x, y; bool header, padded; } longPressTargets[] = {
    {10, 10, true, true},
    {0, 10, false, true},
    {10, 0, false, true},
    {40, 10, false, true},
    {10, 40, false, true},
    {50, 0, false, false},
  };
  for (const bool controlsEnabled : {false, true}) {
    SETTINGS.touchReaderControls = controlsEnabled;
    for (const auto& target : longPressTargets) {
      DictionaryDefinitionActivity touchView;
      touchView.fromBook = true;
      touchView.mappedInput.longPress = true;
      touchView.mappedInput.touchX = target.x;
      touchView.mappedInput.touchY = target.y;
      assert(HeaderBackTapTarget::contains(target.x, target.y) == target.padded);
      touchView.handleBack();
      assert(touchView.mappedInput.contactSuppressed);
      assert(touchView.finished == target.header && touchView.result.isCancelled == target.header);
      if (target.header) {
        DictionaryDefinitionActivity parent, reader;
        parent.onDefinitionResult(touchView.result);
        reader.onLookupResult(parent.result);
        assert(!reader.selectionOpened);
      }
    }
  }
}
'''

dictionary_source = (ROOT / "src/util/Dictionary.cpp").read_text()
lookup_methods = "\n".join(block(dictionary_source, name) for name in (
    "std::string Dictionary::cleanWord", "void Dictionary::stemVariants", "bool Dictionary::lookup"
))
lookup_harness = r'''
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <CjkBreaks.h>
#include <ArabicStem.h>
#include <Utf8.h>
#define LOG_ERR(...) ((void)0)
#define LOG_INF(...) ((void)0)
constexpr size_t DEFINITION_HEAP_HEADROOM_BYTES = 8192;
struct HalMemory {
  struct Heap { size_t freeBytes, largestBlockBytes; };
  static inline Heap heap{65536, 65536};
  static Heap getDefaultHeap() { return heap; }
};
bool isWordByte(unsigned char c) { return c >= 0x80 || std::isalnum(c) != 0; }
struct EspStub {
  size_t getMaxAllocHeap() { return 1024 * 1024; }
};
EspStub ESP;
struct TxtToHtml {
  static size_t escapedHtmlSize(std::string_view text) { return text.size(); }
  static void appendEscapedHtml(std::string& out, std::string_view text) { out.append(text); }
};
''' + location + '\n' + marker + '\n' + entry + '\n' + entry_list + r'''
class Dictionary {
 public:
  enum class LookupResult { Found, NotFound, LowMemory, Decompress, ReadError };
  struct LookupSession {};
  static constexpr uint32_t MAX_DEFINITION_BYTES = 64 * 1024;
  bool hasSyn = false;
  bool htmlDefinitions = false;
  unsigned searches = 0;
  std::string searchedWord;
  std::vector<std::string> searchedWords;
  std::unique_ptr<DictEntryList> entryList = std::make_unique<DictEntryList>();
  bool isOpen() const { return true; }
  bool openSession(LookupSession&) { return true; }
  void locateAll(LookupSession&, const char* word, DictEntryList&, bool* readError) {
    ++searches;
    searchedWord = word;
    searchedWords.emplace_back(word);
    if (readError) *readError = false;
  }
  bool locateSynonyms(LookupSession&, const char*, DictEntryList&, bool*) {
    ++searches;
    return false;
  }
  bool readDefinition(DictLocation, std::string&, LookupResult*, bool = false, bool* = nullptr) { return false; }
  static std::string cleanWord(const char*);
  static void stemVariants(const std::string&, std::vector<std::string>&);
  bool lookup(const char*, std::string&, std::string&, LookupResult*);
};
''' + lookup_methods + r'''
int main() {
  Dictionary dictionary;
  std::string definition = "unchanged", headword = "unchanged";
  assert(Dictionary::cleanWord(nullptr).empty());
  assert(Dictionary::cleanWord("").empty());
  assert(Dictionary::cleanWord("  “שָׁלוֹם!”  ") == "שלום");
  assert(Dictionary::cleanWord("שָׁלוֹם!\u05B0") == "שלום");
  assert(Dictionary::cleanWord("\u0591“שָׁלוֹם”\u05B0") == "שלום");
  assert(Dictionary::cleanWord("\u05B0「שָׁלוֹם」\u0591") == "שלום");
  assert(Dictionary::cleanWord("\u0591 !\u05B0").empty());
  assert(Dictionary::cleanWord("בְּרֵאשִׁ֖ית בָּרָ֣א") == "בראשית ברא");
  assert(Dictionary::cleanWord("שלום") == "שלום");
  assert(Dictionary::cleanWord("שָׁלוֹם ABC café e\u0301 日本語 😀") == "שלום abc café e\u0301 日本語 😀");
  assert(Dictionary::cleanWord("א־ב׀ג׃ד׆ה׳ו״ז") == "א־ב׀ג׃ד׆ה׳ו״ז");
  assert(Dictionary::cleanWord("\u0591\u05BD\u05BF\u05C1\u05C2\u05C4\u05C5\u05C7\u05C8\u05C9\uFB1E").empty());
  assert(Dictionary::cleanWord("א\u05A2ב\u05BAג\u05C5ד\u05C7ה\u05C8ו\u05C9ז\uFB1E") == "אבגדהוז");
  assert(Dictionary::cleanWord("شَكَّلَ") == "شكّل");
  assert(Dictionary::cleanWord("شَكَلَ") == "شكل");
  assert(Dictionary::cleanWord("شَكَّٰلَ") == "شكّل");
  assert(Dictionary::cleanWord("\u064B\u064C\u064D\u064E\u064F\u0650\u0652\u0670").empty());
  assert(Dictionary::cleanWord("\u064E“شَكَّلَ!”\u0652") == "شكّل");
  assert(Dictionary::cleanWord("أ إ آ ا\u0654 ا\u0655 ا\u0653") == "أ إ آ ا\u0654 ا\u0655 ا\u0653");
  assert(Dictionary::cleanWord("ش\u0656ك\u06E1ل\u08F0") == "ش\u0656ك\u06E1ل\u08F0");
  for (uint32_t cp = 0x0591; cp <= 0x05BD; ++cp) {
    std::string pointed = "א";
    utf8AppendCodepoint(cp, pointed);
    pointed += "ב";
    assert(Dictionary::cleanWord(pointed.c_str()) == "אב");
  }
  auto hebrewResult = Dictionary::LookupResult::Found;
  assert(!dictionary.lookup("שָׁלוֹם", definition, headword, &hebrewResult));
  assert(hebrewResult == Dictionary::LookupResult::NotFound && dictionary.searchedWord == "שלום");
  auto arabicResult = Dictionary::LookupResult::Found;
  dictionary.searchedWords.clear();
  assert(!dictionary.lookup("شَكَّلَ", definition, headword, &arabicResult));
  // Vowel marks are stripped and shadda kept for the exact search; Arabic
  // fallbacks (here, without shadda) follow it.
  assert(arabicResult == Dictionary::LookupResult::NotFound && dictionary.searchedWords.front() == "شكّل");
  assert(std::find(dictionary.searchedWords.begin(), dictionary.searchedWords.end(), "شكل") !=
         dictionary.searchedWords.end());
  for (const char* suffix : {"ing", "ed", "ies"}) {
    const std::string phrase = std::string(4096 - std::strlen(suffix), 'a') + suffix;
    auto result = Dictionary::LookupResult::Found;
    HalMemory::heap = {12288, 12288};
    dictionary.searches = 0;
    assert(!dictionary.lookup(phrase.c_str(), definition, headword, &result));
    assert(result == Dictionary::LookupResult::LowMemory && dictionary.searches == 0);
    assert(definition == "unchanged" && headword == "unchanged");
    HalMemory::heap = {65536, 4096};
    assert(!dictionary.lookup(phrase.c_str(), definition, headword, &result));
    assert(result == Dictionary::LookupResult::LowMemory && dictionary.searches == 0);
    HalMemory::heap = {65536, 65536};
    assert(!dictionary.lookup(phrase.c_str(), definition, headword, &result));
    assert(result == Dictionary::LookupResult::NotFound && dictionary.searches > 1);
  }
  {
    // A long Arabic phrase gets the phrase budget, not the per-word Arabic one,
    // so a miss is NotFound (and the caller glosses it), not LowMemory.
    std::string phrase;
    for (int i = 0; i < 100; ++i) phrase += "\xD9\x83\xD8\xAA\xD8\xA7\xD8\xA8 ";  // "كتاب " x100
    auto result = Dictionary::LookupResult::Found;
    HalMemory::heap = {65536, 65536};
    assert(!dictionary.lookup(phrase.c_str(), definition, headword, &result));
    assert(result == Dictionary::LookupResult::NotFound);
  }
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / "navigation.cpp").write_text(harness)
    subprocess.run(["cc", "-c", str(ROOT / "lib/MiniBidi/minibidi.c"), "-o", str(path / "minibidi.o")], check=True)
    subprocess.run([
        "c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
        "-I", str(ROOT / "src"), "-I", str(ROOT / "lib/Memory"),
        "-I", str(ROOT / "lib/MiniBidi"), "-I", str(ROOT / "lib/Utf8"),
        "-I", str(ROOT / "test/minibidi_arabic/stubs"),
        str(path / "navigation.cpp"), str(path / "minibidi.o"),
        str(ROOT / "lib/MiniBidi/BidiUtils.cpp"), str(ROOT / "lib/Utf8/Utf8.cpp"),
        "-o", str(path / "navigation"),
    ], check=True)
    subprocess.run([str(path / "navigation")], check=True)
    (path / "lookup.cpp").write_text(lookup_harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "lib/Epub/Epub"), "-I", str(ROOT / "lib/Utf8"),
                    "-I", str(ROOT / "lib/ArabicStem"),
                    str(path / "lookup.cpp"), str(ROOT / "lib/ArabicStem/ArabicStem.cpp"),
                    str(ROOT / "lib/Utf8/Utf8.cpp"), str(ROOT / "lib/Epub/Epub/CjkBreaks.cpp"),
                    str(ROOT / "lib/Epub/Epub/hyphenation/HyphenationCommon.cpp"),
                    "-o", str(path / "lookup")], check=True)
    subprocess.run([str(path / "lookup")], check=True)
print("Dictionary definition checks passed")
