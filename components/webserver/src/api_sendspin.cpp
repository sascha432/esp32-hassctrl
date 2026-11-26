// Music Assistant's player, Sendspin (docs/ui/web/web-app.md section 4, Player; docs/home-
// assistant/music-assistant.md), login required after the setup:
//
//   GET  /api/sendspin   {"state", "enabled", "unpaired", "paired", "server", "group", "codec",
//                         "rate", "channels", "delay_ms"}; state: off, waiting, pairing,
//                         not_paired, connected
//   POST /api/sendspin   any of enabled=1|0, unpaired=1|0, action=forget; answers like GET
//
// The pairing code is not here: it shows on the screen only, where Music Assistant's user can see
// it. Only with Sendspin (Config::sendspin).

#include <cstring>

#include "hc/webserver/webserver.hpp"
#include "http_util.hpp"

namespace hc::webserver::detail {

namespace {

const SendspinAccess *g_sendspin = nullptr;

// GET /api/sendspin, pushed on the live socket as well
void write_sendspin(JsonWriter &json)
{
    SendspinStatus s{};
    g_sendspin->status(s);
    json.begin_object()
        .string("state", s.state)
        .boolean("enabled", s.enabled)
        .boolean("unpaired", s.unpaired)
        .boolean("paired", s.paired)
        .string("server", s.server)
        .string("group", s.group)
        .string("codec", s.codec)
        .number("rate", s.rate)
        .number("channels", s.channels)
        .number("delay_ms", s.delay_ms)
        .end_object();
}

esp_err_t get_sendspin(httpd_req_t *req)
{
    if (!require_login(req)) {
        return ESP_OK;
    }
    return send_state(req, write_sendspin);
}

// "1" or "0"; false for anything else
bool switch_value(const char *value, bool &out)
{
    if (std::strcmp(value, "1") != 0 && std::strcmp(value, "0") != 0) {
        return false;
    }
    out = value[0] == '1';
    return true;
}

esp_err_t post_sendspin(httpd_req_t *req)
{
    if (!require_login(req)) {
        return ESP_OK;
    }
    char body[96];
    if (!read_body(req, body, sizeof(body))) {
        return send_error(req, "400 Bad Request", "the form is too long");
    }
    SendspinStatus s{};
    g_sendspin->status(s);
    bool enabled = s.enabled;
    bool unpaired = s.unpaired;
    char value[16];
    const bool has_enabled = form_value(body, "enabled", value, sizeof(value));
    if (has_enabled && !switch_value(value, enabled)) {
        return send_error(req, "400 Bad Request", "enabled: 1 or 0");
    }
    const bool has_unpaired = form_value(body, "unpaired", value, sizeof(value));
    if (has_unpaired && !switch_value(value, unpaired)) {
        return send_error(req, "400 Bad Request", "unpaired: 1 or 0");
    }
    bool forget = false;
    if (form_value(body, "action", value, sizeof(value))) {
        if (std::strcmp(value, "forget") != 0) {
            return send_error(req, "400 Bad Request", "action: forget");
        }
        forget = true;
    }
    if (has_enabled || has_unpaired) {
        g_sendspin->set(enabled, unpaired);
    }
    if (forget) {
        g_sendspin->forget();
    }
    return send_state(req, write_sendspin);
}

} // namespace

void register_sendspin_routes(httpd_handle_t server, const SendspinAccess *sendspin)
{
    g_sendspin = sendspin;
    if (sendspin == nullptr) {
        return;
    }
    add_live_topic("/api/sendspin", 1000, write_sendspin);
    const httpd_uri_t routes[] = {
        route("/api/sendspin", HTTP_GET, get_sendspin),
        route("/api/sendspin", HTTP_POST, post_sendspin),
    };
    for (const auto &route : routes) {
        httpd_register_uri_handler(server, &route);
    }
}

} // namespace hc::webserver::detail
