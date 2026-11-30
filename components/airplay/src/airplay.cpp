#include "hc/airplay/airplay.hpp"

// The RTSP side after squeezelite-esp32's components/raop/raop.c (MIT, philippe44): the methods,
// the challenge, the TXT record, SET_PARAMETER's volume, progress, metadata and cover.

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>

#include "clock.hpp"
#include "crypto.hpp"
#include "dacp.hpp"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hc/network/network.hpp"
#include "hc/platform/settings.hpp"
#include "lwip/sockets.h"
#include "mdns.h"
#include "protocol.hpp"
#include "soc/soc_caps.h"
#include "stream.hpp"

namespace hc::airplay {

namespace {

using namespace detail;

constexpr const char *kTag = "airplay";
constexpr const char *kNamespace = "airplay";
constexpr const char *kSettingsKey = "settings";

// The task: the RTSP server and its session, the remote control, the RSA work of a session's
// start. It exists only while AirPlay is on; its stack in PSRAM (it writes no flash: the settings
// go through set_blob_later, docs/architecture.md section 9.3). Below the stream's task and the
// audio task (5): what it does can wait a little. Its stack holds a request's head, the answer and
// PSA's RSA work (console `airplay` shows what is left).
constexpr uint32_t kStackSize = 8192;
constexpr UBaseType_t kPriority = 4;
// without a server the task only waits for a message
constexpr TickType_t kIdleTicks = pdMS_TO_TICKS(500);
constexpr int kSelectUs = 50000;
constexpr size_t kQueueLength = 8;
// A request's buffer (PSRAM): it grows with a request up to kMaxRequest; a longer body (a huge
// cover) is read and dropped.
constexpr size_t kFirstBuffer = 4096;
constexpr size_t kMaxRequest = 768 * 1024;
// when other music took the stream over and the sender was asked to pause: without its FLUSH
// in this time the session ends
constexpr int64_t kPauseWaitUs = 3000000;

enum class MsgType : uint8_t { Settings, Command, Volume, Leave };

struct Msg {
    MsgType type;
    Command command;
    uint8_t value;
    Settings settings;
};

Config g_config;
QueueHandle_t g_queue = nullptr;
// the task while it runs; created and ended under g_task_mutex
std::mutex g_task_mutex;
TaskHandle_t g_task = nullptr;

// what the other tasks read: under g_mutex, filled by the task
std::mutex g_mutex;
EXT_RAM_BSS_ATTR Status g_status;
formats::Cover g_cover;
uint32_t g_cover_serial = 0;

// the task's own
Settings g_settings;
std::atomic<uint8_t> g_volume{0};
// the sender's last volume (0..100): the device's volume the sender set is not sent back
uint8_t g_sender_volume = 255;
int g_listener = -1;
bool g_announced = false;
Rsa g_rsa;
uint8_t g_mac[6] = {};

struct Session {
    int socket = -1;
    // the sender's address and ours on the connection (network order)
    uint32_t peer = 0;
    uint32_t local = 0;
    char *buffer = nullptr;
    size_t capacity = 0;
    size_t used = 0;
    // the bytes of a body too long for the buffer still to be dropped
    size_t discard = 0;
    stream::Config config;
    bool announced = false;
    // the stream played (for stream_start's edge)
    bool playing = false;
    // when other music took over and the sender was asked to pause, 0: not
    int64_t pause_asked_us = 0;
    // SET_PARAMETER's progress: the track's RTP times at its start and end
    uint32_t start_rtp = 0;
    uint32_t end_rtp = 0;
    bool has_progress = false;
};

Session g_session;

// ------------------------------------------------------------------------------------- storage

Settings load_settings()
{
    Settings settings{};
    uint8_t stored = 0;
    size_t size = sizeof(stored);
    platform::Settings nvs(kNamespace, platform::Settings::Mode::Read);
    if (nvs.ok() && nvs.get_blob(kSettingsKey, &stored, size) == ESP_OK && size == sizeof(stored)) {
        settings.enabled = stored != 0;
    }
    return settings;
}

void store_settings(const Settings &settings)
{
    const uint8_t stored = settings.enabled ? 1 : 0;
    platform::set_blob_later(kNamespace, kSettingsKey, &stored, sizeof(stored));
}

// ------------------------------------------------------------------------------------- status

void copy(char *out, size_t size, std::string_view text)
{
    const size_t length = std::min(text.size(), size - 1);
    std::memcpy(out, text.data(), length);
    out[length] = 0;
}

void clear_track()
{
    std::lock_guard lock(g_mutex);
    g_status.title[0] = 0;
    g_status.artist[0] = 0;
    g_status.album[0] = 0;
    g_status.position_ms = 0;
    g_status.duration_ms = 0;
    g_cover = {};
    g_status.cover_serial = 0;
}

void set_state(State state)
{
    std::lock_guard lock(g_mutex);
    g_status.state = state;
}

// the stream's numbers, the state from them, the position from the progress
void refresh()
{
    const stream::Stats stats = stream::stats();
    std::lock_guard lock(g_mutex);
    if (g_status.state == State::Connected || g_status.state == State::Playing) {
        g_status.state = stats.playing ? State::Playing : State::Connected;
    }
    g_status.controls = dacp::found();
    g_status.clock_synced = stats.clock_synced;
    g_status.round_trip_us = stats.round_trip_us;
    g_status.latency_frames = stats.latency_frames;
    g_status.error_us = stats.error_us;
    g_status.packets = stats.packets;
    g_status.resends = stats.resends;
    g_status.recovered = stats.recovered;
    g_status.lost = stats.lost;
    g_status.late = stats.late;
    g_status.played_frames = stats.played_frames;
    g_status.stream_stack_unused = stats.stack_unused;
    g_status.stack_unused = uxTaskGetStackHighWaterMark(nullptr);
    if (g_session.has_progress && stats.rtp_now != 0 && g_status.rate != 0) {
        const uint32_t played = stats.rtp_now - g_session.start_rtp;
        const uint32_t length = g_session.end_rtp - g_session.start_rtp;
        if (played <= length) {
            g_status.position_ms = static_cast<uint32_t>(static_cast<uint64_t>(played) * 1000 / g_status.rate);
        }
    }
}

// ------------------------------------------------------------------------------------- mDNS

// "AABBCCDDEEFF@name": the MAC in the name is the one the challenge's answer carries
void announce(bool on)
{
    if (on == g_announced) {
        return;
    }
    if (on) {
        char instance[96];
        std::snprintf(instance, sizeof(instance), "%02X%02X%02X%02X%02X%02X@%s", g_mac[0], g_mac[1], g_mac[2], g_mac[3],
                      g_mac[4], g_mac[5], g_config.name);
        // what AirPlay 1 senders look for (shairport-sync's classic record); "am" is the model
        mdns_txt_item_t txt[] = {
            {"txtvers", "1"}, {"ch", "2"},      {"cn", "0,1"}, {"et", "0,1"},   {"ek", "1"},    {"md", "0,1,2"},
            {"sv", "false"},  {"da", "true"},   {"sr", "44100"}, {"ss", "16"},  {"pw", "false"}, {"vn", "65537"},
            {"tp", "UDP"},    {"vs", "130.14"}, {"sm", "false"}, {"am", g_config.model != nullptr ? g_config.model : "hassctrl"},
        };
        const esp_err_t err = mdns_service_add(instance, "_raop", "_tcp", kPort, txt, std::size(txt));
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS service: %s", esp_err_to_name(err));
            return;
        }
    } else {
        mdns_service_remove("_raop", "_tcp");
    }
    g_announced = on;
}

// ------------------------------------------------------------------------------------- session

void end_session(const char *why)
{
    if (g_session.socket < 0 && !stream::is_open()) {
        return;
    }
    stream::close();
    dacp::stop();
    if (g_session.socket >= 0) {
        ::close(g_session.socket);
        ESP_LOGI(kTag, "session ends: %s", why);
    }
    heap_caps_free(g_session.buffer);
    g_session = Session{};
    clear_track();
    std::lock_guard lock(g_mutex);
    g_status.state = State::Waiting;
    g_status.sender[0] = 0;
    g_status.client[0] = 0;
    g_status.codec[0] = 0;
    g_status.rate = 0;
    g_status.channels = 0;
    g_status.muted = false;
}

bool grow(size_t wanted)
{
    if (wanted <= g_session.capacity) {
        return true;
    }
    size_t capacity = std::max(g_session.capacity * 2, kFirstBuffer);
    while (capacity < wanted) {
        capacity *= 2;
    }
    capacity = std::min(capacity, kMaxRequest);
    if (capacity < wanted) {
        return false;
    }
    auto *buffer = static_cast<char *>(heap_caps_realloc(g_session.buffer, capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buffer == nullptr) {
        return false;
    }
    g_session.buffer = buffer;
    g_session.capacity = capacity;
    return true;
}

// An answer: the status line, CSeq and what every answer has, the method's headers, a body.
class Response {
public:
    int code = 200;
    const char *reason = "OK";

    void add(const char *name, const char *format, ...) __attribute__((format(printf, 3, 4)))
    {
        if (length_ >= sizeof(headers_)) {
            return;
        }
        int n = std::snprintf(headers_ + length_, sizeof(headers_) - length_, "%s: ", name);
        if (n > 0) {
            length_ += static_cast<size_t>(n);
        }
        va_list args;
        va_start(args, format);
        n = length_ < sizeof(headers_) ? std::vsnprintf(headers_ + length_, sizeof(headers_) - length_, format, args) : 0;
        va_end(args);
        if (n > 0) {
            length_ += static_cast<size_t>(n);
        }
        n = length_ < sizeof(headers_) ? std::snprintf(headers_ + length_, sizeof(headers_) - length_, "\r\n") : 0;
        if (n > 0) {
            length_ += static_cast<size_t>(n);
        }
        length_ = std::min(length_, sizeof(headers_) - 1);
    }

    void set_body(const char *type, const char *text)
    {
        type_ = type;
        copy(body_, sizeof(body_), text);
    }

    bool send(int socket, std::string_view cseq) const
    {
        char head[sizeof(headers_) + 256];
        int n = std::snprintf(head, sizeof(head),
                              "RTSP/1.0 %d %s\r\nCSeq: %.*s\r\nServer: AirTunes/105.1\r\n"
                              "Audio-Jack-Status: connected; type=analog\r\n%s",
                              code, reason, static_cast<int>(cseq.size()), cseq.data(), headers_);
        const size_t body = std::strlen(body_);
        if (body > 0 && n > 0 && static_cast<size_t>(n) < sizeof(head)) {
            n += std::snprintf(head + n, sizeof(head) - static_cast<size_t>(n), "Content-Type: %s\r\nContent-Length: %u\r\n",
                               type_, static_cast<unsigned>(body));
        }
        if (n <= 0 || static_cast<size_t>(n) + 2 >= sizeof(head)) {
            return false;
        }
        n += std::snprintf(head + n, sizeof(head) - static_cast<size_t>(n), "\r\n");
        return ::send(socket, head, n, 0) == n && (body == 0 || ::send(socket, body_, body, 0) == static_cast<int>(body));
    }

private:
    char headers_[512] = {};
    size_t length_ = 0;
    const char *type_ = "";
    char body_[64] = {};
};

void on_volume(float db)
{
    const bool muted = db <= kMuteDb + 1.0f;
    stream::set_muted(muted);
    uint8_t volume = 0;
    {
        std::lock_guard lock(g_mutex);
        g_status.muted = muted;
        volume = g_status.volume;
    }
    if (muted) {
        return;
    }
    volume = volume_percent(db);
    g_sender_volume = volume;
    g_volume.store(volume);
    {
        std::lock_guard lock(g_mutex);
        g_status.volume = volume;
    }
    if (g_config.events.volume != nullptr) {
        g_config.events.volume(volume);
    }
}

void on_cover(std::string_view type, std::string_view body)
{
    if (body.empty()) {
        std::lock_guard lock(g_mutex);
        g_cover = {};
        g_status.cover_serial = 0;
        return;
    }
    auto *data = static_cast<uint8_t *>(heap_caps_malloc_prefer(body.size(), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                                MALLOC_CAP_DEFAULT));
    if (data == nullptr) {
        return;
    }
    std::memcpy(data, body.data(), body.size());
    formats::Cover cover;
    cover.data = std::shared_ptr<uint8_t>(data, [](uint8_t *p) { heap_caps_free(p); });
    cover.size = body.size();
    cover.mime = type.find("png") != std::string_view::npos ? "image/png" : "image/jpeg";
    std::lock_guard lock(g_mutex);
    g_cover = std::move(cover);
    g_status.cover_serial = ++g_cover_serial == 0 ? ++g_cover_serial : g_cover_serial;
}

void on_set_parameter(const Request &request, std::string_view body)
{
    const std::string_view type = request.header("Content-Type");
    if (type.substr(0, 15) == "text/parameters") {
        float db = 0.0f;
        if (parameter_float(body, "volume", db)) {
            on_volume(db);
        }
        uint32_t start = 0;
        uint32_t now = 0;
        uint32_t end = 0;
        if (parse_progress(body, start, now, end)) {
            g_session.start_rtp = start;
            g_session.end_rtp = end;
            g_session.has_progress = true;
            const uint32_t rate = g_session.config.announce.rate;
            std::lock_guard lock(g_mutex);
            g_status.duration_ms = rate == 0 ? 0 : static_cast<uint32_t>(static_cast<uint64_t>(end - start) * 1000 / rate);
            g_status.position_ms = rate == 0 ? 0 : static_cast<uint32_t>(static_cast<uint64_t>(now - start) * 1000 / rate);
        }
    } else if (type == "application/x-dmap-tagged") {
        Track track;
        if (parse_dmap(body, track)) {
            std::lock_guard lock(g_mutex);
            copy(g_status.title, sizeof(g_status.title), track.title);
            copy(g_status.artist, sizeof(g_status.artist), track.artist);
            copy(g_status.album, sizeof(g_status.album), track.album);
            ESP_LOGI(kTag, "track: '%s', '%s', '%s'", g_status.title, g_status.artist, g_status.album);
        }
    } else if (type == "image/jpeg" || type == "image/png") {
        on_cover(type, body);
    } else if (type == "image/none") {
        on_cover(type, {});
    }
}

void on_announce(const Request &request, std::string_view body, Response &response)
{
    Announce announce;
    if (!parse_announce(body, announce)) {
        response.code = 415;
        response.reason = "Unsupported Media Type";
        ESP_LOGW(kTag, "ANNOUNCE: no codec that plays here");
        return;
    }
    stream::close();
    stream::Config config;
    config.announce = announce;
    if (!announce.rsaaeskey.empty()) {
        if (!g_rsa.unwrap(announce.rsaaeskey, config.key) || base64_decode(announce.aesiv, config.iv, sizeof(config.iv)) != 16) {
            response.code = 400;
            response.reason = "Bad Request";
            ESP_LOGW(kTag, "ANNOUNCE: the AES key does not unwrap");
            return;
        }
        config.encrypted = true;
    }
    // views into the request: gone with it
    config.announce.rsaaeskey = {};
    config.announce.aesiv = {};
    g_session.config = config;
    g_session.announced = true;

    char dacp_id[24];
    char remote[24];
    copy(dacp_id, sizeof(dacp_id), request.header("DACP-ID"));
    copy(remote, sizeof(remote), request.header("Active-Remote"));
    dacp::start(dacp_id, remote, g_session.peer);
    std::lock_guard lock(g_mutex);
    copy(g_status.client, sizeof(g_status.client), request.header("User-Agent"));
    copy(g_status.codec, sizeof(g_status.codec), announce.codec == Codec::Alac ? "ALAC" : "PCM");
    g_status.rate = announce.rate;
    g_status.channels = announce.channels;
}

void on_setup(const Request &request, Response &response)
{
    const std::string_view transport = request.header("Transport");
    uint32_t control = 0;
    uint32_t timing = 0;
    if (!g_session.announced || !header_number(transport, "control_port", control) ||
        !header_number(transport, "timing_port", timing)) {
        response.code = 455;
        response.reason = "Method Not Valid in This State";
        return;
    }
    g_session.config.sender_ip = g_session.peer;
    g_session.config.control_port = static_cast<uint16_t>(control);
    g_session.config.timing_port = static_cast<uint16_t>(timing);
    stream::Ports ports;
    if (!stream::open(g_session.config, ports)) {
        response.code = 503;
        response.reason = "Service Unavailable";
        return;
    }
    response.add("Transport", "RTP/AVP/UDP;unicast;mode=record;server_port=%u;control_port=%u;timing_port=%u",
                 ports.audio, ports.control, ports.timing);
    response.add("Session", "1");
    set_state(State::Connected);
}

void rtp_info(const Request &request, uint16_t &seq, uint32_t &rtp)
{
    const std::string_view info = request.header("RTP-Info");
    uint32_t value = 0;
    seq = header_number(info, "seq", value) ? static_cast<uint16_t>(value) : 0;
    rtp = header_number(info, "rtptime", value) ? value : 0;
}

void handle(const Request &request, std::string_view body, Response &response)
{
    const std::string_view challenge = request.header("Apple-Challenge");
    if (!challenge.empty()) {
        char answer[400];
        const uint32_t local = g_session.local;
        if (g_rsa.answer(challenge, reinterpret_cast<const uint8_t *>(&local), sizeof(local), g_mac, answer, sizeof(answer))) {
            response.add("Apple-Response", "%s", answer);
        } else {
            ESP_LOGW(kTag, "no answer to the challenge");
        }
    }
    const std::string_view method = request.method;
    if (method != "OPTIONS" && method != "SET_PARAMETER" && method != "GET_PARAMETER") {
        ESP_LOGI(kTag, "%.*s", static_cast<int>(method.size()), method.data());
    }
    if (method == "OPTIONS") {
        response.add("Public", "ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER");
    } else if (method == "ANNOUNCE") {
        on_announce(request, body, response);
    } else if (method == "SETUP") {
        on_setup(request, response);
    } else if (method == "RECORD") {
        uint16_t seq = 0;
        uint32_t rtp = 0;
        rtp_info(request, seq, rtp);
        stream::record(seq, rtp);
        g_session.pause_asked_us = 0;
        response.add("Audio-Latency", "%u", static_cast<unsigned>(kAddedLatency));
    } else if (method == "FLUSH") {
        uint16_t seq = 0;
        uint32_t rtp = 0;
        rtp_info(request, seq, rtp);
        stream::flush(seq, rtp);
        g_session.pause_asked_us = 0;
    } else if (method == "TEARDOWN") {
        stream::close();
        g_session.announced = false;
        g_session.playing = false;
        set_state(State::Connected);
        clear_track();
        response.add("Connection", "close");
    } else if (method == "SET_PARAMETER") {
        on_set_parameter(request, body);
    } else if (method == "GET_PARAMETER") {
        if (body.find("volume") != std::string_view::npos) {
            char text[48];
            std::snprintf(text, sizeof(text), "volume: %.6f\r\n", static_cast<double>(volume_db(g_volume.load())));
            response.set_body("text/parameters", text);
        }
    } else {
        response.code = 501;
        response.reason = "Not Implemented";
    }
}

// What came on the session's connection: every request that is whole is handled. false when the
// connection ended or sent something that is not RTSP.
bool receive()
{
    if (!grow(g_session.used + 1024)) {
        return false;
    }
    const ssize_t got = recv(g_session.socket, g_session.buffer + g_session.used, g_session.capacity - g_session.used,
                             MSG_DONTWAIT);
    if (got == 0) {
        return false;
    }
    if (got < 0) {
        return errno == EAGAIN || errno == EWOULDBLOCK;
    }
    g_session.used += static_cast<size_t>(got);
    for (;;) {
        if (g_session.discard > 0) {
            const size_t drop = std::min(g_session.discard, g_session.used);
            std::memmove(g_session.buffer, g_session.buffer + drop, g_session.used - drop);
            g_session.used -= drop;
            g_session.discard -= drop;
            if (g_session.discard > 0) {
                return true;
            }
        }
        Request request;
        const std::string_view data(g_session.buffer, g_session.used);
        const Parse parse = parse_request(data, request);
        if (parse == Parse::Bad) {
            ESP_LOGW(kTag, "not RTSP");
            return false;
        }
        if (parse == Parse::Incomplete) {
            // a head longer than the buffer can hold
            return g_session.used < kMaxRequest;
        }
        const size_t total = request.head_size + request.content_length;
        std::string_view body;
        size_t consumed = total;
        if (total > kMaxRequest) {
            // answered without its body, which is dropped as it comes
            consumed = std::min(total, g_session.used);
            g_session.discard = total - consumed;
            ESP_LOGW(kTag, "a body of %u bytes dropped", static_cast<unsigned>(request.content_length));
        } else if (g_session.used < total) {
            return grow(total);
        } else {
            body = data.substr(request.head_size, request.content_length);
        }
        Response response;
        handle(request, body, response);
        if (!response.send(g_session.socket, request.header("CSeq"))) {
            return false;
        }
        std::memmove(g_session.buffer, g_session.buffer + consumed, g_session.used - consumed);
        g_session.used -= consumed;
        if (g_session.used == 0) {
            return true;
        }
    }
}

void accept_session()
{
    sockaddr_in peer{};
    socklen_t length = sizeof(peer);
    const int socket = accept(g_listener, reinterpret_cast<sockaddr *>(&peer), &length);
    if (socket < 0) {
        return;
    }
    // a new sender takes over
    end_session("another sender");
    sockaddr_in local{};
    length = sizeof(local);
    getsockname(socket, reinterpret_cast<sockaddr *>(&local), &length);
    const int on = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    const timeval timeout{.tv_sec = 2, .tv_usec = 0};
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    g_session.socket = socket;
    g_session.peer = peer.sin_addr.s_addr;
    g_session.local = local.sin_addr.s_addr;
    std::lock_guard lock(g_mutex);
    g_status.state = State::Connected;
    std::snprintf(g_status.sender, sizeof(g_status.sender), "%s", inet_ntoa(peer.sin_addr));
    ESP_LOGI(kTag, "sender %s", g_status.sender);
}

// ------------------------------------------------------------------------------------- server

bool start_server()
{
    if (g_listener >= 0) {
        return true;
    }
    if (!g_rsa.open()) {
        ESP_LOGE(kTag, "the RSA key does not import");
        return false;
    }
    const int socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket < 0) {
        return false;
    }
    const int on = 1;
    setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(kPort);
    if (bind(socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 || listen(socket, 2) != 0) {
        ESP_LOGE(kTag, "port %u: %d", kPort, errno);
        ::close(socket);
        return false;
    }
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
    g_listener = socket;
    announce(true);
    set_state(State::Waiting);
    ESP_LOGI(kTag, "waiting for senders on port %u", kPort);
    return true;
}

void stop_server()
{
    end_session("stopped");
    announce(false);
    if (g_listener >= 0) {
        ::close(g_listener);
        g_listener = -1;
    }
    g_rsa.close();
    set_state(State::Off);
}

// the sender is asked to pause (other music took over, an update starts); the session ends when
// it cannot be asked
void ask_to_pause(const char *why)
{
    if (dacp::send("pause")) {
        g_session.pause_asked_us = esp_timer_get_time();
        ESP_LOGI(kTag, "the sender was asked to pause: %s", why);
    } else {
        end_session(why);
    }
}

// what the stream did since the last look
void watch_stream()
{
    if (!stream::is_open()) {
        return;
    }
    const stream::Stats stats = stream::stats();
    if (stats.playing && !g_session.playing && g_config.events.stream_start != nullptr) {
        g_config.events.stream_start();
    }
    g_session.playing = stats.playing;
    if (stats.replaced && g_session.pause_asked_us == 0) {
        ask_to_pause("other music plays");
    }
    if (g_session.pause_asked_us != 0 && esp_timer_get_time() - g_session.pause_asked_us > kPauseWaitUs) {
        end_session("the sender went on playing");
    }
}

void serve()
{
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(g_listener, &readable);
    int top = g_listener;
    if (g_session.socket >= 0) {
        FD_SET(g_session.socket, &readable);
        top = std::max(top, g_session.socket);
    }
    timeval timeout{.tv_sec = 0, .tv_usec = kSelectUs};
    if (select(top + 1, &readable, nullptr, nullptr, &timeout) > 0) {
        if (FD_ISSET(g_listener, &readable)) {
            accept_session();
        }
        if (g_session.socket >= 0 && FD_ISSET(g_session.socket, &readable) && !receive()) {
            end_session("the sender closed it");
        }
    }
    dacp::look();
    watch_stream();
    refresh();
}

// ------------------------------------------------------------------------------------- the task

void send_command(Command command)
{
    static constexpr const char *kCommands[] = {"play", "pause", "playpause", "nextitem", "previtem", "stop"};
    dacp::send(kCommands[static_cast<uint8_t>(command)]);
}

void handle(const Msg &msg)
{
    switch (msg.type) {
    case MsgType::Settings:
        g_settings = msg.settings;
        break;
    case MsgType::Command:
        send_command(msg.command);
        break;
    case MsgType::Volume: {
        const uint8_t volume = msg.value;
        stream::set_muted(false);
        {
            std::lock_guard lock(g_mutex);
            g_status.muted = false;
            g_status.volume = volume;
        }
        if (volume != g_sender_volume && dacp::found()) {
            char command[64];
            std::snprintf(command, sizeof(command), "setproperty?dmcp.device-volume=%.6f",
                          static_cast<double>(volume_db(volume)));
            dacp::send(command);
        }
        g_sender_volume = volume;
        break;
    }
    case MsgType::Leave:
        if (g_session.socket >= 0) {
            dacp::send("pause");
            end_session("leave");
        }
        break;
    }
}

// Off and nothing left to do: the task ends. false while a message waits, which the task
// handles first.
bool end_task()
{
    std::lock_guard lock(g_task_mutex);
    if (uxQueueMessagesWaiting(g_queue) != 0) {
        return false;
    }
    g_task = nullptr;
    return true;
}

void task(void *)
{
    for (;;) {
        Msg msg;
        if (xQueueReceive(g_queue, &msg, g_listener >= 0 ? 0 : kIdleTicks) == pdTRUE) {
            do {
                handle(msg);
            } while (xQueueReceive(g_queue, &msg, 0) == pdTRUE);
        }
        if (!g_settings.enabled) {
            stop_server();
            if (end_task()) {
                break;
            }
            continue;
        }
        if (network::status().state != network::StaState::Connected) {
            stop_server();
            continue;
        }
        if (!start_server()) {
            vTaskDelay(kIdleTicks);
            continue;
        }
        serve();
    }
    // a task with its stack from heap_caps is deleted this way, also by itself
    vTaskDeleteWithCaps(nullptr);
}

// A message to the task. Settings start it when it does not run; the others are for a running
// server and go without it.
bool post(const Msg &msg)
{
    if (g_queue == nullptr) {
        return false;
    }
    {
        std::lock_guard lock(g_task_mutex);
        if (g_task == nullptr) {
            if (msg.type != MsgType::Settings) {
                return false;
            }
            if (xTaskCreateWithCaps(task, "airplay", kStackSize, nullptr, kPriority, &g_task,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                g_task = nullptr;
                ESP_LOGE(kTag, "no memory for the task");
                return false;
            }
        }
    }
    return xQueueSend(g_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE;
}

} // namespace

esp_err_t start(const Config &config)
{
    ESP_RETURN_ON_FALSE(g_queue == nullptr, ESP_ERR_INVALID_STATE, kTag, "started twice");
    ESP_RETURN_ON_FALSE(config.name != nullptr, ESP_ERR_INVALID_ARG, kTag, "no name");
    g_config = config;
    g_volume.store(config.volume);
#if SOC_WIFI_SUPPORTED
    esp_read_mac(g_mac, ESP_MAC_WIFI_STA);
#else
    // no radio in the chip (ESP32-P4, Wi-Fi on a companion chip): its own factory address, as the
    // device's name has it
    esp_read_mac(g_mac, ESP_MAC_BASE);
#endif
    const Settings settings = load_settings();
    {
        std::lock_guard lock(g_mutex);
        g_status = Status{};
        g_status.settings = settings;
        g_status.volume = config.volume;
    }
    g_queue = xQueueCreate(kQueueLength, sizeof(Msg));
    ESP_RETURN_ON_FALSE(g_queue != nullptr, ESP_ERR_NO_MEM, kTag, "queue");
    if (settings.enabled) {
        post({.type = MsgType::Settings, .command = Command::Play, .value = 0, .settings = settings});
    }
    return ESP_OK;
}

Settings settings()
{
    std::lock_guard lock(g_mutex);
    return g_status.settings;
}

void set_settings(const Settings &settings)
{
    {
        std::lock_guard lock(g_mutex);
        g_status.settings = settings;
    }
    store_settings(settings);
    post({.type = MsgType::Settings, .command = Command::Play, .value = 0, .settings = settings});
}

bool command(Command command)
{
    {
        std::lock_guard lock(g_mutex);
        if ((g_status.state != State::Connected && g_status.state != State::Playing) || !g_status.controls) {
            return false;
        }
    }
    return post({.type = MsgType::Command, .command = command, .value = 0, .settings = {}});
}

void set_volume(uint8_t volume)
{
    g_volume.store(volume);
    post({.type = MsgType::Volume, .command = Command::Play, .value = volume, .settings = {}});
}

void leave()
{
    post({.type = MsgType::Leave, .command = Command::Play, .value = 0, .settings = {}});
}

Status status()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

formats::Cover cover(uint32_t &serial)
{
    std::lock_guard lock(g_mutex);
    serial = g_status.cover_serial;
    return g_cover;
}

} // namespace hc::airplay
