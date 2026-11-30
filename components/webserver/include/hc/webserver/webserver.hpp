#pragma once

// The web server of the device (docs/ui/web/web-app.md, docs/architecture.md section 9.4).
//
// HTTP on port 80, on the Wi-Fi and the hotspot. On the hotspot it is a captive portal: a DNS
// responder answers every name with the hotspot address, the hotspot's DHCP announces the portal
// address (option 114), and a request for any other host is redirected to the portal, which is
// what makes a phone open the setup page by itself.
//
// Static files come from LittleFS (/fs/www, `file.gz` is served gzip encoded). Without them the
// built-in page is served.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "esp_err.h"
#include "hc/memory/large.hpp"

namespace hc::webserver {

// The Home Assistant connection as the web UI sees it.
struct HassStatus {
    // not_set_up, waiting_for_network, connecting, connected, token_rejected, disconnected
    const char *state;
    char url[128];
    bool token_set;
    char version[24];
    char error[96];
    uint32_t retry_in_s;
    uint32_t connected_s;
    // SHA-256 as hex: the certificate trusted on first use, and the one the last try refused;
    // empty: none
    char certificate[65];
    char refused_certificate[65];
    // the motion sensor's helper: "" no sensor, unknown, missing, found; and its entity ID
    const char *motion_helper;
    char motion_entity[48];
};

// a Home Assistant instance found on the network
struct HassFound {
    char name[48];
    char url[128];
    char version[24];
};

// What the web server needs of the Home Assistant connection, filled in `main` (the web server
// does not depend on it: the recovery app has none and passes nullptr).
struct HassAccess {
    void (*status)(HassStatus &out);
    // stores the URL and, unless empty, the token, and connects; an empty URL removes both. A new
    // token is tried with Home Assistant first (up to 10 s): rejected, nothing is stored
    esp_err_t (*set)(const char *url, const char *token, char *error, size_t error_size);
    void (*reconnect)();
    // trusts the certificate with this SHA-256 besides the bundle and connects; empty forgets it
    esp_err_t (*trust)(const char *fingerprint, char *error, size_t error_size);
    // searches the network (mDNS) for about 2 s, blocking
    size_t (*discover)(HassFound *out, size_t max);
    // The entity picker of the editor (docs/ui/web/web-dashboard-editor.md section 3), blocking for a few
    // seconds at most: Home Assistant's answer as JSON in a buffer of the large heap
    // (memory::allocate_large, the web server frees it), null with `error` set. `entities`: the
    // entities of `domain` (empty: all) whose id or name contains `query`; `entity`: the details of
    // one, `entity_id` is valid.
    char *(*entities)(const char *domain, const char *query, size_t &length, char *error, size_t error_size);
    char *(*entity)(const char *entity_id, size_t &length, char *error, size_t error_size);
    // The folder picker of a media tile: the subfolders of the media library's folder `id` (empty:
    // the top) as {"title", "folders": [[id, title], ...]}, blocking up to 10 s; null with `error`.
    char *(*media)(const char *id, size_t &length, char *error, size_t error_size);
};

// One uploaded file of a dashboard import: its path inside the folder and its text.
struct DashboardFile {
    const char *path;
    size_t path_length;
    const char *text;
    size_t text_length;
};

enum class DashboardResult : uint8_t {
    Ok,
    Conflict, // 409: the dashboard changed since the revision of the request
    Invalid,  // 400: the text is not a valid dashboard, `error` says where
    Failed,   // 500: the file system or the memory failed
};

// What a save or a check of the dashboard in JSON answers.
struct DashboardSaved {
    uint32_t revision;
    // where the tile of a problem stands: its index in each level of tile lists; 0 entries: none
    uint16_t path[8];
    uint8_t path_length;
    // Ok: the dashboard as stored (or checked), with the ids of new tiles and the cells of every
    // tile; free it with `release`
    char *json;
    size_t json_length;
};

struct DashboardInfo {
    uint32_t revision;
    uint32_t pages;
    uint32_t tiles;
    // top-level keys of hass.yaml that neither the dashboard nor a settings section reads
    // ("weather"), comma separated
    char other_keys[96];
    // the settings sections of hass.yaml that were (or would be) applied ("hass, camera")
    char settings[96];
    // what the user should know about them ("camera: the stream stays off until it has a login"),
    // "; " between two
    char notes[256];
};

// What the web server needs of the dashboard, filled in `main` (the recovery app has no
// dashboard and passes nullptr). Texts are in buffers of the large heap, freed with `release`.
struct DashboardAccess {
    // the stored dashboard as JSON or YAML; null without one, `error` is then set when the stored
    // file could not be used
    char *(*export_json)(size_t &length, char *error, size_t error_size);
    char *(*export_yaml)(size_t &length);
    void (*release)(char *text);
    // replaces the dashboard if the stored revision is `expected_revision` (0 without one), or
    // only checks it
    DashboardResult (*save_json)(const char *text, size_t length, uint32_t expected_revision, bool check_only,
                                 DashboardSaved &out, char *error, size_t error_size);
    // replaces the dashboard with the import of the files, or only checks them
    DashboardResult (*import_yaml)(const DashboardFile *files, size_t count, bool check_only, DashboardInfo &out,
                                   char *error, size_t error_size);
    // the icon names a tile may use (besides "none"), nullptr after the last
    const char *(*icon_name)(size_t index);
    // the time zone names a clock tile may use (core::time_zone_name), empty after the last
    std::string_view (*zone_name)(size_t index);
    // the screen the dashboard is drawn on, in landscape, and the gap between its tiles (the
    // editor's preview is this screen)
    void (*screen)(const char *&name, uint16_t &width, uint16_t &height, uint8_t &tile_gap);
};

// What a backup import found and did, one line of text each (hc/config/backup.hpp).
struct BackupReport {
    // the import is refused when there is one
    memory::Vector<memory::String> problems;
    // unknown sections and fields
    memory::Vector<memory::String> ignored;
    // what the user should know ("network: Office needs its password")
    memory::Vector<memory::String> notes;
    // the sections that were in the file
    memory::Vector<memory::String> sections;
};

// The backup of the settings and the dashboard in one YAML file, filled in `main` (the recovery
// app has none and passes nullptr; it gets the device back on the network, the import follows in
// the main firmware).
struct BackupAccess {
    // the file with the settings, the dashboard or both
    memory::String (*export_file)(bool settings, bool dashboard);
    // checks `text` and, unless `check_only`, imports it when the check found no problem
    BackupReport (*import_file)(std::string_view text, bool check_only);
};

// The camera's web stream as the web UI sees it (docs/ui/web/web-app.md section 4, Camera); the picture
// itself is set on the screen, it needs the preview.
constexpr size_t kCameraLoginSize = 33;

struct CameraStream {
    bool enabled;
    bool half;            // half the sensor's width and height
    uint8_t max_fps;      // 5, 10, 15 or 30
    uint8_t quality;      // JPEG, 30 to 95
    char username[kCameraLoginSize];
    bool password_set;
    uint16_t width;       // the sensor's frame
    uint16_t height;
};

// What the web server needs of the camera, filled in `main` on a board with one (nullptr: no
// camera, and no Camera page).
struct CameraAccess {
    void (*stream)(CameraStream &out);
    // `password` nullptr keeps the stored one; an empty username removes the login. false with
    // `error` set: the stream cannot be on without a username and a password.
    bool (*set_stream)(const CameraStream &stream, const char *password, char *error, size_t error_size);
};

// The media player as the web UI's Player page sees it (docs/ui/web/web-app.md section 4, Player),
// the same one the screen's Player page shows.
struct PlayerStatus {
    // idle, playing, paused, failed, buffering, interrupted
    const char *state;
    uint32_t position_ms;
    uint32_t duration_ms; // 0 while it is not known
    // the item in the queue (0-based) and how many there are; 0: nothing queued
    uint16_t index;
    uint16_t count;
    bool shuffle;
    // off, all, one
    const char *repeat;
    uint8_t volume; // 0 to 100
    char title[96];
    char artist[64];
    char album[64];
    // the last item that was skipped and why; the counter changes with every one
    char error[96];
    uint32_t error_serial;
    // changes when the cover of what plays changes; 0: none
    uint32_t cover_serial;
    // what the page shows and controls: "device" (the device's own player), "music_assistant"
    // (Sendspin, components/sendspin) or "airplay" (components/airplay)
    const char *source;
    // Music Assistant's group the device plays in, empty for the device's own player
    char group[65];
    bool can_seek;
    // Music Assistant takes "switch": the device goes to the next group that plays
    bool can_switch;
    // Music Assistant or the AirPlay sender muted the device
    bool muted;
};

enum class PlayerCommand : uint8_t { Toggle, Next, Previous, Stop, Switch };

// What the web server needs of the player, filled in `main` with CONFIG_HC_UI_PLAYER (nullptr:
// no player, and no Player page).
struct PlayerAccess {
    void (*status)(PlayerStatus &out);
    // the titles of up to `max` items that come next
    memory::Vector<memory::String> (*upcoming)(size_t max);
    void (*command)(PlayerCommand command);
    void (*seek)(uint32_t ms);
    void (*set_shuffle)(bool shuffle);
    // 0 off, 1 all, 2 one
    void (*set_repeat)(uint8_t repeat);
    // the volume of the device, stored as the Sound page's
    void (*set_volume)(uint8_t volume);
    // the cover of the tags as it is in the file, in a buffer of the large heap (the web server
    // frees it), its type in `mime` ("image/jpeg"); null without one
    char *(*cover)(size_t &length, char *mime, size_t mime_size);
};

// Music Assistant's player (Sendspin, docs/home-assistant/music-assistant.md) as the card of the
// web UI's Player page shows it. The pairing code is not here: it shows on the screen only.
struct SendspinStatus {
    // off, waiting, pairing, not_paired, connected
    const char *state;
    bool enabled;
    // any Music Assistant may play without pairing
    bool unpaired;
    bool paired;
    char server[65];
    char group[65];
    // the stream that plays here: "FLAC", "PCM", empty without one
    char codec[8];
    uint32_t rate;
    uint8_t channels;
    // the delay Music Assistant set for the device
    uint16_t delay_ms;
};

// Filled in `main` with CONFIG_HC_SENDSPIN (nullptr: no Sendspin, and no card).
struct SendspinAccess {
    void (*status)(SendspinStatus &out);
    // on or off, unpaired access; stored like the screen's switches
    void (*set)(bool enabled, bool unpaired);
    // every Music Assistant paired with the device has to pair again
    void (*forget)();
};

// The AirPlay receiver (components/airplay, docs/home-assistant/airplay.md) as the card of the web
// UI's Player page shows it.
struct AirplayStatus {
    // off, waiting, connected, playing
    const char *state;
    bool enabled;
    // the sender: its address and what it says it is
    char sender[16];
    char client[48];
    // the sender's remote control was found: the Player page's controls go to it
    bool controls;
    // the stream: "ALAC", "PCM", empty without one
    char codec[8];
    uint32_t rate;
    uint8_t channels;
};

// Filled in `main` with CONFIG_HC_AIRPLAY (nullptr: no AirPlay, and no card).
struct AirplayAccess {
    void (*status)(AirplayStatus &out);
    // on or off; stored like the screen's switch
    void (*set)(bool enabled);
};

struct Config {
    const char *device_name;
    const HassAccess *hass = nullptr;
    const DashboardAccess *dashboard = nullptr;
    const BackupAccess *backup = nullptr;
    // the Time page's API (/api/time, platform/time_sync.hpp); the recovery app keeps no time
    bool time = false;
    const CameraAccess *camera = nullptr;
    // registers more routes on the server (an httpd_handle_t), before the files take the rest:
    // the camera's routes (components/camera); up to 2
    void (*add_routes)(void *server) = nullptr;
    const PlayerAccess *player = nullptr;
    const SendspinAccess *sendspin = nullptr;
    const AirplayAccess *airplay = nullptr;
};

// Starts the server and the DNS responder. The network component has to be started.
esp_err_t start(const Config &config);

// Removes the web UI login (Settings on the screen, docs/ui/lvgl/lvgl-settings.md section 3): the web UI is
// open in setup mode until a new login is created.
esp_err_t reset_login();

// The web UI login from a file (the backup file and the dashboard import, docs/ui/web/web-app.md
// section 4): checks `username` and `password` like the setup page, and with `apply` stores them
// in place of the login there is. That ends every session, the browser that sent the file
// included. false with `error` filled when they are not usable or cannot be stored.
bool import_login(const char *username, const char *password, bool apply, char *error, size_t error_size);

} // namespace hc::webserver
