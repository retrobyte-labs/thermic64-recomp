#ifndef PW64_EU_ONLINE_H
#define PW64_EU_ONLINE_H

#include <cstdint>
#include <string>

namespace pw64::online {

// Online mode:
//   0 = Offline (1P or local 2P Split-Screen)
//   1 = Online Host (Player 1)
//   2 = Online Guest (Player 2)
enum class Role : uint32_t {
    Offline = 0,
    Host = 1,
    Guest = 2,
};

// Connection state exposed to MIPS UI
enum class State : uint32_t {
    Idle = 0,
    Connecting = 1,   // Sending CREATE or JOIN to relay
    WaitingPeer = 2,  // Host created room, waiting for Guest to join
    Connected = 3,    // Host & Guest matched and exchanging keepalives/state
    Error = 4,        // Room not found / full / unreachable
};

std::string get_relay_server();
void set_relay_server(const std::string& host_port);

Role get_role();
bool is_active();
State get_state();
uint32_t get_ping_ms();
std::string get_room_code();
std::string get_error_text();

void start_host(const std::string& requested_code = "");
void start_join(const std::string& code6);
void disconnect();

}  // namespace pw64::online

#endif  // PW64_EU_ONLINE_H
