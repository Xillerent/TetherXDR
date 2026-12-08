#include "transport/wired_port_rendezvous.h"

#include <cassert>
#include <thread>
#include <vector>

namespace {
bool ReceiveExact(SOCKET socket, char* data, int size) {
    int received = 0;
    while (received < size) {
        const int count = recv(socket, data + received, size - received, 0);
        if (count <= 0) return false;
        received += count;
    }
    return true;
}

bool SendExact(SOCKET socket, const char* data, int size) {
    int sent = 0;
    while (sent < size) {
        const int count = send(socket, data + sent, size - sent, 0);
        if (count <= 0) return false;
        sent += count;
    }
    return true;
}
}

int main() {
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(listener != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    assert(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    int addressSize = sizeof(address);
    assert(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &addressSize) == 0);
    assert(listen(listener, 1) == 0);

    constexpr uint16_t arbitraryPort = 41837;
    std::thread server([listener] {
        SOCKET peer = accept(listener, nullptr, nullptr);
        assert(peer != INVALID_SOCKET);
        char query[sizeof(tetherxdr::kWiredPortQuery)]{};
        assert(ReceiveExact(peer, query, sizeof(query)));
        for (size_t i = 0; i < sizeof(query); ++i)
            assert(static_cast<unsigned char>(query[i]) == tetherxdr::kWiredPortQuery[i]);
        const char response[] = {'T', 'X', 'D', 'P', 1, 0,
            static_cast<char>(arbitraryPort >> 8), static_cast<char>(arbitraryPort & 0xff)};
        assert(SendExact(peer, response, sizeof(response)));
        closesocket(peer);
    });

    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(client != INVALID_SOCKET);
    assert(connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    uint16_t discoveredPort = 0;
    assert(tetherxdr::QueryWiredServicePort(client, discoveredPort));
    assert(discoveredPort == arbitraryPort);
    closesocket(client);
    server.join();
    closesocket(listener);
    WSACleanup();
}
