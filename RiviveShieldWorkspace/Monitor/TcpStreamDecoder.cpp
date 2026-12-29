#include "p3_draft.hpp"
#include <Packet.h>
#include <PacketUtils.h>
#include <IPv4Layer.h>
#include <TcpLayer.h>
#include <TcpReassembly.h>
#include <algorithm>
#include <limits>
#include <tuple>

namespace rivive::p3_draft {
bool FlowKey::operator==(const FlowKey& other) const {
    return std::tie(clientAddress, clientPort, serverAddress, serverPort) ==
           std::tie(other.clientAddress, other.clientPort, other.serverAddress, other.serverPort);
}
TcpStreamDecoder::TcpStreamDecoder(CaptureConfiguration cfg, StreamSink sink)
    : configuration_(std::move(cfg)), sink_(std::move(sink)), reassembly_(nullptr), acceptedBytes_(0) {
    reset();
}
TcpStreamDecoder::~TcpStreamDecoder() { delete reassembly_; }
void TcpStreamDecoder::deliver(const StreamChunk& chunk) { sink_(chunk); }
void TcpStreamDecoder::reset() {
    delete reassembly_;
    reassembly_ = nullptr;
    activeFlows_.clear();
    acceptedBytes_ = 0;
    reassembly_ = new pcpp::TcpReassembly(
        [this](int8_t side, const pcpp::TcpStreamData& data, void*) {
            const auto& conn = data.getConnectionData();
            const bool firstIsClient = conn.dstPort == configuration_.loopbackPort;
            const FlowKey key{"127.0.0.1", firstIsClient ? conn.srcPort : conn.dstPort,
                              "127.0.0.1", configuration_.loopbackPort};
            const auto direction = ((side == 0) == firstIsClient) ? Direction::ClientToServer : Direction::ServerToClient;
            deliver({key, direction, data.isBytesMissing() ? nullptr : data.getData(),
                     data.isBytesMissing() ? 0 : data.getDataLength(), data.isBytesMissing(), false, false});
        }, nullptr, nullptr,
        [this](const pcpp::ConnectionData& conn, pcpp::TcpReassembly::ConnectionEndReason, void*) {
            const FlowKey key{"127.0.0.1", conn.dstPort == configuration_.loopbackPort ? conn.srcPort : conn.dstPort,
                              "127.0.0.1", configuration_.loopbackPort};
            deliver({key, Direction::ServerToClient, nullptr, 0, false, false, true});
            activeFlows_.erase(std::remove(activeFlows_.begin(), activeFlows_.end(), key), activeFlows_.end());
        });
}
Status TcpStreamDecoder::accept(const PacketView& view) {
    if (view.linkType != pcpp::LINKTYPE_NULL || !view.bytes || view.size < 44 ||
        view.size > configuration_.maxPacketBytes || view.size > std::numeric_limits<int>::max())
        return Error{ErrorCode::OutcomeUncertain, "Unsupported or incomplete loopback packet."};
    // The Windows loopback frame has a four-byte native AF_INET followed by IPv4.
    const auto* b = view.bytes;
    if (b[0] != 2 || b[1] || b[2] || b[3] || (b[4] >> 4) != 4)
        return Error{ErrorCode::Unsupported, "Unrecognized loopback frame."};
    const auto ipHeader = static_cast<std::size_t>(b[4] & 15) * 4;
    const auto ipLength = static_cast<std::size_t>(b[6]) * 256 + b[7];
    if (ipHeader < 20 || ipLength != view.size - 4 || ipLength < ipHeader + 20 ||
        b[13] != 6 || (b[10] & 0x3f) || b[11])
        return Error{ErrorCode::OutcomeUncertain, "Truncated or fragmented IP datagram."};
    const auto tcpHeader = static_cast<std::size_t>(b[4 + ipHeader + 12] >> 4) * 4;
    if (tcpHeader < 20 || tcpHeader > ipLength - ipHeader)
        return Error{ErrorCode::OutcomeUncertain, "Incomplete TCP header."};
    // MSVC high_resolution_clock and steady_clock share an epoch. Use PCPP's
    // own last-packet metadata for expiry, independent of wall clock changes.
    const auto ticks = SteadyTime::clock::now().time_since_epoch();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(ticks);
    const timespec stamp{seconds.count(),
        static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(ticks - seconds).count())};
    pcpp::RawPacket raw(view.bytes, static_cast<int>(view.size), stamp, false, pcpp::LINKTYPE_NULL);
    pcpp::Packet packet(&raw, pcpp::TCP);
    const auto* ip = packet.getLayerOfType<pcpp::IPv4Layer>();
    const auto* tcp = packet.getLayerOfType<pcpp::TcpLayer>();
    if (!ip || !tcp || ip->isFragment() || ip->getSrcIPv4Address().toString() != "127.0.0.1" ||
        ip->getDstIPv4Address().toString() != "127.0.0.1")
        return Error{ErrorCode::OutcomeUncertain, "Incomplete or unsupported IPv4/TCP observation."};
    const auto src = tcp->getSrcPort(), dst = tcp->getDstPort();
    if (!src || !dst || (src == configuration_.loopbackPort) == (dst == configuration_.loopbackPort))
        return Error{ErrorCode::OutcomeUncertain, "Ambiguous service endpoint."};
    const bool fromClient = dst == configuration_.loopbackPort;
    const FlowKey key{"127.0.0.1", fromClient ? src : dst, "127.0.0.1", configuration_.loopbackPort};
    if (view.size > configuration_.maxBufferedBytes - acceptedBytes_)
        return Error{ErrorCode::LimitExceeded, "Capture epoch byte budget exhausted."};
    acceptedBytes_ += view.size;
    const auto* flags = tcp->getTcpHeader();
    const bool active = std::find(activeFlows_.begin(), activeFlows_.end(), key) != activeFlows_.end();
    const auto& table = reassembly_->getConnectionInformation();
    const auto found = table.find(pcpp::hash5Tuple(&packet));
    if (found != table.end() && (found->second.srcPort != key.clientPort || found->second.dstPort != key.serverPort))
        return Error{ErrorCode::OutcomeUncertain, "Ambiguous TCP flow."};
    const bool open = found != table.end() && reassembly_->isConnectionOpen(found->second) > 0;
    // A client SYN reserves a library slot. Only the matching SYN/ACK admits
    // a parser. This prevents an unseen server prefix becoming a new response.
    if (flags->synFlag && (flags->finFlag || flags->rstFlag || tcp->getLayerPayloadSize() ||
                           active || (fromClient && open)))
        return Error{ErrorCode::OutcomeUncertain, "Ambiguous TCP synchronization."};
    if (fromClient && flags->synFlag && !flags->ackFlag) {
        if (found != table.end())
            return Error{ErrorCode::OutcomeUncertain, "TCP tuple was recently closed."};
        const auto slots = std::count_if(table.begin(), table.end(), [&](const auto& entry) {
            return reassembly_->isConnectionOpen(entry.second) > 0;
        });
        if (static_cast<std::size_t>(slots) >= configuration_.maxFlows)
            return Error{ErrorCode::LimitExceeded, "Active flow budget exhausted."};
    } else if (!active && !(open && !fromClient && flags->synFlag && flags->ackFlag)) {
        if (tcp->getLayerPayloadSize()) {
            deliver({key, fromClient ? Direction::ClientToServer : Direction::ServerToClient,
                     nullptr, 0, true, false, false});
            if (open) reassembly_->closeConnection(found->first);
        }
        return std::monostate{};
    }
    const auto status = reassembly_->reassemblePacket(packet);
    if (status == pcpp::TcpReassembly::Error_PacketDoesNotMatchFlow ||
        status == pcpp::TcpReassembly::NonTcpPacket || status == pcpp::TcpReassembly::NonIpPacket ||
        status == pcpp::TcpReassembly::Ignore_PacketOfClosedFlow)
        return Error{ErrorCode::OutcomeUncertain, "TCP reassembly failed."};
    if (!active && !fromClient) {
        activeFlows_.push_back(key);
        deliver({key, Direction::ClientToServer, nullptr, 0, false, true, false});
    }
    return std::monostate{};
}
void TcpStreamDecoder::expire(SteadyTime now) {
    for (const auto& entry : reassembly_->getConnectionInformation()) {
        const auto& c = entry.second;
        if (reassembly_->isConnectionOpen(c) > 0 &&
            now - std::max(c.startTimePrecise, c.endTimePrecise) >= configuration_.flowIdleTimeout)
            reassembly_->closeConnection(entry.first);
    }
    reassembly_->purgeClosedConnections();
    // Only rotate the conservative byte budget when all buffered state is gone.
    if (acceptedBytes_ && reassembly_->getConnectionInformation().empty()) acceptedBytes_ = 0;
}
}
