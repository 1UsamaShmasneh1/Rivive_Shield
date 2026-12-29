#include "p3_draft.hpp"
#include <winsock2.h>
#include <windows.h>
#include <pcap.h>
#include <memory>

namespace rivive::p3_draft {
PcapLoopbackCapture::PcapLoopbackCapture() : handle_(nullptr), statistics_{} {}
PcapLoopbackCapture::~PcapLoopbackCapture() { close(); }

Status PcapLoopbackCapture::open(const CaptureConfiguration& cfg) {
    close();
    if (cfg.interfaceName != R"(\Device\NPF_Loopback)" || cfg.loopbackPort == 0 ||
        cfg.maxPacketBytes < 44 || cfg.maxPacketBytes > 65539 ||
        !cfg.maxFlows || !cfg.maxPairsPerFlow || !cfg.maxBufferedBytes ||
        cfg.operationObservationLimit.count() <= 0 || cfg.flowIdleTimeout.count() <= 0)
        return Error{ErrorCode::InvalidArgument, "Invalid bounded loopback capture configuration."};

    // Do not let an elevation prompt block the capture worker during shutdown.
    DWORD adminOnly = 0, bytes = sizeof(adminOnly);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Services\npcap\Parameters)",
                     L"AdminOnly", RRF_RT_REG_DWORD, nullptr, &adminOnly, &bytes) == ERROR_SUCCESS && adminOnly) {
        BYTE sid[SECURITY_MAX_SID_SIZE]{};
        DWORD size = sizeof(sid);
        BOOL allowed = FALSE;
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) ||
            !CheckTokenMembership(nullptr, sid, &allowed) || !allowed)
            return Error{ErrorCode::NotOwner, "Npcap requires an elevated local session. Monitoring is off."};
    }

    // Resolve the installed Npcap runtime before the delay-loaded import is used.
    wchar_t dir[MAX_PATH]{};
    const auto n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return Error{ErrorCode::Unsupported, "Windows system directory unavailable."};
    static const auto runtime = LoadLibraryExW((std::wstring(dir) + L"\\Npcap\\wpcap.dll").c_str(),
        nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime) return Error{ErrorCode::Unsupported, "Installed Npcap runtime unavailable."};

    char err[PCAP_ERRBUF_SIZE]{};
    std::unique_ptr<pcap_t, decltype(&pcap_close)> candidate(
        pcap_open_live(cfg.interfaceName.c_str(), static_cast<int>(cfg.maxPacketBytes), 0, 1, err), pcap_close);
    if (!candidate) return Error{ErrorCode::NotOwner, "Npcap loopback device could not be opened."};
    if (pcap_datalink(candidate.get()) != DLT_NULL)
        return Error{ErrorCode::Unsupported, "Unsupported loopback link type."};

    const std::string filter = "ip and tcp and src host 127.0.0.1 and dst host 127.0.0.1 and port " +
                               std::to_string(cfg.loopbackPort);
    bpf_program program{};
    if (pcap_compile(candidate.get(), &program, filter.c_str(), 1, 0xffffffffU) != 0)
        return Error{ErrorCode::Unsupported, "Cannot compile fixed loopback filter."};
    const auto installed = pcap_setfilter(candidate.get(), &program);
    pcap_freecode(&program);
    if (installed || pcap_setnonblock(candidate.get(), 1, err) != 0 ||
        pcap_setmintocopy(candidate.get(), 0) != 0)
        return Error{ErrorCode::Unsupported, "Cannot configure filtered nonblocking capture."};
    configuration_ = cfg;
    handle_ = candidate.release();
    statistics_ = {};
    return std::monostate{};
}

Result<CaptureStatistics> PcapLoopbackCapture::statistics() const {
    if (!handle_) return Error{ErrorCode::InvalidArgument, "Capture is closed."};
    auto result = statistics_;
    pcap_stat value{};
    result.statisticsAvailable = pcap_stats(handle_, &value) == 0;
    result.packetsDropped = std::uint64_t(value.ps_drop) + value.ps_ifdrop;
    result.uncertain = result.uncertain || !result.statisticsAvailable || result.packetsDropped != 0;
    return result;
}

Result<std::size_t> PcapLoopbackCapture::readBatch(std::size_t limit, const PacketSink& sink, Deadline deadline) {
    if (!handle_ || !sink || !limit) return Error{ErrorCode::InvalidArgument, "Capture, budget or sink unavailable."};
    for (std::size_t i = 0; i < limit; ++i) {
        if (std::chrono::steady_clock::now() >= deadline) return i;
        pcap_pkthdr* header = nullptr;
        const u_char* bytes = nullptr;
        const auto next = pcap_next_ex(handle_, &header, &bytes);
        if (next == 0) {
            if (i == 0 && deadline - SteadyTime::clock::now() > std::chrono::milliseconds(1)) Sleep(1);
            return i;
        }
        if (next != 1 || !header || header->caplen != header->len ||
            header->caplen > configuration_->maxPacketBytes) {
            statistics_.uncertain = true;
            return Error{ErrorCode::OutcomeUncertain, "Lost or truncated packet."};
        }
        const auto quality = statistics();
        if (std::get<CaptureStatistics>(quality).uncertain)
            return Error{ErrorCode::OutcomeUncertain, "Capture statistics inconclusive."};
        ++statistics_.packetsRead;
        const auto wall = std::chrono::seconds(header->ts.tv_sec) + std::chrono::microseconds(header->ts.tv_usec);
        sink({bytes, header->caplen, DLT_NULL, UtcTime(std::chrono::duration_cast<std::chrono::milliseconds>(wall))});
    }
    return limit;
}
void PcapLoopbackCapture::close() {
    if (handle_) pcap_close(handle_);
    handle_ = nullptr;
    configuration_.reset();
}
}
