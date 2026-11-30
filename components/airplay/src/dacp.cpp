#include "dacp.hpp"

// After squeezelite-esp32's components/raop/raop.c (MIT, philippe44): search_remote() and
// raop_cmd(). Here the query is mDNS's asynchronous one, so the RTSP server never waits for it.

#include <cstdio>
#include <cstring>
#include <strings.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mdns.h"

namespace hc::airplay::detail::dacp {

namespace {

constexpr const char *kTag = "airplay";
// one query lasts this long; without a result the next one starts after kRetryUs
constexpr uint32_t kQueryMs = 3000;
constexpr int64_t kRetryUs = 5000000;
constexpr int kConnectMs = 500;
constexpr int kAnswerMs = 1000;

char g_id[24] = {};
char g_remote[24] = {};
uint32_t g_sender = 0;
uint16_t g_port = 0;
uint32_t g_address = 0;
mdns_search_once_t *g_search = nullptr;
int64_t g_next_query_us = 0;
bool g_active = false;

void end_query()
{
    if (g_search != nullptr) {
        mdns_query_async_delete(g_search);
        g_search = nullptr;
    }
}

// the remote's address: the IPv4 one mDNS gave, else the sender's
uint32_t address_of(const mdns_result_t &result)
{
    for (const mdns_ip_addr_t *a = result.addr; a != nullptr; a = a->next) {
        if (a->addr.type == ESP_IPADDR_TYPE_V4) {
            return a->addr.u_addr.ip4.addr;
        }
    }
    return g_sender;
}

bool wait_for(int socket, bool write, int ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket, &set);
    timeval timeout{.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return select(socket + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr, &timeout) > 0;
}

} // namespace

void start(const char *dacp_id, const char *active_remote, uint32_t sender_ip)
{
    stop();
    std::snprintf(g_id, sizeof(g_id), "%s", dacp_id != nullptr ? dacp_id : "");
    std::snprintf(g_remote, sizeof(g_remote), "%s", active_remote != nullptr ? active_remote : "");
    g_sender = sender_ip;
    g_active = g_id[0] != 0 && g_remote[0] != 0;
    g_next_query_us = 0;
}

void stop()
{
    end_query();
    g_active = false;
    g_port = 0;
    g_address = 0;
    g_id[0] = 0;
    g_remote[0] = 0;
}

void look()
{
    if (!g_active || g_port != 0) {
        return;
    }
    if (g_search == nullptr) {
        if (esp_timer_get_time() < g_next_query_us) {
            return;
        }
        g_search = mdns_query_async_new(nullptr, "_dacp", "_tcp", MDNS_TYPE_PTR, kQueryMs, 16, nullptr);
        g_next_query_us = esp_timer_get_time() + kRetryUs;
        return;
    }
    mdns_result_t *results = nullptr;
    uint8_t count = 0;
    if (!mdns_query_async_get_results(g_search, 0, &results, &count)) {
        return;
    }
    for (const mdns_result_t *r = results; r != nullptr; r = r->next) {
        if (r->instance_name != nullptr && strcasestr(r->instance_name, g_id) != nullptr && r->port != 0) {
            g_port = r->port;
            g_address = address_of(*r);
            ESP_LOGI(kTag, "remote control: %s port %u", r->instance_name, g_port);
            break;
        }
    }
    mdns_query_results_free(results);
    end_query();
}

bool found()
{
    return g_port != 0;
}

bool send(const char *command)
{
    if (g_port == 0) {
        return false;
    }
    const int socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket < 0) {
        return false;
    }
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = g_address;
    to.sin_port = htons(g_port);
    bool ok = connect(socket, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) == 0 ||
              (errno == EINPROGRESS && wait_for(socket, true, kConnectMs));
    if (ok) {
        int error = 0;
        socklen_t length = sizeof(error);
        ok = getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0;
    }
    if (ok) {
        char request[192];
        const int size = std::snprintf(request, sizeof(request),
                                       "GET /ctrl-int/1/%s HTTP/1.1\r\nHost: %s:%u\r\nActive-Remote: %s\r\n"
                                       "Connection: close\r\n\r\n",
                                       command, inet_ntoa(to.sin_addr), g_port, g_remote);
        ok = size > 0 && size < static_cast<int>(sizeof(request)) && ::send(socket, request, size, 0) == size;
    }
    char answer[64] = {};
    if (ok && wait_for(socket, false, kAnswerMs)) {
        recv(socket, answer, sizeof(answer) - 1, 0);
    }
    ::close(socket);
    // "HTTP/1.1 204 No Content", or 200
    const bool answered = std::strncmp(answer, "HTTP/1.1 2", 10) == 0 || std::strncmp(answer, "HTTP/1.0 2", 10) == 0;
    ESP_LOGI(kTag, "remote control %s: %s", command, answered ? "done" : (ok ? "no answer" : "not reached"));
    return answered;
}

} // namespace hc::airplay::detail::dacp
