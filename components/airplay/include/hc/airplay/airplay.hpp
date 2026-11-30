#pragma once

// The AirPlay receiver (docs/architecture.md section 9.6, AirPlay): an iPhone, iPad, Mac or iTunes
// finds the device on the network (mDNS _raop._tcp) and plays on it over AirPlay 1 (RAOP): ALAC or
// PCM over RTP, AES encrypted, at the time the sender's clock gives, about 2 s after it was sent.
// This component plays it through components/audio (audio::sync_*), mixed to mono; shows what
// plays (title, artist, album, cover, position) and sends the controls (play, pause, next,
// previous, the volume) back to the sender (DACP). One sender at a time: a new one takes over.
// AirPlay 2 is not spoken (docs/architecture.md: why).
//
// Our own code, ported from the MIT-licensed RAOP receiver of squeezelite-esp32 (components/raop:
// philippe44; its RTP part after James Laird's HairTunes).
//
// Off until switched on (Settings, Sound; the web Player page). Its task runs the RTSP server and
// exists only while AirPlay is on; a session's audio has a task of its own. Every function here may
// be called from any task.

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "hc/formats/mp3_tags.hpp"

namespace hc::airplay {

// the RTSP port the senders connect to (RAOP's usual one)
constexpr uint16_t kPort = 5000;
// the RTSP listener, its connection and a new sender's that takes over, a session's three UDP
// sockets and a request to the sender's remote control: components/webserver/src/webserver.cpp
// counts them in its socket budget
constexpr uint8_t kSockets = 7;

enum class State : uint8_t {
    Off,       // switched off
    Waiting,   // on, no sender connected
    Connected, // a sender is connected, nothing plays here (paused, not yet started, or other music
               // took over)
    Playing,   // its audio plays here
};

enum class Command : uint8_t { Play, Pause, Toggle, Next, Previous, Stop };

struct Settings {
    bool enabled = false;
};

struct Status {
    State state = State::Off;
    Settings settings;
    // the sender: its address and what it says it is ("AirPlay/690.7.1", "iTunes/12.13")
    char sender[16] = {};
    char client[48] = {};
    // the sender's remote control was found: the controls go to it
    bool controls = false;
    // the track (its DMAP); empty without one
    char title[96] = {};
    char artist[64] = {};
    char album[64] = {};
    uint32_t position_ms = 0;
    // 0: not known
    uint32_t duration_ms = 0;
    // the sender's volume (0..100) and its mute
    uint8_t volume = 0;
    bool muted = false;
    // changes with every cover, 0: none
    uint32_t cover_serial = 0;
    // the stream: "ALAC", "PCM", empty without one
    char codec[8] = {};
    uint32_t rate = 0;
    uint8_t channels = 0;
    // for the console: the frames between the sender's playback point and the speaker, the
    // clock's round trip, the playout's last error (late is positive), the packets
    uint32_t latency_frames = 0;
    bool clock_synced = false;
    uint32_t round_trip_us = 0;
    int32_t error_us = 0;
    uint32_t packets = 0;
    uint32_t resends = 0;
    uint32_t recovered = 0;
    uint32_t lost = 0;
    uint32_t late = 0;
    uint32_t played_frames = 0;
    size_t stack_unused = 0;
    size_t stream_stack_unused = 0;
};

// What the device does about the sender's doing: called on the component's task, quick.
struct Events {
    // a stream starts to play here (the device's own player stops)
    void (*stream_start)() = nullptr;
    // the sender set the volume (0..100): the device's volume follows
    void (*volume)(uint8_t volume) = nullptr;
};

struct Config {
    // the name the senders show
    const char *name = nullptr;
    // the board, for the senders' device info
    const char *model = nullptr;
    // the device's volume at the start
    uint8_t volume = 0;
    Events events;
};

// After network::start: the task, and the RTSP server when AirPlay is on (stored settings).
esp_err_t start(const Config &config);

Settings settings();
// Applies at once (on: the senders find the device; off: the session ends and it goes) and is
// stored after a while (docs/architecture.md section 9.3).
void set_settings(const Settings &settings);

// A control to the sender; false without a session or without its remote control.
bool command(Command command);

// The device's volume changed (Settings, the web): the sender is told; a muted stream is heard
// again.
void set_volume(uint8_t volume);

// The session ends (an update starts): the sender is asked to pause and the connection closes.
void leave();

Status status();

// The cover of what plays (JPEG or PNG, as the sender sent it) and its serial
// (Status::cover_serial); empty without one.
formats::Cover cover(uint32_t &serial);

} // namespace hc::airplay
