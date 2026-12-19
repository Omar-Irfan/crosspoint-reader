#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Shares reading time between devices on one CrossPoint Sync account. A device
// uploads only its own log, under an id kept beside that log, and stores what
// the other devices uploaded separately; the stats screens add them up. No
// device ever writes another's time into its own log, so nothing counts twice.
//
// prepare() and finish() touch the SD card and belong on the loop task; run()
// is network only and belongs on the sync task.
namespace readingtimesync {

struct Job {
  bool active = false;
  bool fetch = false;                // ask for the other devices' time too
  std::vector<std::string> uploads;  // request bodies, empty when nothing is new
  uint32_t since = 0;
  uint32_t sessions = 0;  // what the uploads bring the server up to
  uint32_t lastDay = 0;
  bool uploaded = false;
  std::string fetched;
};

// fetch: also download. Without it the job is active only when time is unsent.
Job prepare(bool fetch);
void run(Job& job);
// Returns true when another device's reading time arrived and was saved.
bool finish(Job& job);

}  // namespace readingtimesync
