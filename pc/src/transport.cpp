#include "transport.h"

#include <ws2tcpip.h>
#include <chrono>
#include <cstdio>

namespace paddisplay::host {

bool InitWinsock() {
    WSADATA wsa{};
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void CleanupWinsock() {
    WSACleanup();
}

SOCKET CreateListenSocket(uint16_t port) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }

    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::printf("[Transport] bind(%u) failed: %d\n", port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    if (listen(s, 1) == SOCKET_ERROR) {
        std::printf("[Transport] listen(%u) failed: %d\n", port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

SOCKET AcceptClient(SOCKET listen_sock, int send_buf_bytes) {
    SOCKET c = accept(listen_sock, nullptr, nullptr);
    if (c == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }
    int nodelay = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    if (send_buf_bytes > 0) {
        setsockopt(c, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&send_buf_bytes), sizeof(send_buf_bytes));
    }
    DWORD snd_timeout_ms = 3000;
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&snd_timeout_ms), sizeof(snd_timeout_ms));
    int keepalive = 1;
    setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));
    return c;
}

void CloseSocket(SOCKET& sock) {
    if (sock != INVALID_SOCKET) {
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
}

bool SendAll(SOCKET sock, const void* data, size_t size) {
    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    size_t sent_total = 0;
    while (sent_total < size) {
        int n = send(sock, reinterpret_cast<const char*>(ptr + sent_total),
            static_cast<int>(size - sent_total), 0);
        if (n <= 0) {
            return false;
        }
        sent_total += static_cast<size_t>(n);
    }
    return true;
}

bool RecvAll(SOCKET sock, void* data, size_t size) {
    uint8_t* ptr = static_cast<uint8_t*>(data);
    size_t got_total = 0;
    while (got_total < size) {
        int n = recv(sock, reinterpret_cast<char*>(ptr + got_total),
            static_cast<int>(size - got_total), 0);
        if (n <= 0) {
            return false;
        }
        got_total += static_cast<size_t>(n);
    }
    return true;
}

bool SendPacket(
    SOCKET sock,
    proto::MsgType type,
    uint16_t flags,
    uint32_t timestamp_us,
    const void* payload,
    uint32_t payload_size) {
    proto::PacketHeader hdr{};
    hdr.magic = proto::kProtocolMagic;
    hdr.version = proto::kProtocolVersion;
    hdr.msg_type = static_cast<uint8_t>(type);
    hdr.flags = flags;
    hdr.payload_size = payload_size;
    hdr.timestamp_us = timestamp_us;

    if (!SendAll(sock, &hdr, sizeof(hdr))) {
        return false;
    }
    if (payload_size > 0 && payload != nullptr) {
        return SendAll(sock, payload, payload_size);
    }
    return true;
}

bool RecvPacket(
    SOCKET sock,
    proto::PacketHeader& out_header,
    std::vector<uint8_t>& out_payload) {
    if (!RecvAll(sock, &out_header, sizeof(out_header))) {
        return false;
    }
    if (out_header.magic != proto::kProtocolMagic || out_header.version != proto::kProtocolVersion) {
        return false;
    }
    if (out_header.payload_size > 16u * 1024u * 1024u) {
        return false;
    }
    out_payload.resize(out_header.payload_size);
    if (out_header.payload_size > 0) {
        return RecvAll(sock, out_payload.data(), out_header.payload_size);
    }
    return true;
}

uint32_t NowUs32() {
    using namespace std::chrono;
    auto us = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    return static_cast<uint32_t>(us & 0xFFFFFFFFull);
}

} // namespace paddisplay::host
