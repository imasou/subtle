#include "net.h"

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingcustomsignaling.h>
#include <steam/steamnetworkingsockets.h>

#include <map>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>
#include <utility>

namespace {

// First byte of every packet. Everything but Game is internal.
enum Kind : uint8_t {
    Game,
    Welcome, // server to client: your peer number
    Link,    // server to client: you may link to this peer; second value says who starts
    Signal,  // between linked clients, by way of the server, while their link is being set up
};

using Signals = std::vector<std::pair<Peer, std::vector<uint8_t>>>;

static_assert(maxMessageSize + 1 == k_cbMaxSteamNetworkingSocketsMessageSizeSend); // one byte is the Kind

struct Outbox { // filled by library threads, emptied by poll
    std::mutex mutex;
    Signals signals;
};

struct Signaling final : ISteamNetworkingConnectionSignaling {
    std::shared_ptr<Outbox> outbox;
    Peer peer;
    Signaling(std::shared_ptr<Outbox> outbox, Peer peer) : outbox(std::move(outbox)), peer(peer) {}
    bool SendSignal(HSteamNetConnection, const SteamNetConnectionInfo_t&, const void* data, int size) override {
        auto* bytes = static_cast<const uint8_t*>(data);
        std::lock_guard lock(outbox->mutex);
        outbox->signals.emplace_back(peer, std::vector<uint8_t>(bytes, bytes + size));
        return true;
    }
    void Release() override { delete this; }
};

int instances = 0;

void startLibrary(const std::string& stunServers) {
    if (instances++ > 0) return;
    // Linked clients must have different names. These are random, and prove nothing.
    SteamNetworkingIdentity identity;
    std::random_device random;
    identity.SetGenericString(("p" + std::to_string(random()) + std::to_string(random())).c_str());
    SteamNetworkingErrMsg error;
    if (!GameNetworkingSockets_Init(&identity, error)) {
        instances--;
        throw std::runtime_error(std::string("Cannot start networking: ") + error);
    }
    auto* utils = SteamNetworkingUtils();
    // Room for reliable messages that wait for a slow connection. The library's 512 KiB fills in one busy tick.
    utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_SendBufferSize, 8 * 1024 * 1024);
    utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable,
                                     k_nSteamNetworkingConfig_P2P_Transport_ICE_Enable_All);
    utils->SetGlobalConfigValueString(k_ESteamNetworkingConfig_P2P_STUN_ServerList, stunServers.c_str());
}

} // namespace

struct Net::State {
    struct Connection {
        HSteamNetConnection handle;
        bool ready = false; // Connected has been reported
    };
    std::map<Peer, Connection> peers;
    std::vector<NetEvent> events;
    HSteamListenSocket listener = k_HSteamListenSocket_Invalid;
    size_t maxClients = 0;
    Peer self = 0, nextClient = 1;
    std::set<std::pair<Peer, Peer>> introduced; // server: pairs allowed to signal each other
    std::set<Peer> allowed;                     // client: peers the server introduced
    std::shared_ptr<Outbox> outbox = std::make_shared<Outbox>();

    static inline std::vector<State*> all; // status callbacks carry no context, so look the owner up

    bool isServer() const { return listener != k_HSteamListenSocket_Invalid; }

    void sendKind(Peer peer, Kind kind, std::span<const uint8_t> data, bool reliable) {
        auto it = peers.find(peer);
        if (it == peers.end()) return;
        std::vector<uint8_t> packet{kind};
        packet.insert(packet.end(), data.begin(), data.end());
        EResult result = SteamNetworkingSockets()->SendMessageToConnection(
            it->second.handle, packet.data(), uint32_t(packet.size()),
            reliable ? k_nSteamNetworkingSend_ReliableNoNagle : k_nSteamNetworkingSend_UnreliableNoNagle, nullptr);
        // A lost reliable message breaks the promise that they arrive, so give up on the connection. Other failures
        // mean it is already closing, which the status callback handles.
        if (reliable && result == k_EResultLimitExceeded) drop(peer, !isServer() || it->second.ready, false);
    }

    // `linger` lets what is already queued go out before the connection closes.
    void drop(Peer peer, bool report, bool linger = true) {
        auto it = peers.find(peer);
        if (it == peers.end()) return;
        SteamNetworkingSockets()->CloseConnection(it->second.handle, 0, nullptr, linger);
        peers.erase(it);
        std::erase_if(introduced, [&](auto pair) { return pair.first == peer || pair.second == peer; });
        if (report) events.push_back({NetEvent::Disconnected, peer, {}});
    }

    void ready(Peer peer) {
        if (!peers.contains(peer)) return; // dropped while greeting it
        peers.at(peer).ready = true;
        events.push_back({NetEvent::Connected, peer, {}});
    }

    static void onStatus(SteamNetConnectionStatusChangedCallback_t* change) {
        for (State* state : all)
            if (state->handleStatus(*change)) return;
        // Nobody's: for example a connection that was dropped a moment ago.
        if (change->m_info.m_eState == k_ESteamNetworkingConnectionState_ClosedByPeer ||
            change->m_info.m_eState == k_ESteamNetworkingConnectionState_ProblemDetectedLocally)
            SteamNetworkingSockets()->CloseConnection(change->m_hConn, 0, nullptr, false);
    }

    bool handleStatus(const SteamNetConnectionStatusChangedCallback_t& change) {
        auto status = change.m_info.m_eState;
        auto it = std::ranges::find_if(peers, [&](auto& entry) { return entry.second.handle == change.m_hConn; });
        if (it == peers.end()) {
            if (!isServer() || change.m_info.m_hListenSocket != listener ||
                status != k_ESteamNetworkingConnectionState_Connecting)
                return false;
            if (peers.size() >= maxClients ||
                SteamNetworkingSockets()->AcceptConnection(change.m_hConn) != k_EResultOK)
                SteamNetworkingSockets()->CloseConnection(change.m_hConn, 0, "server full", false);
            else
                peers[nextClient++] = {change.m_hConn};
            return true;
        }

        Peer peer = it->first;
        if (status == k_ESteamNetworkingConnectionState_Connected) {
            if (isServer()) sendKind(peer, Welcome, Writer() << peer, true);
            if (isServer() || peer != serverPeer) ready(peer); // clients are ready once Welcome arrives
        } else if (status == k_ESteamNetworkingConnectionState_ClosedByPeer ||
                   status == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) {
            receive(peer); // the last messages may still be waiting
            if (peers.contains(peer)) drop(peer, !isServer() || it->second.ready);
        }
        return true;
    }

    void receive(Peer peer) {
        // Looked up every time: handling a message can drop the peer.
        for (auto it = peers.find(peer); it != peers.end(); it = peers.find(peer)) {
            if (!it->second.ready && (isServer() || peer != serverPeer)) return;
            SteamNetworkingMessage_t* message = nullptr;
            if (SteamNetworkingSockets()->ReceiveMessagesOnConnection(it->second.handle, &message, 1) < 1) return;
            auto* bytes = static_cast<const uint8_t*>(message->m_pData);
            std::vector<uint8_t> packet(bytes, bytes + message->m_cbSize);
            message->Release();
            if (!packet.empty()) handle(peer, packet);
        }
    }

    void handle(Peer from, const std::vector<uint8_t>& packet) {
        Reader reader(std::span<const uint8_t>(packet).subspan(1));
        if (packet[0] == Game) {
            if (peers.at(from).ready) events.push_back({NetEvent::Message, from, {packet.begin() + 1, packet.end()}});
            return;
        }
        Peer other = reader.read<Peer>();
        if (!reader.ok()) return;
        if (isServer()) {
            if (packet[0] == Signal && introduced.contains(std::minmax(from, other))) relay(from, other, reader);
        } else if (from == serverPeer) { // other clients may not give orders
            if (packet[0] == Welcome && !peers.at(from).ready) {
                self = other;
                ready(from);
            }
            if (packet[0] == Link) {
                uint8_t start = reader.read<uint8_t>();
                allowed.insert(other);
                if (start && reader.ok()) startLink(other);
            }
            if (packet[0] == Signal && allowed.contains(other)) receiveSignal(other, reader.rest());
        }
    }

    void relay(Peer from, Peer to, const Reader& reader) {
        std::vector<uint8_t> signal(sizeof from);
        std::memcpy(signal.data(), &from, sizeof from);
        signal.insert(signal.end(), reader.rest().begin(), reader.rest().end());
        sendKind(to, Signal, signal, true);
    }

    void startLink(Peer peer) {
        if (peers.contains(peer)) return;
        HSteamNetConnection handle = SteamNetworkingSockets()->ConnectP2PCustomSignaling(
            new Signaling(outbox, peer), nullptr, 0, 0, nullptr);
        if (handle == k_HSteamNetConnection_Invalid)
            events.push_back({NetEvent::Disconnected, peer, {}});
        else
            peers[peer] = {handle};
    }

    void receiveSignal(Peer peer, std::span<const uint8_t> signal) {
        struct Context final : ISteamNetworkingSignalingRecvContext {
            State* state;
            Peer peer;
            ISteamNetworkingConnectionSignaling* OnConnectRequest(HSteamNetConnection handle,
                                                                  const SteamNetworkingIdentity&, int) override {
                if (state->peers.contains(peer)) return nullptr;
                if (SteamNetworkingSockets()->AcceptConnection(handle) != k_EResultOK) return nullptr;
                state->peers[peer] = {handle};
                return new Signaling(state->outbox, peer);
            }
            void SendRejectionSignal(const SteamNetworkingIdentity&, const void*, int) override {}
        } context;
        context.state = this;
        context.peer = peer;
        SteamNetworkingSockets()->ReceivedP2PCustomSignal(signal.data(), int(signal.size()), &context);
    }

    void flushSignals() {
        Signals signals;
        {
            std::lock_guard lock(outbox->mutex);
            signals.swap(outbox->signals);
        }
        for (auto& [peer, signal] : signals) {
            std::vector<uint8_t> packet(sizeof peer);
            std::memcpy(packet.data(), &peer, sizeof peer);
            packet.insert(packet.end(), signal.begin(), signal.end());
            sendKind(serverPeer, Signal, packet, true);
        }
    }
};

Net::Net(const std::string& stunServers) {
    startLibrary(stunServers);
    state = std::make_unique<State>();
    State::all.push_back(state.get());
    SteamNetworkingUtils()->SetGlobalCallback_SteamNetConnectionStatusChanged(State::onStatus);
}

Net::~Net() {
    while (!state->peers.empty()) state->drop(state->peers.begin()->first, false);
    if (state->isServer()) SteamNetworkingSockets()->CloseListenSocket(state->listener);
    std::erase(State::all, state.get());
    if (--instances == 0) GameNetworkingSockets_Kill();
}

void Net::host(uint16_t port, size_t maxClients) {
    if (state->isServer() || !state->peers.empty()) throw std::runtime_error("This Net is already in use");
    SteamNetworkingIPAddr address;
    address.Clear(); // every network interface
    address.m_port = port;
    state->maxClients = maxClients;
    state->listener = SteamNetworkingSockets()->CreateListenSocketIP(address, 0, nullptr);
    if (!state->isServer()) throw std::runtime_error("Cannot listen on port " + std::to_string(port));
}

void Net::connect(const std::string& address) {
    if (state->isServer() || !state->peers.empty()) throw std::runtime_error("This Net is already in use");
    SteamNetworkingIPAddr parsed;
    if (!parsed.ParseString(address.c_str()) || parsed.m_port == 0)
        throw std::runtime_error("Not an address like 127.0.0.1:27015: " + address);
    HSteamNetConnection handle = SteamNetworkingSockets()->ConnectByIPAddress(parsed, 0, nullptr);
    if (handle == k_HSteamNetConnection_Invalid) throw std::runtime_error("Cannot connect to " + address);
    state->peers[serverPeer] = {handle};
}

std::vector<NetEvent> Net::poll() {
    SteamNetworkingSockets()->RunCallbacks();
    std::vector<Peer> ids;
    for (auto& [peer, link] : state->peers) ids.push_back(peer);
    for (Peer peer : ids) state->receive(peer);
    state->flushSignals();
    return std::exchange(state->events, {});
}

void Net::send(Peer peer, std::span<const uint8_t> data, bool reliable) {
    if (data.size() > maxMessageSize)
        throw std::runtime_error("Message of " + std::to_string(data.size()) + " bytes is too big, split it up");
    auto it = state->peers.find(peer);
    if (it != state->peers.end() && it->second.ready) state->sendKind(peer, Game, data, reliable);
}

void Net::broadcast(std::span<const uint8_t> data, bool reliable) {
    std::vector<Peer> ids; // a failed send drops its peer
    for (auto& [peer, link] : state->peers) ids.push_back(peer);
    for (Peer peer : ids) send(peer, data, reliable);
}

void Net::disconnect(Peer peer) { state->drop(peer, true); }

void Net::link(Peer a, Peer b) {
    if (!state->isServer() || a == b || !state->peers.contains(a) || !state->peers.contains(b)) return;
    // Sent every time, so that a link that failed can be tried again. A client ignores it while the link is up.
    state->introduced.insert(std::minmax(a, b));
    state->sendKind(b, Link, Writer() << a << uint8_t(0), true);
    state->sendKind(a, Link, Writer() << b << uint8_t(1), true);
}

Peer Net::id() const { return state->self; }

int Net::ping(Peer peer) const {
    auto it = state->peers.find(peer);
    SteamNetConnectionRealTimeStatus_t status;
    if (it == state->peers.end() ||
        SteamNetworkingSockets()->GetConnectionRealTimeStatus(it->second.handle, &status, 0, nullptr) != k_EResultOK)
        return -1;
    return status.m_nPing;
}

void Net::simulateBadNetwork(int lagMs, float lossPercent) {
    auto* utils = SteamNetworkingUtils();
    utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_FakePacketLag_Send, lagMs);
    utils->SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Send, lossPercent);
}
