#pragma once

#include <Epub/Page.h>
#include <GfxRenderer.h>

#include <memory>
#include <string>
#include <vector>

// Lays an entry of the Arabic lexicon out so it reads at a glance: a big bold headword, the main meaning in larger
// text, the other meanings as a bulleted list with bold labels, and examples and the source in small text.
// The word card and the full dictionary page share it. English help stands under its meaning; on the card the further
// meanings show their English only. It needs far less memory than the chapter layout engine.
namespace entryLayout {

struct Fonts {
  int head;
  int main;
  int body;
  int small;
  int english;
};

struct Request {
  int width;
  int height;
  // The card draws the headword itself, has one page and shows only whole meanings.
  bool card;
};

// The four sizes for the current reading font. A size the family lacks falls back to the reading font.
Fonts fonts(const GfxRenderer& renderer);

// True for entries in the lexicon's shape: Arabic <p> paragraphs, headword first in <b>, and after a meaning perhaps
// its English help as <i>explanation</i> or <i>explanation|Arabic example|its English</i>.
bool matches(const std::string& html);

// The entry with its English help removed; any other text comes back unchanged.
std::string withoutEnglish(std::string html);

// Fills `pages`; returns false, leaving it empty, when memory runs out. Render the pages with fonts.body.
bool build(const GfxRenderer& renderer, const std::string& html, const Fonts& fonts, const Request& request,
           std::vector<std::unique_ptr<Page>>& pages);

}  // namespace entryLayout
