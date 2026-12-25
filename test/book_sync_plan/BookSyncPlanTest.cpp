#include <gtest/gtest.h>

#include "BookSyncPlan.h"
#include "Sha256.h"

using namespace booksync;

namespace {
const std::string A(64, 'a'), B(64, 'b'), C(64, 'c');
const std::string BOOK = "Books/10 - \xD8\xB5.epub";

std::string describe(const std::vector<Action>& actions) {
  static const char* const names[] = {"down", "up", "rmlocal", "rmremote", "mark", "forget"};
  std::string out;
  for (const auto& a : actions) out += std::string(names[static_cast<int>(a.op)]) + ":" + a.hash.substr(0, 1) + " ";
  return out;
}
std::string run(const Remote& r, const Local& l, const Deletions& d = {}) { return describe(plan(r, l, d)); }
std::string row(const char* state, const std::string& path) {
  return std::string(state) + "\t" + A + "\t5\t" + path + "\n";
}
}  // namespace

TEST(BookSyncPlan, SameEverywhereDoesNothing) { EXPECT_EQ(run({{BOOK, {true, A, 1}}}, {{BOOK, {A, A}}}), ""); }
TEST(BookSyncPlan, NewInLibraryIsDownloaded) { EXPECT_EQ(run({{BOOK, {true, A, 1}}}, {}), "down:a "); }
TEST(BookSyncPlan, NewOnDeviceIsUploaded) { EXPECT_EQ(run({}, {{BOOK, {A, ""}}}), "up:a "); }
TEST(BookSyncPlan, NewerVersionReplacesOldOne) { EXPECT_EQ(run({{BOOK, {true, B, 1}}}, {{BOOK, {A, A}}}), "down:b "); }
TEST(BookSyncPlan, ChangedOnDeviceIsUploaded) { EXPECT_EQ(run({{BOOK, {true, A, 1}}}, {{BOOK, {B, A}}}), "up:b "); }
TEST(BookSyncPlan, FirstSyncOfTheSameFileOnlyMarks) {
  EXPECT_EQ(run({{BOOK, {true, A, 1}}}, {{BOOK, {A, ""}}}), "mark:a ");
}

TEST(BookSyncPlan, DeletedElsewhereIsRemoved) {
  EXPECT_EQ(run({{BOOK, {false, A, 1}}}, {{BOOK, {A, A}}}), "rmlocal:a ");
}
TEST(BookSyncPlan, DeletedElsewhereKeepsAVersionTheOthersNeverSaw) {
  EXPECT_EQ(run({{BOOK, {false, A, 1}}}, {{BOOK, {B, A}}}), "up:b ");
  EXPECT_EQ(run({{BOOK, {false, A, 1}}}, {{BOOK, {A, ""}}}), "up:a ");
}
TEST(BookSyncPlan, DeletedHereIsDeletedInLibrary) {
  EXPECT_EQ(run({{BOOK, {true, A, 1}}}, {}, {{BOOK, A}}), "rmremote:a ");
  EXPECT_EQ(run({{BOOK, {false, A, 1}}}, {}, {{BOOK, A}}), "forget:a ");
}
TEST(BookSyncPlan, DeletingAnOldVersionDoesNotDeleteTheNewOne) {
  EXPECT_EQ(run({{BOOK, {true, B, 1}}}, {}, {{BOOK, A}}), "forget:a down:b ");
}
TEST(BookSyncPlan, AddedAgainAfterDeleting) {
  EXPECT_EQ(run({{BOOK, {false, A, 1}}}, {{BOOK, {A, ""}}}, {{BOOK, A}}), "up:a ");
}

// An unreadable card looks like a device with nothing on it: everything comes back, nothing is deleted anywhere.
TEST(BookSyncPlan, EmptyDeviceNeverDeletes) {
  EXPECT_EQ(run({{"Books/1", {true, A, 1}}, {"Books/2", {true, B, 1}}}, {}), "down:a down:b ");
}
TEST(BookSyncPlan, EmptyLibraryNeverDeletes) {
  EXPECT_EQ(run({}, {{"Books/1", {A, A}}, {"Books/2", {B, B}}}), "up:a up:b ");
}
TEST(BookSyncPlan, ConflictSavesOursFirst) {
  EXPECT_EQ(run({{BOOK, {true, B, 1}}}, {{BOOK, {C, A}}}), "up:c down:b ");
  EXPECT_EQ(run({{BOOK, {true, B, 1}}}, {{BOOK, {C, ""}}}), "up:c down:b ");
}
TEST(BookSyncPlan, QuickActionsFirst) {
  EXPECT_EQ(run({{"Books/1", {true, A, 1}}, {"Books/2", {false, B, 1}}}, {{"Books/0", {C, ""}}, {"Books/2", {B, B}}}),
            "rmlocal:b down:a up:c ");
}

TEST(BookSyncList, ReadsAWholeList) {
  Remote r;
  ASSERT_TRUE(parseList("rev\t7\t2\t0\n" + row("live", BOOK) + row("gone", "dictionaries/x/x.idx") + "end\n", r));
  EXPECT_TRUE(r.at(BOOK).live);
  EXPECT_EQ(r.at(BOOK).size, 5u);
  EXPECT_FALSE(r.at("dictionaries/x/x.idx").live);
}
TEST(BookSyncList, RefusesACutOrOddList) {
  const std::string whole = "rev\t7\t2\t0\n" + row("live", "Books/a") + row("gone", "Books/b") + "end\n";
  Remote r;
  for (size_t n = 0; n + 1 < whole.size(); n++) EXPECT_FALSE(parseList(whole.substr(0, n), r)) << n;
  for (const char* bad : {"Books/../x", "/etc/x", "Books/", "Books/.x", "other/x", "Books//x", ".crosspoint/ai.json"})
    EXPECT_FALSE(parseList("rev\t1\t1\t0\n" + row("live", bad) + "end\n", r)) << bad;
  EXPECT_FALSE(parseList("<html>login</html>", r));
}

TEST(Sha256, KnownAnswersInAnyPieces) {
  const auto hash = [](const std::string& s, const size_t piece) {
    Sha256 sha;
    for (size_t i = 0; i < s.size(); i += piece) {
      sha.update(reinterpret_cast<const uint8_t*>(s.data()) + i, std::min(piece, s.size() - i));
    }
    return sha.hex();
  };
  EXPECT_EQ(hash("", 1), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(hash("abc", 2), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  for (const size_t piece : {1, 55, 63, 64, 65, 4096}) {
    EXPECT_EQ(hash(std::string(1000000, 'a'), piece),
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
  }
}
