#pragma once
// Encrypted networking over UDP: client-server, plus direct links between clients that the server introduces.
// Independent of Engine. Create a Net only in multiplayer games, and poll it at the start of every tick.
//
// shortcut: traffic is encrypted but nobody's identity is proven, so a machine in the middle could pose as the
// server. Add certificates and a login before a public release.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

using Peer = uint32_t;
constexpr Peer serverPeer = 0; // clients get 1, 2, 3, ... and the same number is never reused
constexpr size_t maxMessageSize = 512 * 1024 - 1; // bytes in one message

struct NetEvent {
    enum Type { Connected, Disconnected, Message } type; // a failed connection attempt is also Disconnected
    Peer peer;
    std::vector<uint8_t> data; // Message only. Never trust it: it can come from a modified client
};

class Net {
public:
    // stunServers: comma-separated "host:port" list. Direct links outside a LAN need at least one. Network settings
    // apply to the whole program, so only the list given to the first Net counts.
    explicit Net(const std::string& stunServers = "");
    ~Net();
    Net(const Net&) = delete;
    Net& operator=(const Net&) = delete;

    void host(uint16_t port, size_t maxClients = 64);
    void connect(const std::string& address); // numeric, like "127.0.0.1:27015"
    std::vector<NetEvent> poll();

    // Reliable messages arrive in order. Unreliable ones may be lost but never wait: use them for state that the next
    // message replaces anyway. A message over maxMessageSize throws. A peer so far behind that more than 8 MiB of
    // reliable messages wait for it is disconnected, rather than losing one silently.
    void send(Peer peer, std::span<const uint8_t> data, bool reliable = true);
    void broadcast(std::span<const uint8_t> data, bool reliable = true); // to every connected peer
    // Messages already sent still go out, as long as this Net lives long enough to send them.
    void disconnect(Peer peer);

    // Server only: lets two clients talk directly. Each gets a Connected event for the other, or Disconnected if
    // their routers make it impossible. They learn each other's IP address. Call it again to retry a lost link.
    void link(Peer a, Peer b);

    Peer id() const; // this client's own number, known once connected
    int ping(Peer peer) const; // milliseconds, -1 if unknown

    // Makes this program's connections worse, for testing.
    static void simulateBadNetwork(int lagMs, float lossPercent);

private:
    struct State;
    std::unique_ptr<State> state;
};

// Packs values into a message:  Writer w; w << uint8_t(1) << position << name; net.send(peer, w);
// shortcut: raw little-endian memory, fine between PC, console and phone CPUs
// Structs go as they are in memory, including any padding bytes between members, so send structs without gaps.
class Writer {
public:
    template <class T>
        requires(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> && !std::is_array_v<T> &&
                 !std::is_convertible_v<T, std::string_view>)
    Writer& operator<<(const T& value) {
        auto* bytes = reinterpret_cast<const uint8_t*>(&value);
        data.insert(data.end(), bytes, bytes + sizeof(T));
        return *this;
    }
    Writer& operator<<(std::string_view text) {
        *this << uint32_t(text.size());
        data.insert(data.end(), text.begin(), text.end());
        return *this;
    }
    operator std::span<const uint8_t>() const { return data; }

private:
    std::vector<uint8_t> data;
};

// Unpacks in the same order. Reading past the end gives zeros and makes ok() false, so check it before using values.
class Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : data(data) {}
    template <class T>
        requires(std::is_arithmetic_v<T> || std::is_class_v<T>) && std::is_trivially_copyable_v<T>
    T read() {
        static_assert(!std::is_same_v<T, bool>, "read a uint8_t: other values than 0 and 1 may arrive");
        T value{};
        if (take(sizeof(T))) std::memcpy(&value, data.data() + position - sizeof(T), sizeof(T));
        return value;
    }
    std::string readString() {
        uint32_t size = read<uint32_t>();
        if (!take(size)) return {};
        return std::string(reinterpret_cast<const char*>(data.data()) + position - size, size);
    }
    std::span<const uint8_t> rest() const { return data.subspan(position); }
    bool ok() const { return valid; }

private:
    bool take(size_t size) {
        if (size > data.size() - position) valid = false;
        if (valid) position += size;
        return valid;
    }
    std::span<const uint8_t> data;
    size_t position = 0;
    bool valid = true;
};
