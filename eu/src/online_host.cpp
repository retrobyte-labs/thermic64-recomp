// Host-side Internet Online Multiplayer engine for Thermic64: Recompiled.
//
// Strictly isolated under eu/. Uses plain UDP sockets (POSIX, or Winsock on
// Windows; no extra runtime dependencies, glibc <= 2.38 compatible) to communicate with
// eu/server/thermic64_relay.py using 6-character lobby codes (A-Z without I/O, 2-9).
//
// MIPS C patches call the extern "C" bridges via eu/recomp/eu_syms.ld (0x8F002020+):
//   - pw64_online_mode()              -> 0=offline, 1=host, 2=guest
//   - pw64_online_status()            -> packed: bits 0..3=state, bits 8..23=ping_ms, bit 24=peer_connected
//   - pw64_online_host_start()        -> starts hosting (uses PW64_ONLINE_REQUEST_CODE if set)
//   - pw64_online_join_start(codePtr) -> joins 6-char room code from RDRAM
//   - pw64_online_disconnect()        -> leaves room & resets to offline
//   - pw64_online_get_code(outPtr)    -> writes 6-char null-terminated room code into RDRAM
//   - pw64_online_get_error(outPtr)   -> writes short uppercase status/error string into RDRAM
//   - pw64_online_get_relay(outPtr)   -> writes current relay host:port into RDRAM
//   - pw64_online_sync_lobby(loc,rem) -> sends local 8-word OnlineLobbyInfo, reads remote (returns 1 if valid)
//   - pw64_online_send_state(stPtr)   -> sends 43-word OnlineStatePacket at up to 60 Hz
//   - pw64_online_recv_state(outPtr)  -> writes smoothed 43-word remote OnlineStatePacket (returns 1 if valid)
//   - pw64_online_send_event(t,a,b)   -> sends reliable game event (ring/ball/target/collision/menu)
//   - pw64_online_poll_event(out3Ptr) -> pops next remote event into 3 words [type, a, b] (returns 1 if popped)
//   - pw64_online_poll_key()          -> returns newly pressed keyboard char ('A'-'Z','2'-'9','\b','\r') or 0

#include "pw64/online.h"

#if defined(_WIN32)
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   ifndef NOGDI
#       define NOGDI
#   endif
#   include <winsock2.h>
#   include <ws2tcpip.h>
#else
#   include <arpa/inet.h>
#   include <fcntl.h>
#   include <netdb.h>
#   include <netinet/in.h>
#   include <sys/socket.h>
#   include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include <SDL.h>

#include "recomp.h"

namespace pw64::online {

constexpr char kMagic[4] = { 'P', 'W', '6', '4' };
constexpr uint8_t kProtoVersion = 1;
constexpr size_t kCodeLen = 6;
constexpr size_t kLobbyWords = 8;
constexpr size_t kStateWords = 44;

namespace {

enum PktType : uint8_t {
    PKT_CREATE     = 0x01,
    PKT_CREATED    = 0x02,
    PKT_JOIN       = 0x03,
    PKT_MATCHED    = 0x04,
    PKT_LEAVE      = 0x05,
    PKT_PING       = 0x06,
    PKT_PONG       = 0x07,
    PKT_ERROR      = 0x08,
    PKT_PEER_LEFT  = 0x09,
    PKT_LOBBY_SYNC = 0x10,
    PKT_STATE      = 0x11,
    PKT_EVENT      = 0x12,
};

struct NetEvent {
    uint32_t seq = 0;
    uint32_t type = 0;
    uint32_t a = 0;
    uint32_t b = 0;
};

using Clock = std::chrono::steady_clock;

// The few socket calls that differ between POSIX and Winsock. A socket is held
// as intptr_t with -1 meaning none: Winsock's SOCKET is pointer sized.
constexpr intptr_t kNoSocket = -1;

#if defined(_WIN32)
bool net_startup() {
    static const bool ok = []() {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}

intptr_t net_open_udp() {
    if (!net_startup()) {
        return kNoSocket;
    }
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return kNoSocket;
    }
    u_long non_blocking = 1;
    ioctlsocket(s, FIONBIO, &non_blocking);
    return static_cast<intptr_t>(s);
}

void net_close(intptr_t s) {
    closesocket(static_cast<SOCKET>(s));
}

void net_send(intptr_t s, const uint8_t* data, size_t len, const sockaddr_in& to) {
    ::sendto(static_cast<SOCKET>(s), reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
             reinterpret_cast<const sockaddr*>(&to), static_cast<int>(sizeof(to)));
}

int net_recv(intptr_t s, uint8_t* data, size_t len) {
    return ::recv(static_cast<SOCKET>(s), reinterpret_cast<char*>(data), static_cast<int>(len), 0);
}
#else
bool net_startup() {
    return true;
}

intptr_t net_open_udp() {
    int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        return kNoSocket;
    }
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
    return s;
}

void net_close(intptr_t s) {
    ::close(static_cast<int>(s));
}

void net_send(intptr_t s, const uint8_t* data, size_t len, const sockaddr_in& to) {
    ::sendto(static_cast<int>(s), data, len, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

int net_recv(intptr_t s, uint8_t* data, size_t len) {
    return static_cast<int>(::recv(static_cast<int>(s), data, len, 0));
}
#endif

uint32_t now_ms() {
    static const auto kStart = Clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - kStart);
    return static_cast<uint32_t>(diff.count());
}

void write_u32_le(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

uint32_t read_u32_le(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

float u32_to_f32(uint32_t u) {
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

uint32_t f32_to_u32(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

std::string sanitize_code6(const std::string& raw) {
    static constexpr const char* kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::string out;
    out.reserve(kCodeLen);
    for (char c : raw) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        if (std::strchr(kAlphabet, c) != nullptr) {
            out.push_back(c);
            if (out.size() == kCodeLen) {
                break;
            }
        }
    }
    return out;
}

bool parse_host_port(const std::string& hp, std::string& out_host, uint16_t& out_port) {
    std::string s = hp;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    if (s.empty()) {
        out_host = "127.0.0.1";
        out_port = 46464;
        return true;
    }
    auto colon = s.rfind(':');
    if (colon == std::string::npos) {
        out_host = s;
        out_port = 46464;
        return true;
    }
    out_host = s.substr(0, colon);
    int p = std::atoi(s.substr(colon + 1).c_str());
    if (p <= 0 || p > 65535) {
        p = 46464;
    }
    out_port = static_cast<uint16_t>(p);
    return !out_host.empty();
}

void write_rdram_string(uint8_t* rdram, gpr dst_vram, const std::string& str, size_t max_bytes) {
    if (static_cast<uint32_t>(dst_vram) == 0 || max_bytes == 0) {
        return;
    }
    size_t n = std::min(str.size(), max_bytes - 1);
    for (size_t i = 0; i < n; ++i) {
        MEM_B(static_cast<int32_t>(i), dst_vram) = static_cast<uint8_t>(str[i]);
    }
    MEM_B(static_cast<int32_t>(n), dst_vram) = 0;
}

std::string read_rdram_string(const uint8_t* rdram, gpr src_vram, size_t max_bytes) {
    std::string out;
    if (static_cast<uint32_t>(src_vram) == 0) {
        return out;
    }
    for (size_t i = 0; i < max_bytes; ++i) {
        uint8_t ch = MEM_BU(static_cast<int32_t>(i), src_vram);
        if (ch == 0) {
            break;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

class OnlineEngine {
public:
    OnlineEngine() {
        const char* env_relay = std::getenv("THERMIC64_ONLINE_RELAY");
        if (env_relay != nullptr && env_relay[0] != '\0') {
            relay_addr_str_ = env_relay;
        } else {
            relay_addr_str_ = "127.0.0.1:46464";  // a relay on this PC; set your own server in the Online tab
        }
    }

    ~OnlineEngine() {
        disconnect();
    }

    std::string get_relay_server() {
        std::lock_guard<std::mutex> lk(mu_);
        return relay_addr_str_;
    }

    void set_relay_server(const std::string& host_port) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!host_port.empty()) {
            relay_addr_str_ = host_port;
        }
    }

    Role get_role() const { return static_cast<Role>(role_.load()); }
    State get_state() const { return static_cast<State>(state_.load()); }
    uint32_t get_ping_ms() const { return ping_ms_.load(); }
    bool peer_connected() const { return peer_connected_.load(); }

    std::string get_room_code() {
        std::lock_guard<std::mutex> lk(mu_);
        return room_code_;
    }

    std::string get_error_text() {
        std::lock_guard<std::mutex> lk(mu_);
        return error_text_;
    }

    void start_host(const std::string& requested_code) {
        disconnect();
        std::string req = sanitize_code6(requested_code);
        if (req.empty()) {
            const char* env_code = std::getenv("PW64_ONLINE_REQUEST_CODE");
            if (env_code != nullptr && env_code[0] != '\0') {
                req = sanitize_code6(env_code);
            }
        }
        begin_session(Role::Host, req);
    }

    void start_join(const std::string& code6) {
        disconnect();
        std::string code = sanitize_code6(code6);
        if (code.size() != kCodeLen) {
            std::lock_guard<std::mutex> lk(mu_);
            role_.store(static_cast<uint32_t>(Role::Offline));
            state_.store(static_cast<uint32_t>(State::Error));
            error_text_ = "INVALID CODE";
            return;
        }
        begin_session(Role::Guest, code);
    }

    void disconnect() {
        running_.store(false);
        if (worker_.joinable()) {
            worker_.join();
        }
        std::lock_guard<std::mutex> lk(mu_);
        if (sock_ != kNoSocket && has_relay_addr_ && room_code_.size() == kCodeLen) {
            uint8_t pkt[8 + kCodeLen];
            pack_header(pkt, PKT_LEAVE);
            std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
            net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
        }
        if (sock_ != kNoSocket) {
            net_close(sock_);
            sock_ = kNoSocket;
        }
        role_.store(static_cast<uint32_t>(Role::Offline));
        state_.store(static_cast<uint32_t>(State::Idle));
        peer_connected_.store(false);
        ping_ms_.store(0);
        has_relay_addr_ = false;
        room_code_.clear();
        requested_code_.clear();
        error_text_.clear();
        has_remote_lobby_ = false;
        has_remote_state_ = false;
        remote_events_.clear();
        last_remote_event_seq_ = 0;
        local_event_seq_ = 0;
        pending_outbound_events_.clear();
    }

    bool sync_lobby(const std::array<uint32_t, kLobbyWords>& local_words,
                    std::array<uint32_t, kLobbyWords>& remote_out) {
        std::lock_guard<std::mutex> lk(mu_);
        local_lobby_ = local_words;
        has_local_lobby_ = true;

        uint32_t t = now_ms();
        if (sock_ != kNoSocket && has_relay_addr_ && room_code_.size() == kCodeLen && peer_connected_.load()) {
            if (t - last_lobby_tx_ms_ >= 50) {
                last_lobby_tx_ms_ = t;
                send_lobby_locked();
            }
        }
        if (has_remote_lobby_) {
            remote_out = remote_lobby_;
            return true;
        }
        return false;
    }

    void send_state(const std::array<uint32_t, kStateWords>& words) {
        std::lock_guard<std::mutex> lk(mu_);
        if (sock_ == kNoSocket || !has_relay_addr_ || room_code_.size() != kCodeLen || !peer_connected_.load()) {
            return;
        }
        uint32_t t = now_ms();
        if (t - last_state_tx_ms_ < 15) {
            return;
        }
        last_state_tx_ms_ = t;

        uint8_t pkt[8 + kCodeLen + kStateWords * 4];
        pack_header(pkt, PKT_STATE);
        std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
        for (size_t i = 0; i < kStateWords; ++i) {
            write_u32_le(pkt + 8 + kCodeLen + i * 4, words[i]);
        }
        net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
    }

    bool recv_state(std::array<uint32_t, kStateWords>& out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!has_remote_state_) {
            return false;
        }
        out = remote_state_;

        // Smooth dead-reckoning extrapolation on world translation (pose[12..14])
        // clamped to 120 ms so 60 FPS flight stays silky smooth over Internet latency.
        uint32_t age_ms = now_ms() - remote_state_rx_ms_;
        float dt = static_cast<float>(age_ms) * 0.001f;
        if (dt > 0.0f) {
            if (dt > 0.12f) {
                dt = 0.12f;
            }
            // Only extrapolate if not finished/crashed
            uint32_t flags = out[3];
            if ((flags & 1u) == 0u) {
                float vx = u32_to_f32(out[20]);
                float vy = u32_to_f32(out[21]);
                float vz = u32_to_f32(out[22]);
                float px = u32_to_f32(out[4 + 12]) + vx * dt;
                float py = u32_to_f32(out[4 + 13]) + vy * dt;
                float pz = u32_to_f32(out[4 + 14]) + vz * dt;
                out[4 + 12] = f32_to_u32(px);
                out[4 + 13] = f32_to_u32(py);
                out[4 + 14] = f32_to_u32(pz);
            }
        }
        return true;
    }

    void send_event(uint32_t type, uint32_t a, uint32_t b) {
        std::lock_guard<std::mutex> lk(mu_);
        if (sock_ == kNoSocket || !has_relay_addr_ || room_code_.size() != kCodeLen) {
            return;
        }
        NetEvent ev;
        ev.seq = ++local_event_seq_;
        ev.type = type;
        ev.a = a;
        ev.b = b;
        // Send immediately and also re-send briefly (3x redundancy over UDP) for reliability
        send_event_pkt_locked(ev);
        pending_outbound_events_.push_back({ ev, 2, now_ms() });
    }

    bool poll_event(uint32_t& out_type, uint32_t& out_a, uint32_t& out_b) {
        std::lock_guard<std::mutex> lk(mu_);
        if (remote_events_.empty()) {
            return false;
        }
        NetEvent ev = remote_events_.front();
        remote_events_.pop_front();
        out_type = ev.type;
        out_a = ev.a;
        out_b = ev.b;
        return true;
    }

    uint32_t poll_keyboard_char() {
        int num_keys = 0;
        const Uint8* keys = SDL_GetKeyboardState(&num_keys);
        if (keys == nullptr || num_keys <= 0) {
            return 0;
        }
        uint32_t result = 0;
        auto check_key = [&](SDL_Scancode sc, char ch) {
            if (sc >= num_keys) return;
            bool down = keys[sc] != 0;
            bool was_down = prev_keys_[sc] != 0;
            prev_keys_[sc] = down ? 1 : 0;
            if (down && !was_down && result == 0) {
                result = static_cast<uint32_t>(static_cast<unsigned char>(ch));
            }
        };

        for (int i = 0; i < 26; ++i) {
            char c = static_cast<char>('A' + i);
            if (c == 'I' || c == 'O') {
                // Still update prev state, map O->0 ignored, I->1 ignored
                prev_keys_[SDL_SCANCODE_A + i] = keys[SDL_SCANCODE_A + i];
                continue;
            }
            check_key(static_cast<SDL_Scancode>(SDL_SCANCODE_A + i), c);
        }
        check_key(SDL_SCANCODE_2, '2');
        check_key(SDL_SCANCODE_3, '3');
        check_key(SDL_SCANCODE_4, '4');
        check_key(SDL_SCANCODE_5, '5');
        check_key(SDL_SCANCODE_6, '6');
        check_key(SDL_SCANCODE_7, '7');
        check_key(SDL_SCANCODE_8, '8');
        check_key(SDL_SCANCODE_9, '9');
        check_key(SDL_SCANCODE_BACKSPACE, '\b');
        check_key(SDL_SCANCODE_RETURN, '\r');
        check_key(SDL_SCANCODE_KP_ENTER, '\r');
        return result;
    }

private:
    struct PendingEvent {
        NetEvent ev;
        int retries_left;
        uint32_t last_tx_ms;
    };

    static void pack_header(uint8_t* dst, PktType type, uint8_t flags = 0) {
        dst[0] = static_cast<uint8_t>(kMagic[0]);
        dst[1] = static_cast<uint8_t>(kMagic[1]);
        dst[2] = static_cast<uint8_t>(kMagic[2]);
        dst[3] = static_cast<uint8_t>(kMagic[3]);
        dst[4] = kProtoVersion;
        dst[5] = static_cast<uint8_t>(type);
        dst[6] = flags;
        dst[7] = 0;
    }

    void begin_session(Role r, const std::string& code) {
        std::string relay_str;
        {
            std::lock_guard<std::mutex> lk(mu_);
            relay_str = relay_addr_str_;
            error_text_.clear();
            room_code_ = (r == Role::Guest) ? code : "";
            requested_code_ = (r == Role::Host) ? code : "";
            has_remote_lobby_ = false;
            has_remote_state_ = false;
            has_local_lobby_ = false;
            remote_events_.clear();
            pending_outbound_events_.clear();
            last_remote_event_seq_ = 0;
            local_event_seq_ = 0;
        }

        std::string host;
        uint16_t port = 46464;
        if (!parse_host_port(relay_str, host, port)) {
            std::lock_guard<std::mutex> lk(mu_);
            state_.store(static_cast<uint32_t>(State::Error));
            error_text_ = "BAD RELAY ADDR";
            return;
        }

        net_startup();

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        std::string port_str = std::to_string(port);
        if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || res == nullptr) {
            std::lock_guard<std::mutex> lk(mu_);
            state_.store(static_cast<uint32_t>(State::Error));
            error_text_ = "RELAY DNS FAIL";
            std::fprintf(stderr, "[pw64-online] DNS resolve failed for %s:%u\n", host.c_str(), port);
            return;
        }

        intptr_t s = net_open_udp();
        if (s == kNoSocket) {
            freeaddrinfo(res);
            std::lock_guard<std::mutex> lk(mu_);
            state_.store(static_cast<uint32_t>(State::Error));
            error_text_ = "SOCKET ERROR";
            return;
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            sock_ = s;
            std::memcpy(&relay_sockaddr_, res->ai_addr, sizeof(sockaddr_in));
            has_relay_addr_ = true;
            role_.store(static_cast<uint32_t>(r));
            state_.store(static_cast<uint32_t>(State::Connecting));
            peer_connected_.store(false);
            ping_ms_.store(0);
        }
        freeaddrinfo(res);

        std::fprintf(stderr, "[pw64-online] %s connecting to relay %s:%u (code='%s')\n",
                     r == Role::Host ? "HOST" : "GUEST", host.c_str(), port, code.c_str());
        std::fflush(stderr);

        running_.store(true);
        worker_ = std::thread([this]() { network_loop(); });
    }

    void send_lobby_locked() {
        uint8_t pkt[8 + kCodeLen + kLobbyWords * 4];
        pack_header(pkt, PKT_LOBBY_SYNC);
        std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
        for (size_t i = 0; i < kLobbyWords; ++i) {
            write_u32_le(pkt + 8 + kCodeLen + i * 4, local_lobby_[i]);
        }
        net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
    }

    void send_event_pkt_locked(const NetEvent& ev) {
        uint8_t pkt[8 + kCodeLen + 16];
        pack_header(pkt, PKT_EVENT);
        std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
        write_u32_le(pkt + 8 + kCodeLen + 0, ev.seq);
        write_u32_le(pkt + 8 + kCodeLen + 4, ev.type);
        write_u32_le(pkt + 8 + kCodeLen + 8, ev.a);
        write_u32_le(pkt + 8 + kCodeLen + 12, ev.b);
        net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
    }

    void network_loop() {
        uint32_t start_ms = now_ms();
        uint32_t last_handshake_ms = 0;
        uint32_t last_ping_ms = 0;

        while (running_.load()) {
            uint32_t t = now_ms();

            // 1. Outgoing control / keepalive / event retries
            {
                std::lock_guard<std::mutex> lk(mu_);
                State st = static_cast<State>(state_.load());
                Role r = static_cast<Role>(role_.load());

                if (st == State::Connecting && (t - last_handshake_ms >= 300 || last_handshake_ms == 0)) {
                    last_handshake_ms = t;
                    if (r == Role::Host) {
                        uint8_t pkt[8 + kCodeLen];
                        pack_header(pkt, PKT_CREATE);
                        if (requested_code_.size() == kCodeLen) {
                            std::memcpy(pkt + 8, requested_code_.data(), kCodeLen);
                            net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
                        } else {
                            net_send(sock_, pkt, 8, relay_sockaddr_);
                        }
                    } else if (r == Role::Guest && room_code_.size() == kCodeLen) {
                        uint8_t pkt[8 + kCodeLen];
                        pack_header(pkt, PKT_JOIN);
                        std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
                        net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
                    }
                    if (t - start_ms > 8000) {
                        state_.store(static_cast<uint32_t>(State::Error));
                        error_text_ = "RELAY TIMEOUT";
                        std::fprintf(stderr, "[pw64-online] relay connection timed out\n");
                    }
                } else if ((st == State::WaitingPeer || st == State::Connected) &&
                           room_code_.size() == kCodeLen && (t - last_ping_ms >= 1000)) {
                    last_ping_ms = t;
                    uint8_t pkt[8 + kCodeLen + 4];
                    pack_header(pkt, PKT_PING);
                    std::memcpy(pkt + 8, room_code_.data(), kCodeLen);
                    write_u32_le(pkt + 8 + kCodeLen, t);
                    net_send(sock_, pkt, sizeof(pkt), relay_sockaddr_);
                }

                // Retransmit recent reliable events
                for (auto it = pending_outbound_events_.begin(); it != pending_outbound_events_.end();) {
                    if (t - it->last_tx_ms >= 35) {
                        send_event_pkt_locked(it->ev);
                        it->last_tx_ms = t;
                        it->retries_left--;
                    }
                    if (it->retries_left <= 0) {
                        it = pending_outbound_events_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // 2. Drain all incoming UDP packets
            for (int burst = 0; burst < 32; ++burst) {
                uint8_t buf[2048];
                int n = -1;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (sock_ != kNoSocket) {
                        n = net_recv(sock_, buf, sizeof(buf));
                    }
                }
                if (n < 8) {
                    break;
                }
                if (std::memcmp(buf, kMagic, 4) != 0 || buf[4] != kProtoVersion) {
                    continue;
                }
                handle_packet(buf, static_cast<size_t>(n));
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }

    void handle_packet(const uint8_t* buf, size_t len) {
        const auto type = static_cast<PktType>(buf[5]);
        std::lock_guard<std::mutex> lk(mu_);

        switch (type) {
        case PKT_CREATED:
            if (len >= 8 + kCodeLen) {
                room_code_.assign(reinterpret_cast<const char*>(buf + 8), kCodeLen);
                if (static_cast<State>(state_.load()) != State::Connected) {
                    state_.store(static_cast<uint32_t>(State::WaitingPeer));
                }
                std::fprintf(stderr, "[pw64-online] room CREATED: code=%s\n", room_code_.c_str());
                std::fflush(stderr);
            }
            break;

        case PKT_MATCHED:
            if (len >= 8 + kCodeLen + 2) {
                room_code_.assign(reinterpret_cast<const char*>(buf + 8), kCodeLen);
                peer_connected_.store(true);
                state_.store(static_cast<uint32_t>(State::Connected));
                error_text_.clear();
                std::fprintf(stderr, "[pw64-online] MATCHED in room %s (role=%u)\n",
                             room_code_.c_str(), role_.load());
                std::fflush(stderr);
                if (has_local_lobby_) {
                    send_lobby_locked();
                }
            }
            break;

        case PKT_PONG:
            if (len >= 8 + kCodeLen + 6) {
                uint32_t sent_ms = read_u32_le(buf + 8 + kCodeLen);
                uint32_t rtt = now_ms() - sent_ms;
                if (rtt > 999) rtt = 999;
                ping_ms_.store(rtt);
                bool peer_ok = buf[8 + kCodeLen + 4] != 0;
                if (peer_ok && !peer_connected_.load()) {
                    peer_connected_.store(true);
                    state_.store(static_cast<uint32_t>(State::Connected));
                }
            }
            break;

        case PKT_ERROR:
            if (len >= 9) {
                std::string msg(reinterpret_cast<const char*>(buf + 9), len - 9);
                if (msg.empty()) msg = "RELAY ERROR";
                error_text_ = msg;
                state_.store(static_cast<uint32_t>(State::Error));
                std::fprintf(stderr, "[pw64-online] relay error: %s\n", error_text_.c_str());
                std::fflush(stderr);
            }
            break;

        case PKT_PEER_LEFT:
            peer_connected_.store(false);
            has_remote_lobby_ = false;
            has_remote_state_ = false;
            // The next peer numbers its events from the start again.
            remote_events_.clear();
            last_remote_event_seq_ = 0;
            if (static_cast<Role>(role_.load()) == Role::Host) {
                state_.store(static_cast<uint32_t>(State::WaitingPeer));
            } else {
                state_.store(static_cast<uint32_t>(State::Error));
                error_text_ = "HOST LEFT";
            }
            std::fprintf(stderr, "[pw64-online] peer left room %s\n", room_code_.c_str());
            std::fflush(stderr);
            break;

        case PKT_LOBBY_SYNC:
            if (len >= 8 + kCodeLen + kLobbyWords * 4) {
                for (size_t i = 0; i < kLobbyWords; ++i) {
                    remote_lobby_[i] = read_u32_le(buf + 8 + kCodeLen + i * 4);
                }
                has_remote_lobby_ = true;
                if (!peer_connected_.load()) {
                    peer_connected_.store(true);
                    state_.store(static_cast<uint32_t>(State::Connected));
                }
            }
            break;

        case PKT_STATE:
            if (len >= 8 + kCodeLen + kStateWords * 4) {
                uint32_t seq = read_u32_le(buf + 8 + kCodeLen);
                if (!has_remote_state_ || seq >= remote_state_[0] || (remote_state_[0] - seq) > 10000u) {
                    for (size_t i = 0; i < kStateWords; ++i) {
                        remote_state_[i] = read_u32_le(buf + 8 + kCodeLen + i * 4);
                    }
                    has_remote_state_ = true;
                    remote_state_rx_ms_ = now_ms();
                }
            }
            break;

        case PKT_EVENT:
            if (len >= 8 + kCodeLen + 16) {
                NetEvent ev;
                ev.seq = read_u32_le(buf + 8 + kCodeLen + 0);
                ev.type = read_u32_le(buf + 8 + kCodeLen + 4);
                ev.a = read_u32_le(buf + 8 + kCodeLen + 8);
                ev.b = read_u32_le(buf + 8 + kCodeLen + 12);
                if (ev.seq > last_remote_event_seq_ || (last_remote_event_seq_ - ev.seq) > 10000u) {
                    last_remote_event_seq_ = ev.seq;
                    if (remote_events_.size() < 64) {
                        remote_events_.push_back(ev);
                    }
                }
            }
            break;

        default:
            break;
        }
    }

    std::mutex mu_;
    std::string relay_addr_str_;
    sockaddr_in relay_sockaddr_{};
    bool has_relay_addr_ = false;
    intptr_t sock_ = kNoSocket;

    std::atomic<bool> running_{ false };
    std::thread worker_;

    std::atomic<uint32_t> role_{ 0 };
    std::atomic<uint32_t> state_{ 0 };
    std::atomic<bool> peer_connected_{ false };
    std::atomic<uint32_t> ping_ms_{ 0 };

    std::string room_code_;
    std::string requested_code_;
    std::string error_text_;

    std::array<uint32_t, kLobbyWords> local_lobby_{};
    std::array<uint32_t, kLobbyWords> remote_lobby_{};
    bool has_local_lobby_ = false;
    bool has_remote_lobby_ = false;
    uint32_t last_lobby_tx_ms_ = 0;

    std::array<uint32_t, kStateWords> remote_state_{};
    bool has_remote_state_ = false;
    uint32_t remote_state_rx_ms_ = 0;
    uint32_t last_state_tx_ms_ = 0;

    uint32_t local_event_seq_ = 0;
    uint32_t last_remote_event_seq_ = 0;
    std::deque<NetEvent> remote_events_;
    std::deque<PendingEvent> pending_outbound_events_;

    std::array<uint8_t, SDL_NUM_SCANCODES> prev_keys_{};
};

OnlineEngine& engine() {
    static OnlineEngine g_engine;
    return g_engine;
}

}  // namespace

std::string get_relay_server() { return engine().get_relay_server(); }
void set_relay_server(const std::string& host_port) { engine().set_relay_server(host_port); }
Role get_role() { return engine().get_role(); }
bool is_active() { return engine().get_role() != Role::Offline; }
State get_state() { return engine().get_state(); }
uint32_t get_ping_ms() { return engine().get_ping_ms(); }
std::string get_room_code() { return engine().get_room_code(); }
std::string get_error_text() { return engine().get_error_text(); }
void start_host(const std::string& requested_code) { engine().start_host(requested_code); }
void start_join(const std::string& code6) { engine().start_join(code6); }
void disconnect() { engine().disconnect(); }

// ---------------------------------------------------------------------------
//  MIPS C Patch Host Bridges (eu/recomp/eu_syms.ld @ 0x8F002020+)
// ---------------------------------------------------------------------------
extern "C" void pw64_online_mode(uint8_t* /*rdram*/, recomp_context* ctx) {
    ctx->r2 = static_cast<uint32_t>(get_role());
}

extern "C" void pw64_online_status(uint8_t* /*rdram*/, recomp_context* ctx) {
    uint32_t st = static_cast<uint32_t>(get_state()) & 0xFu;
    uint32_t ping = get_ping_ms() & 0xFFFFu;
    uint32_t peer = engine().peer_connected() ? 1u : 0u;
    ctx->r2 = st | (ping << 8) | (peer << 24);
}

extern "C" void pw64_online_host_start(uint8_t* /*rdram*/, recomp_context* /*ctx*/) {
    start_host();
}

extern "C" void pw64_online_join_start(uint8_t* rdram, recomp_context* ctx) {
    std::string code = read_rdram_string(rdram, ctx->r4, 16);
    start_join(code);
}

extern "C" void pw64_online_disconnect(uint8_t* /*rdram*/, recomp_context* /*ctx*/) {
    disconnect();
}

extern "C" void pw64_online_get_code(uint8_t* rdram, recomp_context* ctx) {
    write_rdram_string(rdram, ctx->r4, get_room_code(), 8);
}

extern "C" void pw64_online_get_error(uint8_t* rdram, recomp_context* ctx) {
    write_rdram_string(rdram, ctx->r4, get_error_text(), 32);
}

extern "C" void pw64_online_get_relay(uint8_t* rdram, recomp_context* ctx) {
    write_rdram_string(rdram, ctx->r4, get_relay_server(), 48);
}

extern "C" void pw64_online_get_env_join(uint8_t* rdram, recomp_context* ctx) {
    const char* env = std::getenv("PW64_ONLINE_JOIN_CODE");
    std::string code = (env != nullptr) ? sanitize_code6(env) : "";
    write_rdram_string(rdram, ctx->r4, code, 8);
    ctx->r2 = (code.size() == kCodeLen) ? 1u : 0u;
}

extern "C" void pw64_online_sync_lobby(uint8_t* rdram, recomp_context* ctx) {
    gpr loc_ptr = ctx->r4;
    gpr rem_ptr = ctx->r5;
    std::array<uint32_t, kLobbyWords> loc{};
    std::array<uint32_t, kLobbyWords> rem{};
    for (size_t i = 0; i < kLobbyWords; ++i) {
        loc[i] = MEM_W(static_cast<int32_t>(i * 4), loc_ptr);
    }
    bool ok = engine().sync_lobby(loc, rem);
    if (ok && static_cast<uint32_t>(rem_ptr) != 0) {
        for (size_t i = 0; i < kLobbyWords; ++i) {
            MEM_W(static_cast<int32_t>(i * 4), rem_ptr) = rem[i];
        }
    }
    ctx->r2 = ok ? 1u : 0u;
}

extern "C" void pw64_online_send_state(uint8_t* rdram, recomp_context* ctx) {
    gpr ptr = ctx->r4;
    std::array<uint32_t, kStateWords> words{};
    for (size_t i = 0; i < kStateWords; ++i) {
        words[i] = MEM_W(static_cast<int32_t>(i * 4), ptr);
    }
    engine().send_state(words);
}

extern "C" void pw64_online_recv_state(uint8_t* rdram, recomp_context* ctx) {
    gpr out_ptr = ctx->r4;
    std::array<uint32_t, kStateWords> words{};
    bool ok = engine().recv_state(words);
    if (ok && static_cast<uint32_t>(out_ptr) != 0) {
        for (size_t i = 0; i < kStateWords; ++i) {
            MEM_W(static_cast<int32_t>(i * 4), out_ptr) = words[i];
        }
    }
    ctx->r2 = ok ? 1u : 0u;
}

extern "C" void pw64_online_send_event(uint8_t* /*rdram*/, recomp_context* ctx) {
    uint32_t type = static_cast<uint32_t>(ctx->r4);
    uint32_t a = static_cast<uint32_t>(ctx->r5);
    uint32_t b = static_cast<uint32_t>(ctx->r6);
    engine().send_event(type, a, b);
}

extern "C" void pw64_online_poll_event(uint8_t* rdram, recomp_context* ctx) {
    gpr out_ptr = ctx->r4;
    uint32_t type = 0, a = 0, b = 0;
    bool ok = engine().poll_event(type, a, b);
    if (ok && static_cast<uint32_t>(out_ptr) != 0) {
        MEM_W(0, out_ptr) = type;
        MEM_W(4, out_ptr) = a;
        MEM_W(8, out_ptr) = b;
    }
    ctx->r2 = ok ? 1u : 0u;
}

extern "C" void pw64_online_poll_key(uint8_t* /*rdram*/, recomp_context* ctx) {
    ctx->r2 = engine().poll_keyboard_char();
}

}  // namespace pw64::online
