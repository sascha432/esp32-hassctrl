#pragma once

// The sender's remote control (DACP): an AirPlay 1 sender announces a service _dacp._tcp named
// "iTunes_Ctrl_<DACP-ID>" while it plays to the device; the device finds it with an mDNS query and
// sends it HTTP requests with the session's Active-Remote ("/ctrl-int/1/playpause", "nextitem",
// "setproperty?dmcp.device-volume=-15.0"). Called from the component's task only.

#include <cstdint>

namespace hc::airplay::detail::dacp {

// The session's remote: the IDs of ANNOUNCE's headers and the sender's address (network order).
// The query runs in the background (look() moves it on).
void start(const char *dacp_id, const char *active_remote, uint32_t sender_ip);
void stop();
// the query's result taken, a new query when the last one found nothing; call it often
void look();
bool found();
// a request to the remote, at most about a second: false when it is not found or does not answer
bool send(const char *command);

} // namespace hc::airplay::detail::dacp
