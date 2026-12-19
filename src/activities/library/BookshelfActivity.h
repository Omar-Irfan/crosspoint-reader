#pragma once

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// The library as a shelf of covers (Tiles theme): recently opened books first,
// then the rest by title.
class BookshelfActivity final : public Activity {
 public:
  BookshelfActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Bookshelf", renderer, mappedInput) {}
  void onEnter() override;
  void loop() override;
  void render(RenderLock&& lock) override;

 private:
  struct Book {
    std::string path;
    std::string title;
    std::string thumb;     // cover thumbnail, once made
    bool noCover = false;  // tried and failed: don't open the book again
  };
  static constexpr int COLUMNS = 3;
  static constexpr int ROWS = 3;
  static constexpr int PER_PAGE = COLUMNS * ROWS;

  void loadBooks();
  int coverHeight() const;
  void makeCovers(int page);
  int slotCount() const { return static_cast<int>(books.size()); }
  void move(int delta);
  void drawSlot(int slot, int x, int y, int w, int h, int coverHeight, bool selected);

  std::vector<Book> books;
  ButtonNavigator navigator;
  int selected = 0;
  int coversPage = -1;
  bool confirmHeld = false;
};
