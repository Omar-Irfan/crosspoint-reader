#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// Keeps /Books and /dictionaries the same as the library on the Mac at home (crosspoint-sim/booksync/server.py).
// What to do is decided in util/BookSyncPlan; this part reads the card and talks to the Mac.
namespace booksync {

// True once this device has been linked with the Mac. An unlinked one asks for it by itself when it finds the Mac.
bool configured();

// The reader deleted this book on purpose. Called by removeBookFile(); a file that is merely missing is never a
// deletion.
// A folder's path stands for everything in it. Also called for the old name when a book is renamed or moved.
void noteDeleted(const std::string& path);

// The book on screen is not replaced or removed until it is closed. Empty: none.
void setOpenBook(const std::string& path);

// Full path and when it was last opened (UTC seconds).
using Opened = std::vector<std::pair<std::string, uint32_t>>;

// `opened` goes in as this device's last opened books and comes back as every device's; empty when the Mac was not met.
// Runs on the sync task, with Wi-Fi up. Stops between steps, and inside a transfer, when `stop` returns true.
void run(const std::function<bool()>& stop, Opened& opened);

}  // namespace booksync
