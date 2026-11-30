#include "hc/webserver/webserver.hpp"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "hc/network/network.hpp"
#include "hc/platform/storage.hpp"
#include "hc/platform/system_info.hpp"
#if CONFIG_HC_SDCARD
#include "hc/sdcard/sdcard.hpp"
#endif
#include "lwip/sockets.h"

#include "auth.hpp"
#include "builtin_page.hpp"
#include "captive_dns.hpp"
#include "http_util.hpp"

namespace hc::webserver {

namespace {

using detail::JsonWriter;

constexpr const char *kTag = "web";
constexpr const char *kWebRoot = "/www";
constexpr size_t kChunkSize = 1024;
// the web app's live socket (live.cpp); the recovery app has no WebSocket support
#if CONFIG_HTTPD_WS_SUPPORT
constexpr bool kLiveSocket = true;
#else
constexpr bool kLiveSocket = false;
#endif

const char *g_device_name = "";
const HassAccess *g_hass = nullptr;
const CameraAccess *g_camera = nullptr;
const PlayerAccess *g_player = nullptr;
const SendspinAccess *g_sendspin = nullptr;
const AirplayAccess *g_airplay = nullptr;
uint32_t g_hotspot_ip = 0; // network byte order
char g_hotspot_host[16] = {};
char g_local_host[40] = {};
// the captive portal address announced by the hotspot's DHCP; esp_netif keeps the pointer
char g_portal_uri[32] = {};

// ----------------------------------------------------------------------------- captive portal

// true when the request arrived on the hotspot's address
bool via_hotspot(httpd_req_t *req)
{
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (getsockname(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr *>(&address), &length) != 0) {
        return false;
    }
    uint32_t ip = 0;
    if (address.ss_family == AF_INET) {
        ip = reinterpret_cast<sockaddr_in *>(&address)->sin_addr.s_addr;
    }
#if CONFIG_LWIP_IPV6
    else if (address.ss_family == AF_INET6) {
        // the server listens on IPv6 with IPv4 mapped addresses: the last four bytes
        std::memcpy(&ip, reinterpret_cast<sockaddr_in6 *>(&address)->sin6_addr.s6_addr + 12, sizeof(ip));
    }
#endif
    return ip == g_hotspot_ip;
}

// A request on the hotspot for another host (a phone checking for internet access, any page the
// user typed) is sent to the portal. That is what makes phones open the setup page.
bool redirect_to_portal(httpd_req_t *req)
{
    if (!via_hotspot(req)) {
        return false;
    }
    char host[64] = {};
    httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
    if (std::strcmp(host, g_hotspot_host) == 0 || strcasecmp(host, g_local_host) == 0) {
        return false;
    }
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", g_portal_uri);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // iOS only detects a captive portal when the answer has content
    httpd_resp_sendstr(req, "Redirect to the setup page");
    return true;
}

// ------------------------------------------------------------------------------- static files

const char *content_type(const char *path)
{
    const char *dot = std::strrchr(path, '.');
    if (dot == nullptr) {
        return "application/octet-stream";
    }
    static constexpr struct {
        const char *extension;
        const char *type;
    } kTypes[] = {
        {".html", "text/html; charset=utf-8"}, {".css", "text/css"},     {".js", "text/javascript"},
        {".json", "application/json"},         {".svg", "image/svg+xml"}, {".png", "image/png"},
        {".ico", "image/x-icon"},              {".woff2", "font/woff2"},  {".txt", "text/plain"},
    };
    for (const auto &entry : kTypes) {
        if (strcasecmp(dot, entry.extension) == 0) {
            return entry.type;
        }
    }
    return "application/octet-stream";
}

// True when the request's Accept-Encoding names gzip (a longer header is read as far as it fits)
bool accepts_gzip(httpd_req_t *req)
{
    char value[128];
    const esp_err_t err = httpd_req_get_hdr_value_str(req, "Accept-Encoding", value, sizeof(value));
    return (err == ESP_OK || err == ESP_ERR_HTTPD_RESULT_TRUNC) && strcasestr(value, "gzip") != nullptr;
}

// The tag of the web files: tools/build_fs.py writes the id of the image to /www/etag, so every
// file of one image carries the same ETag and a browser's If-None-Match gets 304 instead of the
// file (the files go with the firmware, one id is enough). Read per request, so a file system
// update changes it without a restart. 0 when the image has none.
size_t web_etag(char *out, size_t size)
{
    char path[64];
    std::snprintf(path, sizeof(path), "%s%s/etag", hc::platform::kFsMountPoint, kWebRoot);
    FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return 0;
    }
    size_t n = std::fread(out, 1, size - 1, file);
    std::fclose(file);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) {
        n--;
    }
    out[n] = '\0';
    return n;
}

// Sends /fs/www/<path>, preferring <path>.gz; 406 when only the .gz is there and the client does
// not take gzip (the web image keeps no uncompressed copies); 304 when the client's If-None-Match
// is the image's ETag (web_etag). False when there is no such file.
bool send_file(httpd_req_t *req, const char *uri)
{
    if (hc::platform::storage_status().fs != hc::platform::FsState::Mounted) {
        return false;
    }
    char path[128];
    const size_t uri_length = std::strcspn(uri, "?#");
    const bool directory = uri_length > 0 && uri[uri_length - 1] == '/';
    const int n = std::snprintf(path, sizeof(path), "%s%s%.*s%s", hc::platform::kFsMountPoint, kWebRoot,
                                static_cast<int>(uri_length), uri, directory ? "index.html" : "");
    if (n <= 0 || n + 3 >= static_cast<int>(sizeof(path)) || std::strstr(path, "..") != nullptr) {
        return false;
    }

    char gz_path[sizeof(path) + 3];
    std::snprintf(gz_path, sizeof(gz_path), "%s.gz", path);
    struct stat info {};
    bool gzip = stat(gz_path, &info) == 0;
    if (gzip && !accepts_gzip(req)) {
        gzip = false;
        if (stat(path, &info) != 0) {
            httpd_resp_set_status(req, "406 Not Acceptable");
            httpd_resp_set_type(req, "text/plain");
            httpd_resp_sendstr(req, "gzip only: send Accept-Encoding: gzip (curl --compressed)\n");
            return true;
        }
    } else if (!gzip && stat(path, &info) != 0) {
        return false;
    }

    // no-cache: the browser asks every time, with the ETag it has; the same image answers 304
    char etag[32] = "\"";
    if (web_etag(etag + 1, sizeof(etag) - 2) > 0) {
        std::strcat(etag, "\"");
        char match[sizeof(etag)];
        if (httpd_req_get_hdr_value_str(req, "If-None-Match", match, sizeof(match)) == ESP_OK &&
            std::strcmp(match, etag) == 0) {
            httpd_resp_set_status(req, "304 Not Modified");
            httpd_resp_set_hdr(req, "ETag", etag);
            httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
            httpd_resp_send(req, nullptr, 0);
            return true;
        }
        httpd_resp_set_hdr(req, "ETag", etag);
    }
    FILE *file = std::fopen(gzip ? gz_path : path, "rb");
    if (file == nullptr) {
        return false;
    }

    httpd_resp_set_type(req, content_type(path));
    if (gzip) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char chunk[kChunkSize];
    size_t length = 0;
    bool ok = true;
    while ((length = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
        if (httpd_resp_send_chunk(req, chunk, length) != ESP_OK) {
            ok = false;
            break;
        }
    }
    std::fclose(file);
    if (ok) {
        httpd_resp_send_chunk(req, nullptr, 0);
    }
    return true;
}

// ------------------------------------------------------------------------------------ routes

const char *fs_state_name(hc::platform::FsState state)
{
    switch (state) {
    case hc::platform::FsState::Mounted:
        return "mounted";
    case hc::platform::FsState::MountFailed:
        return "damaged";
    case hc::platform::FsState::NoPartition:
        return "none";
    }
    return "?";
}

// GET /api/status, pushed on the live socket as well
void write_status(JsonWriter &json)
{
    namespace net = hc::network;
    const net::Status wifi = net::status();
    const auto &fs = hc::platform::storage_status();
    char built[24];
    hc::platform::build_time(built, sizeof(built));

    json.begin_object()
        .begin_object("device")
        .string("name", g_device_name)
        .string("firmware", esp_app_get_description()->version)
        .string("built", built)
        .number("uptime_s", esp_timer_get_time() / 1000000)
        .number("heap_internal_kb", heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024)
        .number("heap_psram_kb", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)
        .end_object()
        .begin_object("wifi")
        .string("state", net::state_name(wifi.state))
        .string("ssid", wifi.ssid)
        .string("ip", wifi.ip)
        .number("rssi", wifi.rssi)
        .number("channel", wifi.channel)
        // Wi-Fi modem sleep (docs/architecture.md section 9.2); a page that is shown holds it off
        .boolean("modem_sleep", wifi.modem_sleep)
        .string("error", wifi.error)
        .number("saved", wifi.saved_count)
        .end_object()
        .begin_object("hotspot")
        .boolean("on", wifi.hotspot_on)
        .string("ssid", wifi.hotspot_ssid)
        .number("clients", wifi.hotspot_clients)
        .number("off_in_s", wifi.hotspot_off_in_s)
        .end_object()
        .begin_object("fs")
        .string("state", fs_state_name(fs.fs))
        .number("used_kb", fs.fs_used / 1024)
        .number("total_kb", fs.fs_total / 1024)
        .end_object()
        .boolean("camera", g_camera != nullptr)
        .boolean("player", g_player != nullptr)
        .boolean("sendspin", g_sendspin != nullptr)
        .boolean("airplay", g_airplay != nullptr)
        // the web app's live socket (not in the recovery app)
        .boolean("live", kLiveSocket);
#if CONFIG_HC_SDCARD
    // the SD card page shows with this object
    const hc::sdcard::Status sd = hc::sdcard::status();
    json.begin_object("sd")
        .string("state", hc::sdcard::state_name(sd.state))
        .number("free_kb", static_cast<int64_t>(sd.free_bytes / 1024))
        .number("total_kb", static_cast<int64_t>(sd.total_bytes / 1024))
        .end_object();
#endif
    if (g_hass != nullptr) {
        HassStatus hass{};
        g_hass->status(hass);
        json.begin_object("hass")
            .string("state", hass.state)
            .string("url", hass.url)
            .string("version", hass.version)
            .string("error", hass.error)
            .end_object();
    }
    json.end_object();
}

esp_err_t get_status(httpd_req_t *req)
{
    if (!detail::require_login(req)) {
        return ESP_OK;
    }
    return detail::send_state(req, write_status);
}

// with the path in the log (httpd_resp_send_err's own warning does not name it)
esp_err_t send_not_found(httpd_req_t *req)
{
    ESP_LOGW(kTag, "404 %s %s", http_method_str(static_cast<enum http_method>(req->method)), req->uri);
    httpd_resp_set_status(req, HTTPD_404);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "not found");
}

esp_err_t get_any(httpd_req_t *req)
{
    if (redirect_to_portal(req) || send_file(req, req->uri)) {
        return ESP_OK;
    }
    const size_t length = std::strcspn(req->uri, "?#");
    // "/" without web files, and "/recovery" always: login, update and restart even when the web
    // UI on LittleFS is broken (docs/ui/web/web-recovery.md)
    if ((length == 1 && req->uri[0] == '/') || (length == 9 && std::strncmp(req->uri, "/recovery", 9) == 0)) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_sendstr(req, detail::kBuiltinPage);
    }
    return send_not_found(req);
}

// requests no handler takes (other methods) on the hotspot go to the portal as well
esp_err_t not_found(httpd_req_t *req, httpd_err_code_t)
{
    if (redirect_to_portal(req)) {
        return ESP_OK;
    }
    return send_not_found(req);
}

// The hotspot address, and the portal address announced by its DHCP server (option 114, which
// newer phones use to open the portal without probing).
void prepare_portal()
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_ip_info_t info{};
    if (ap == nullptr || esp_netif_get_ip_info(ap, &info) != ESP_OK) {
        ESP_LOGW(kTag, "no hotspot interface, no captive portal");
        return;
    }
    g_hotspot_ip = info.ip.addr;
    std::snprintf(g_hotspot_host, sizeof(g_hotspot_host), IPSTR, IP2STR(&info.ip));
    std::snprintf(g_portal_uri, sizeof(g_portal_uri), "http://%s/", g_hotspot_host);

    esp_netif_dhcps_stop(ap);
    esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, g_portal_uri, std::strlen(g_portal_uri));
    esp_netif_dhcps_start(ap);
}

} // namespace

esp_err_t start(const Config &config)
{
    g_device_name = config.device_name;
    g_hass = config.hass;
    g_camera = config.camera;
    g_player = config.player;
    g_sendspin = config.sendspin;
    g_airplay = config.airplay;
    ESP_RETURN_ON_ERROR(detail::auth::init(), kTag, "login");
    std::snprintf(g_local_host, sizeof(g_local_host), "%s.local", config.device_name);
    prepare_portal();

    httpd_config_t server_config = HTTPD_DEFAULT_CONFIG();
    server_config.uri_match_fn = httpd_uri_match_wildcard;
    server_config.max_uri_handlers = 62;
#if CONFIG_HC_SDCARD
    server_config.max_uri_handlers += detail::kSdRoutes;
#endif
    // Browsers keep connections open; with all sessions taken the oldest is closed (LRU). That only
    // works while lwIP still has a socket for the new one: the server checks its own sessions,
    // not lwIP's sockets, and a failed accept (ENFILE) closes nothing (2026-10-31: 11 sessions,
    // the sockets of the device's clients took the rest, no browser got in until Wi-Fi dropped).
    // Sessions + 3 of the server (listen, control, message) + the captive DNS + the clients of the
    // device (Home Assistant, up to 3 media workers, music, a spoken message, an update or SD
    // download) + Sendspin's server (its connections and its own 3; hc::sendspin::kSockets, a
    // component the web server does not know) + AirPlay's (hc::airplay::kSockets: its RTSP
    // listener, 2 connections, a session's 3 UDP sockets, a request to the sender's remote
    // control) must stay within CONFIG_LWIP_MAX_SOCKETS.
    constexpr int kSessions = 12;
    constexpr int kClients = 7;
#if CONFIG_HC_SENDSPIN
    constexpr int kSendspin = 3 + 3;
#else
    constexpr int kSendspin = 0;
#endif
#if CONFIG_HC_AIRPLAY
    constexpr int kAirplay = 7;
#else
    constexpr int kAirplay = 0;
#endif
    static_assert(kSessions + 3 + 1 + kClients + kSendspin + kAirplay <= CONFIG_LWIP_MAX_SOCKETS,
                  "lwIP sockets for the web server");
    server_config.max_open_sockets = kSessions;
    server_config.lru_purge_enable = true;
    // a session silent for 30 s is closed (idle.cpp)
    server_config.open_fn = detail::open_session;
    server_config.close_fn = detail::close_session;
    // The live socket is silent while nothing changes, so the idle close leaves it; a browser that
    // went away without closing it (a laptop that sleeps) is found by TCP keep-alive: 30 s of
    // silence, then 3 unanswered probes 5 s apart.
    server_config.keep_alive_enable = true;
    server_config.keep_alive_idle = 30;
    server_config.keep_alive_interval = 5;
    server_config.keep_alive_count = 3;
    // the dashboard and backup imports parse on this stack: 4.9 KB used at most (JC3248W535,
    // 2026-11-03; the margin: docs/architecture.md section 4)
    server_config.stack_size = 6144;
    // A browser sends every cookie it holds for the address, also those of a device that had the
    // address before (seen: more than 1 KB, the default, ended in "431 header fields too long").
    // The buffer grows with the request, so the limit costs nothing for normal requests.
    server_config.max_req_hdr_len = 8192;
    httpd_handle_t server = nullptr;
    ESP_RETURN_ON_ERROR(httpd_start(&server, &server_config), kTag, "start");

    const httpd_uri_t routes[] = {
        route("/api/status", HTTP_GET, get_status),
        // last: everything else
        route("/*", HTTP_GET, get_any),
    };
    // the API first: "/*" takes everything that is left
    detail::add_live_topic("/api/status", 3000, write_status);
    detail::register_live_routes(server);
    detail::register_session_routes(server);
    detail::register_wifi_routes(server);
    detail::register_update_routes(server);
    detail::register_file_routes(server);
    detail::register_log_routes(server);
#if CONFIG_HC_WEB_FIRMWARE_ROUTES
    // the firmware's pages (not in the recovery app, sdkconfig.recovery)
    detail::register_hass_routes(server, config.hass);
    detail::register_dashboard_routes(server, config.dashboard);
    detail::register_backup_routes(server, config.backup, config.device_name);
    detail::register_camera_routes(server, config.camera);
    detail::register_player_routes(server, config.player);
    detail::register_sendspin_routes(server, config.sendspin);
    detail::register_airplay_routes(server, config.airplay);
    detail::register_time_routes(server, config.time);
#endif
#if CONFIG_HC_SDCARD
    detail::register_sd_routes(server);
#endif
    if (config.add_routes != nullptr) {
        config.add_routes(server);
    }
    for (const auto &route : routes) {
        ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server, &route), kTag, "route %s", route.uri);
    }
    httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, not_found);
    detail::start_idle_close(server);

    if (g_hotspot_ip != 0) {
        ESP_RETURN_ON_ERROR(detail::start_captive_dns(g_hotspot_ip), kTag, "dns");
    }
    ESP_LOGI(kTag, "HTTP server on port %u, captive portal %s", server_config.server_port,
             g_portal_uri[0] != 0 ? g_portal_uri : "off");
    return ESP_OK;
}

esp_err_t reset_login()
{
    return detail::auth::remove_user();
}

bool import_login(const char *username, const char *password, bool apply, char *error, size_t error_size)
{
    namespace auth = detail::auth;
    const size_t length = strnlen(password, auth::kMaxPassword + 1);
    const char *problem = !auth::valid_username(username)                            ? "user: 1 to 32 letters, digits, '.', '_' or '-'"
                          : length < auth::kMinPassword || length > auth::kMaxPassword ? "password: 8 to 64 characters"
                          : apply && auth::set_user(username, password) != ESP_OK   ? "the login could not be stored"
                                                                                     : nullptr;
    if (problem != nullptr) {
        std::snprintf(error, error_size, "%s", problem);
        return false;
    }
    if (apply) {
        ESP_LOGI(kTag, "web UI login '%s' imported", username);
    }
    return true;
}

} // namespace hc::webserver
