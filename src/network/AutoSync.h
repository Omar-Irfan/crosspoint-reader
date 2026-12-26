#pragma once

#include <GfxRenderer.h>

#include <memory>
#include <optional>
#include <string>

#include "KOReaderSyncClient.h"

class Epub;
struct CrossPointPosition;
struct SavedProgressPosition;

// Automatic reading-place sync over the account set up under CrossPoint Sync.
//
// Opening a book never waits for the network: the check runs on its own task
// while the page is on screen, and the reader polls for the answer. Going to
// sleep sends the place of every book opened since the last wake, after the
// sleep screen is already showing.
//
// Both sides are judged against a per-book agreement record, the last place
// this device and the server had in common. A place that differs from it has
// moved; only when both have moved is there anything to ask.
namespace autosync {

struct Agreement {
  std::string remote;  // progress string the server held
  int spineIndex = -1;
  uint32_t offset = 0;  // start of the page that was on screen
};

bool enabled();

std::optional<Agreement> loadAgreement(const std::string& cachePath, const std::string& bookPath);
void saveAgreement(const std::string& cachePath, const std::string& bookPath, const Agreement& agreement);

// Records that the book was opened, so its place is sent at the next sleep.
void noteOpened(const std::string& bookPath);

// At wake: fetches every recent book's place and the reading time in the
// background, so opening any of them needs no network of its own.
void startWakeSync();
// Applies finished background work (reading time) while no book is open.
void tick();

// Puts the books other devices opened since into the recent list, once a sync has ended. addNew: also those this device
// never opened, which reads the book. Returns whether the list changed. Call on the main task.
bool applyOpened(bool addNew);

// Starts the background check, at most once per book and wake. Returns at once.
void startCheck(const std::string& bookPath);
// The server's place for this book, once, when a finished check found one.
std::optional<KOReaderProgress> takeResult(const std::string& bookPath);

// Ends any background check and releases the radio. Call before other code
// uses WiFi.
void stop();

// Sends unsent places. Returns false when the power button asked to wake
// again, in which case the caller restarts instead of sleeping.
bool sendBeforeSleep(GfxRenderer& renderer);
// True once after the wake sync set the system clock from network time; the
// caller (main task) copies it to the RTC.
bool takeClockSynced();
// True when the last sendBeforeSleep brought another device's reading time, which
// the sleep screen (drawn before it) does not show yet.
bool readingTimeArrivedAtSleep();

// Upload payload shared with the manual sync screen. epub may be null.
KOReaderProgress makeUpload(const std::string& documentHash, const std::string& bookPath, Epub* epub,
                            const SavedProgressPosition& saved, const CrossPointPosition& position);

}  // namespace autosync
