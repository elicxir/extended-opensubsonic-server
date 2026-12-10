// Mpv: an Output that plays through an mpv child process, driven over its JSON IPC
// (a named pipe on Windows, a Unix socket elsewhere).
//
// mpv's playlist holds at most two entries, the current track and the next one; mpv
// moves between them by itself (gapless) and the played entry is then dropped.
// Stream URLs carry the API key, so they go over the pipe, never on the command line.
// mpv ends with the application, even when the application crashes (a job object on
// Windows, the parent-death signal on Linux).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "eos/client/output.h"

namespace eos::client {

struct MpvOptions {
  std::string executable;              // empty: Mpv::find_executable()
  std::string client_name = "libeos";  // --audio-client-name (shown by the system mixer)
  int volume = 100;
  bool muted = false;
  std::string replay_gain = "track";   // track, album, off (from the file's tags)
  double preamp_db = 0;
  double fallback_db = 0;              // for a file without ReplayGain tags (and always while "off")
  std::string audio_device = "auto";   // an id from audio_devices()
  std::vector<std::string> extra_args;  // more mpv options, e.g. "--audio-buffer=0.5"
};

struct AudioDevice {
  std::string id, name;
};

class Mpv : public Output {
 public:
  // mpv on PATH (mpv.exe on Windows), or EOS_MPV when it is set. Empty when there is none.
  static std::string find_executable();

  // Starts mpv. When it cannot, ok() is false and problem() says why.
  explicit Mpv(MpvOptions options = {});
  ~Mpv() override;  // quits mpv
  Mpv(const Mpv&) = delete;
  Mpv& operator=(const Mpv&) = delete;

  bool ok() const override;
  std::string problem() const override;
  void play(const std::string& url, double start_seconds, bool paused, const TrackInfo& info) override;
  void set_next(const std::string& url, const TrackInfo& info) override;
  void set_paused(bool paused) override;
  void seek(double seconds) override;
  void stop() override;
  void set_volume(int percent) override;
  void set_muted(bool muted) override;
  double position() const override;
  double duration() const override;

  // "track", "album" or "off"; preamp in dB. fallback_db is the gain for a file without
  // ReplayGain tags; mpv applies it even while the mode is "off", so pass 0 then.
  // A track handed over with TrackInfo::tagless plays at its own gain_db instead.
  void set_replay_gain(const std::string& mode, double preamp_db, double fallback_db = 0);
  void set_audio_device(const std::string& id);  // "auto": the system default
  // The devices mpv can play to (without "auto").
  std::vector<AudioDevice> audio_devices() const;
  // Called (on mpv's thread) when the device list changes.
  void on_audio_devices_changed(std::function<void()> f);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace eos::client
