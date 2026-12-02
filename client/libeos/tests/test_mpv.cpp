// Mpv against a real mpv, with generated tones and no sound (--ao=null). Skipped
// where there is no mpv (EOS_MPV or PATH).
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "eos/client/mpv.h"

using namespace eos::client;

namespace {

template <class F>
bool eventually(F ok, int ms = 8000) {
  for (int waited = 0; waited < ms; waited += 20) {
    if (ok()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return ok();
}

}  // namespace

TEST(Mpv, GaplessEndsFailuresAndQuit) {
  if (Mpv::find_executable().empty()) GTEST_SKIP() << "mpv not found";
  std::atomic<int> advanced{0}, finished{0}, failed{0}, lost{0};
  {
    Mpv mpv({.client_name = "libeos-test", .muted = true, .extra_args = {"--ao=null"}});
    mpv.set_events({.advanced = [&] { ++advanced; },
                    .finished = [&] { ++finished; },
                    .failed = [&](const std::string&) { ++failed; },
                    .lost = [&](const std::string&) { ++lost; }});
    ASSERT_TRUE(mpv.ok()) << mpv.problem();

    // Two tracks: mpv goes from one to the other by itself, then ends.
    mpv.play("av://lavfi:sine=frequency=440:duration=1.5", 0, false, {});
    mpv.set_next("av://lavfi:sine=frequency=660:duration=1", {});
    EXPECT_TRUE(eventually([&] { return mpv.position() > 0.3; }));
    EXPECT_TRUE(eventually([&] { return mpv.duration() > 1.4; }));
    EXPECT_TRUE(eventually([&] { return advanced == 1; }));
    EXPECT_TRUE(eventually([&] { return finished == 1; }));

    // Loaded paused part-way, then resumed and moved on.
    mpv.play("av://lavfi:sine=frequency=440:duration=5", 2.0, true, {});
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT_GE(mpv.position(), 1.9);
    EXPECT_LT(mpv.position(), 2.3);
    mpv.set_paused(false);
    EXPECT_TRUE(eventually([&] { return mpv.position() > 2.4; }));
    mpv.seek(4.5);
    EXPECT_TRUE(eventually([&] { return finished == 2; }));

    // A stream that cannot be opened is the track's failure, not the output's.
    mpv.play("http://127.0.0.1:9/nothing.flac", 0, false, {});
    EXPECT_TRUE(eventually([&] { return failed == 1; }));
    EXPECT_TRUE(mpv.ok());
  }
  EXPECT_EQ(lost, 0);  // quitting is not losing it
}

TEST(Mpv, MissingExecutable) {
  Mpv mpv({.executable = "/no/such/mpv"});
  EXPECT_FALSE(mpv.ok());
  EXPECT_FALSE(mpv.problem().empty());
}
