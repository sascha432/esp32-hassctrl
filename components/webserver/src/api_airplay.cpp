// The AirPlay receiver (docs/ui/web/web-app.md section 4, Player; docs/home-assistant/airplay.md),
// login required after the setup:
//
//   GET  /api/airplay   {"state", "enabled", "sender", "client", "controls", "codec", "rate",
//                        "channels"}; state: off, waiting, connected, playing
//   POST /api/airplay   enabled=1|0; answers like GET
//
// Only with AirPlay (Config::airplay).

#include <cstring>

#include "hc/webserver/webserver.hpp"
#include "http_util.hpp"

namespace hc::webserver::detail {

namespace {

const AirplayAccess *g_airplay = nullptr;

// GET /api/airplay, pushed on the live socket as well
void write_airplay(JsonWriter &json)
{
    AirplayStatus s{};
    g_airplay->status(s);
    json.begin_object()
        .string("state", s.state)
        .boolean("enabled", s.enabled)
        .string("sender", s.sender)
        .string("client", s.client)
        .boolean("controls", s.controls)
        .string("codec", s.codec)
        .number("rate", s.rate)
        .number("channels", s.channels)
        .end_object();
}

esp_err_t get_airplay(httpd_req_t *req)
{
    if (!require_login(req)) {
        return ESP_OK;
    }
    return send_state(req, write_airplay);
}

esp_err_t post_airplay(httpd_req_t *req)
{
    if (!require_login(req)) {
        return ESP_OK;
    }
    char body[64];
    if (!read_body(req, body, sizeof(body))) {
        return send_error(req, "400 Bad Request", "the form is too long");
    }
    char value[16];
    if (form_value(body, "enabled", value, sizeof(value))) {
        if (std::strcmp(value, "1") != 0 && std::strcmp(value, "0") != 0) {
            return send_error(req, "400 Bad Request", "enabled: 1 or 0");
        }
        g_airplay->set(value[0] == '1');
    }
    return send_state(req, write_airplay);
}

} // namespace

void register_airplay_routes(httpd_handle_t server, const AirplayAccess *airplay)
{
    g_airplay = airplay;
    if (airplay == nullptr) {
        return;
    }
    add_live_topic("/api/airplay", 1000, write_airplay);
    const httpd_uri_t routes[] = {
        route("/api/airplay", HTTP_GET, get_airplay),
        route("/api/airplay", HTTP_POST, post_airplay),
    };
    for (const auto &route : routes) {
        httpd_register_uri_handler(server, &route);
    }
}

} // namespace hc::webserver::detail
