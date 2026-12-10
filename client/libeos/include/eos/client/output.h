// Output: something that can play a stream for Player. libeos has one (Mpv, mpv.h);
// an application may add its own (kleulir: the Windows media player, when there is
// no mpv).
//
// An Output plays "the current track" and can be told which one follows, so the
// change happens inside it without a gap. It knows nothing of the queue or the
// server: Player hands it ready URLs.
#pragma once

#include <functional>
#include <mutex>
#include <string>

namespace eos::client {

// For an output that shows the track somewhere (the system's media display), or
// cannot read ReplayGain tags itself.
struct TrackInfo {
  std::string track_id;
  std::string title, artist, album;
  std::string cover_url;  // carries the API key, like the stream URL
  double gain_db = 0;     // the volume change to apply; mpv reads the tags instead
  // The stream carries no ReplayGain tags (the server transcoded it): an output that
  // reads tags applies gain_db instead.
  bool tagless = false;
};

// What an Output reports. Called on the output's own thread.
struct OutputEvents {
  std::function<void()> advanced;  // the current track ended and the next one is now playing
  std::function<void()> finished;  // the current track ended and nothing followed it
  std::function<void(const std::string& reason)> failed;  // the current track could not be played
  std::function<void(const std::string& reason)> lost;    // the output itself went away (mpv exited)
};

class Output {
 public:
  virtual ~Output() = default;

  // false when it cannot play (not set up, or gone); problem() says why.
  virtual bool ok() const = 0;
  virtual std::string problem() const = 0;

  // Loads `url` and starts it at `start_seconds`; `paused` loads it without sound.
  virtual void play(const std::string& url, double start_seconds, bool paused, const TrackInfo& info) = 0;
  // The track to go on with when the current one ends. An empty url: none.
  virtual void set_next(const std::string& url, const TrackInfo& info) = 0;
  virtual void set_paused(bool paused) = 0;
  virtual void seek(double seconds) = 0;
  virtual void stop() = 0;
  virtual void set_volume(int percent) = 0;  // 0..100
  virtual void set_muted(bool muted) = 0;

  // Of the current track, in seconds. 0 when nothing is loaded or not yet known.
  virtual double position() const = 0;
  virtual double duration() const = 0;

  // Player sets these; safe to call from any thread.
  void set_events(OutputEvents events) {
    std::lock_guard lock(events_mutex_);
    events_ = std::move(events);
  }

 protected:
  // For implementations: report an event (a copy is called, outside the lock).
  void emit_advanced() { call(&OutputEvents::advanced); }
  void emit_finished() { call(&OutputEvents::finished); }
  void emit_failed(const std::string& reason) { call(&OutputEvents::failed, reason); }
  void emit_lost(const std::string& reason) { call(&OutputEvents::lost, reason); }

 private:
  template <class F, class... A>
  void call(F OutputEvents::*which, const A&... args) {
    F f;
    {
      std::lock_guard lock(events_mutex_);
      f = events_.*which;
    }
    if (f) f(args...);
  }

  std::mutex events_mutex_;
  OutputEvents events_;
};

}  // namespace eos::client
