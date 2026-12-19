// A server and two clients in separate processes, over a bad network: messages, a direct link, and disconnecting.
#include "net.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>

static const char* role = "server";
static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED (%s): %s\n", role, what);
    std::exit(1);
}

constexpr int numbers = 100;
constexpr size_t bigSize = 200'000;
enum : uint8_t { Number, Big, Done };

static int client(const char* address) {
    role = "client";
    Net net;
    Net::simulateBadNetwork(30, 10);
    net.connect(address);
    int received = 0;
    bool big = false, reported = false;
    for (Uint64 start = SDL_GetTicks(); SDL_GetTicks() - start < 25000; SDL_Delay(5)) {
        for (NetEvent& event : net.poll()) {
            if (event.type == NetEvent::Connected && event.peer != serverPeer) {
                require(net.id() == 3 - event.peer, "linked to the other client");
                for (int i = 0; i < numbers; i++) net.send(event.peer, Writer() << uint8_t(Number) << i);
            }
            if (event.type == NetEvent::Message) {
                Reader reader(event.data);
                uint8_t kind = reader.read<uint8_t>();
                if (kind == Number) {
                    require(event.peer != serverPeer, "numbers come directly from the other client");
                    require(reader.read<int>() == received && reader.ok(), "reliable messages arrive in order");
                    received++;
                } else if (kind == Big) {
                    std::string text = reader.readString();
                    require(reader.ok() && text == std::string(bigSize, 'x'), "large message is intact");
                    big = true;
                }
            }
            if (event.type == NetEvent::Disconnected && event.peer == serverPeer) {
                require(reported, "disconnected only after finishing");
                return 0;
            }
        }
        if (received == numbers && big && !reported) {
            net.send(serverPeer, Writer() << uint8_t(Done));
            reported = true;
        }
    }
    std::fprintf(stderr, "client %u: received %d, big %d\n", net.id(), received, big);
    require(false, "client finished in time");
    return 1;
}

static void checkReader() {
    Writer writer;
    writer << 1.5f << "text" << uint8_t(7);
    Reader good(writer);
    require(good.read<float>() == 1.5f && good.readString() == "text" && good.read<uint8_t>() == 7 && good.ok(), "round trip");
    require(good.read<int>() == 0 && !good.ok(), "reading past the end fails");
    Writer lying;
    lying << uint32_t(0xffffffff);
    Reader bad(lying);
    require(bad.readString().empty() && !bad.ok(), "a false length is refused");
}

int main(int argc, char** argv) {
    if (argc > 1) return client(argv[1]);
    checkReader();

    Net net;
    int port = 0;
    for (int tries = 0; !port; tries++) {
        int candidate = 20000 + SDL_rand(40000);
        try {
            net.host(uint16_t(candidate), 2);
            port = candidate;
        } catch (const std::exception&) { require(tries < 10, "find a free port"); }
    }
    std::string address = "127.0.0.1:" + std::to_string(port);
    const char* args[]{argv[0], address.c_str(), nullptr};
    SDL_Process* children[2];
    for (auto& child : children) require(child = SDL_CreateProcess(args, false), "start a client");

    int connected = 0, done = 0, left = 0;
    for (Uint64 start = SDL_GetTicks(); left < 2; SDL_Delay(5)) {
        require(SDL_GetTicks() - start < 30000, "server finished in time");
        for (NetEvent& event : net.poll()) {
            if (event.type == NetEvent::Connected && ++connected == 2) {
                net.link(1, 2);
                net.broadcast(Writer() << uint8_t(Big) << std::string(bigSize, 'x'));
            }
            if (event.type == NetEvent::Message) {
                require(event.data.size() == 1 && event.data[0] == Done, "client reports success");
                require(net.ping(event.peer) >= 30, "ping includes the simulated lag");
                if (++done == 2) net.disconnect(1), net.disconnect(2);
            }
            if (event.type == NetEvent::Disconnected) left++;
        }
    }
    require(done == 2, "both clients finished");
    for (auto* child : children) {
        int code = -1;
        SDL_WaitProcess(child, true, &code);
        require(code == 0, "client exits cleanly");
        SDL_DestroyProcess(child);
    }
    std::puts("net test passed");
}
