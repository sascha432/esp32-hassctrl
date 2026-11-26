#pragma once

// The Sendspin player for Music Assistant (docs/architecture.md section 9.6, Sendspin): Music
// Assistant finds the device on the network (mDNS _sendspin._tcp) and plays on it, in step with its
// other speakers. The Open Home Foundation's sendspin-cpp speaks the protocol (Noise encryption,
// pairing, clock sync), decodes FLAC and PCM and keeps the audio in step; this component plays what
// it decodes through components/audio (audio::sync_*), shows what plays (title, artist, album,
// cover, position, group) and sends the controls (play, pause, next, seek, shuffle, repeat, switch
// group) back to the server.
//
// Off until switched on (Settings, Sound; the web Player page). Pairing: Music Assistant asks for a
// code the screen shows; "allow unpaired" lets any Music Assistant play without one. Its own task
// runs the library's main loop; every function here may be called from any task.

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "hc/formats/mp3_tags.hpp"

namespace hc::sendspin {

// the TCP port the server connects to (Sendspin's recommended one)
constexpr uint16_t kPort = 8928;
// the WebSocket server's connections (one in use, two a server opens before the handshake), plus
// the 3 sockets every esp_http_server takes itself: components/webserver/src/webserver.cpp counts
// them in its socket budget
constexpr uint8_t kConnections = 3;
constexpr uint8_t kSockets = kConnections + 3;

enum class State : uint8_t {
    Off,       // switched off
    Waiting,   // on, no server connected
    Pairing,   // a server pairs: the code shows (pairing_code)
    NotPaired, // a server is connected that may not play: it has to pair (unpaired access is off)
    Connected, // a server is connected and may play
};

enum class Repeat : uint8_t { Off, All, One };

// What the device can ask the server to do (the controller role). The server says which it takes
// now (Status::commands, a bit per command).
enum class Command : uint8_t {
    Play,
    Pause,
    Stop,
    Next,
    Previous,
    Seek, // value: the position, ms
    Shuffle,
    Unshuffle,
    RepeatOff,
    RepeatOne,
    RepeatAll,
    Switch, // the next group that plays, or the device's own
};

constexpr uint32_t bit(Command command)
{
    return 1u << static_cast<uint8_t>(command);
}

struct Settings {
    bool enabled = false;
    // any Music Assistant may play without pairing
    bool unpaired = false;
};

struct Status {
    State state = State::Off;
    Settings settings;
    // the connection is a paired one
    bool paired = false;
    // a stream plays here: the Player page shows it, not the device's own player
    bool streaming = false;
    // the group plays (it may play elsewhere while this device's stream ended)
    bool group_playing = false;
    char server[65] = {};
    char group[65] = {};
    // the track (the metadata role); empty without one
    char title[96] = {};
    char artist[64] = {};
    char album[64] = {};
    uint32_t position_ms = 0;
    // 0: not known, or a live stream
    uint32_t duration_ms = 0;
    // the track is paused (its playback speed 0)
    bool paused = false;
    bool shuffle = false;
    Repeat repeat = Repeat::Off;
    // the commands the server takes now, bit(Command)
    uint32_t commands = 0;
    // the furthest a seek may go, 0: no seek
    uint32_t seek_max_ms = 0;
    uint8_t volume = 0;
    bool muted = false;
    // the delay Music Assistant set for this player
    uint16_t delay_ms = 0;
    // "482 913" while a pairing code shows, else empty
    char pairing_code[8] = {};
    // changes with every cover, 0: none
    uint32_t cover_serial = 0;
    // the stream: "FLAC", "PCM", empty without one
    char codec[8] = {};
    uint32_t rate = 0;
    uint8_t channels = 0;
    uint8_t bits = 0;
    // for the console: the clock filter's error (µs) once it synced, the frames the audio task
    // reported played (under a sound: dropped), the frames still queued for it
    bool clock_synced = false;
    float clock_error_us = 0.0f;
    uint32_t played_frames = 0;
    size_t queued_frames = 0;
    size_t stack_unused = 0;
};

// What the device does about the server's doing: called on the component's task, quick.
struct Events {
    // a stream starts (it plays already: the device's own player stops)
    void (*stream_start)() = nullptr;
    // the server set the volume (0..100): the device's volume follows
    void (*volume)(uint8_t volume) = nullptr;
    // a pairing code shows ("482 913"), or no longer ("")
    void (*pairing_code)(const char *code) = nullptr;
};

struct Config {
    // the name Music Assistant shows; product and version for its device info
    const char *name = nullptr;
    const char *product = nullptr;
    const char *version = nullptr;
    // the device's volume at the start
    uint8_t volume = 0;
    Events events;
};

// After network::start: the task, and the client when Sendspin is on (stored settings).
esp_err_t start(const Config &config);

Settings settings();
// Applies at once (on: the server starts and Music Assistant finds the device; off: it goes) and
// is stored after a while (docs/architecture.md section 9.3).
void set_settings(const Settings &settings);

// Every Music Assistant paired with the device has to pair again.
void forget_pairings();

// A control to the server; false when it does not take it now (Status::commands) or nothing is
// connected.
bool command(Command command, uint32_t value = 0);

// The device's volume changed (Settings, the web): the server is told; a muted player is no
// longer muted.
void set_volume(uint8_t volume);

// The device leaves its group (an update starts): the group plays on elsewhere, Music Assistant
// can take the device again.
void leave();

Status status();

// The cover of what plays (a JPEG, as the server sent it) and its serial (Status::cover_serial);
// empty without one.
formats::Cover cover(uint32_t &serial);

} // namespace hc::sendspin
