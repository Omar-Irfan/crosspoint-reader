#pragma once

#include <HalStorage.h>

#include <string>

class Epub;

// Word cards prepared for one book and carried inside its EPUB: the meaning each word has in its own sentence.
// Copied once to the book's cache folder, then searched there without loading it.
class BookLexicon {
 public:
  // Path of the extracted cards, or "" when the book has none.
  static std::string prepare(const Epub& epub);

  bool open(const std::string& path);
  bool isOpen() const { return opened; }
  bool lookup(const std::string& previous, const std::string& word, const std::string& next, std::string& card);

 private:
  HalFile file;
  bool opened = false;
};
