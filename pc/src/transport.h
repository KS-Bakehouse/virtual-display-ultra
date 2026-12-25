#pragma once

#include "wire_protocol.h"

#include <winsock2.h>
#include <cstdint>
#include <vector>

namespace paddisplay::host {

bool InitWinsock();
void CleanupWinsock();

SOCKET CreateListenSocket(uint16_t port);
SOCKET AcceptClient(SOCKET listen_sock, int send_buf_bytes);
void CloseSocket(SOCKET& sock);

bool SendAll(SOCKET sock, const void* data, size_t size);
bool RecvAll(SOCKET sock, void* data, size_t size);

bool SendPacket(
    SOCKET sock,
    proto::MsgType type,
    uint16_t flags,
    uint32_t timestamp_us,
    const void* payload,
    uint32_t payload_size);

bool RecvPacket(
    SOCKET sock,
    proto::PacketHeader& out_header,
    std::vector<uint8_t>& out_payload);

uint32_t NowUs32();

} // namespace paddisplay::host
