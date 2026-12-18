#ifndef ARCHLAB_HPP
#define ARCHLAB_HPP

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <netinet/in.h>

namespace archlab {

// Untagged Ethernet II: MAC header (14) + IPv4 (20) + UDP (8)
// + application datagram (2002) + Ethernet FCS (4) = 2048 bytes.
inline constexpr std::size_t FRAME_BYTES = 2048;
inline constexpr std::size_t UDP_BYTES = 2002;
inline constexpr std::size_t MIN_IP_MTU = 2030;
inline constexpr std::size_t DATA_HEADER_BYTES = 40;
inline constexpr std::size_t ACK_BYTES = 72;
inline constexpr std::uint8_t PROTOCOL_VERSION = 3;
inline constexpr std::uint64_t LIMIT_NS = 100000;
inline constexpr std::uint32_t SENDER_ID = 1;
inline constexpr std::uint32_t LAB_DURATION_S = 300;
// A duration of zero selects a manually ended measurement.
std::uint64_t parse_seconds(std::string_view text);
inline std::string duration_label(std::uint64_t seconds) {
    return seconds ? std::to_string(seconds)+"s" : "manual";
}


class ConfigError : public std::runtime_error {
public: using std::runtime_error::runtime_error;
};

enum class Role { Sender, Receiver };
enum class WaitMode { Poll, Spin };
enum class Transport { Udp, Ethernet, EthernetBypass };
const char* transport_name(Transport);
Transport parse_transport(std::string_view);
enum class ClockMode { AckBound, CommonRealtime };
struct Peer { std::uint32_t id{}; std::string ip; };
struct Config {
    Role role = Role::Receiver;
    std::uint32_t node_id{};
    std::string local_ip, sender_ip, interface = "auto";
    std::string group = "239.255.77.77";
    std::uint16_t data_port = 55001, ack_port = 55002;
    std::vector<Peer> peers;
    std::uint64_t duration_s = LAB_DURATION_S;
    std::uint32_t warmup_rounds = 100;
    std::uint32_t ack_timeout_ms = 1000, idle_timeout_ms = 5000, startup_timeout_ms = 120000;
    Transport transport = Transport::Udp;
    WaitMode wait_mode = WaitMode::Spin;
    ClockMode clock_mode = ClockMode::AckBound;
    // Error bound for externally verified common time, and a conservative local margin.
    std::uint64_t clock_error_ns = 0, local_margin_ns = 1000;
    bool multicast_loop = false;
    // Explicit L2 addresses in order (local, peer 1, optional peer 2).
    // When supplied, IPv4 fields are logical labels, no ARP or IP is used.
    std::vector<std::array<std::uint8_t,6>> link_macs;
    std::string site="unspecified";
    bool summary_only=false;
    bool compact_ack=false; // L2 auto-paired ACK-only runs
    unsigned comparison_step=0; // A B B A, 0 = single run
    bool auto_pair=false; // register only active ArchLab peers on the selected L2 channel
    std::filesystem::path output_dir = "results";
};
Config parse_config(std::string_view bytes);
Config read_config(const std::filesystem::path& path);
std::uint32_t ipv4(std::string_view text); // returns network byte order

// Fixed-width, explicitly encoded wire format. No compiler-dependent structs on the wire.
enum class Kind : std::uint8_t { Warmup = 1, Data = 2, End = 3 };
struct DataHeader {
    Kind kind = Kind::Data;
    std::uint64_t run{}, seq{}, tx_common_ns{};
};
struct Ack {
    Kind kind = Kind::Data;
    std::uint32_t node_id{};
    std::uint64_t run{}, seq{}, done_common_ns{}, processed{}, duplicates{}, errors{};
    std::uint64_t done_raw_ns{}; // receiver-local CLOCK_MONOTONIC_RAW, recorded after computation
    std::uint32_t app_ns{}; // local RX observation to completed computation
};
using DataPacket = std::array<std::uint8_t, UDP_BYTES>;
using DataView = std::span<std::uint8_t,UDP_BYTES>;
using ConstDataView = std::span<const std::uint8_t,UDP_BYTES>;
using CompactAck = std::array<std::uint8_t,34>;
CompactAck make_compact_ack(const Ack&);
std::optional<Ack> parse_compact_ack(std::span<const std::uint8_t>);
using AckPacket = std::array<std::uint8_t, ACK_BYTES>;
DataPacket make_data(const DataHeader& h);
void update_data(DataView packet, const DataHeader& h);
void set_tx_common(DataView packet, std::uint64_t value);
std::optional<DataHeader> parse_data(std::span<const std::uint8_t> payload);
AckPacket make_ack(const Ack& h);
std::optional<Ack> parse_ack(std::span<const std::uint8_t> payload);

std::uint64_t monotonic_ns(); // local CLOCK_MONOTONIC_RAW; never subtract clocks of two hosts
std::uint64_t common_ns();    // CLOCK_REALTIME; valid across hosts ONLY after verified synchronization
std::uint64_t new_run_id();

// A slot is accepted only once, from the configured source address for its node.
struct Slot {
    std::uint32_t id{}, address{};
    bool present{};
    Ack ack{};
    std::uint64_t received_ns{};
};
enum class AckDecision { Accepted, Duplicate, ForeignOrStale };
class Barrier {
public:
    explicit Barrier(const std::vector<Peer>& peers);
    void reset(std::uint64_t run, std::uint64_t seq, Kind kind);
    AckDecision add(const Ack& a, std::uint32_t source_address, std::uint64_t received_ns);
    bool complete() const;
    std::span<const Slot> slots() const { return {slots_.data(), size_}; }
private:
    std::array<Slot,2> slots_{};
    std::size_t size_{};
    std::uint64_t run_{},seq_{};
    Kind kind_{};
};

enum class TimingProof { Confirmed, Violation, Unconfirmed };
struct Timing {
    TimingProof proof = TimingProof::Unconfirmed;
    std::optional<std::uint64_t> one_way_ns;
};
Timing evaluate_timing(std::uint64_t upper_ns, std::uint64_t tx_common_ns,
                       std::uint64_t done_common_ns, const Config& c);

// The socket API is also reusable without the supplied CLI/testing framework.
// The bytes are borrowed until the next receive() on this transport or destruction.
// For Ethernet the bytes point directly into a TPACKET_V2 slot. UDP uses a reusable
// fixed buffer. Never retain a span across receive calls.
struct DatagramView {
    std::span<const std::uint8_t> bytes{};
    std::uint32_t source_address{};
    std::uint64_t received_ns{};
    std::span<const std::uint8_t> view() const { return bytes; }
};
class EthernetTransport;
class SenderTransport {
public:
    explicit SenderTransport(const Config& c);
    ~SenderTransport();
    SenderTransport(const SenderTransport&) = delete;
    SenderTransport& operator=(const SenderTransport&) = delete;
    // stage() makes one initial copy for L2. Keep the returned view for this sender only.
    // On UDP the view aliases the supplied packet, which must remain alive.
    DataView stage(DataPacket& packet);
    void send(ConstDataView packet);
    std::optional<DatagramView> receive(std::uint64_t deadline_ns, WaitMode mode);
private:
    int tx_ = -1, rx_ = -1;
    std::unique_ptr<EthernetTransport> link_;
    std::array<std::uint8_t,ACK_BYTES> buffer_{};
};
class ReceiverTransport {
public:
    explicit ReceiverTransport(const Config& c);
    ~ReceiverTransport();
    ReceiverTransport(const ReceiverTransport&) = delete;
    ReceiverTransport& operator=(const ReceiverTransport&) = delete;
    std::optional<DatagramView> receive(std::uint64_t deadline_ns, WaitMode mode);
    void send_ack(const AckPacket& packet);
    void reply(const Ack& a, bool compact);
private:
    int tx_ = -1, rx_ = -1;
    std::unique_ptr<EthernetTransport> link_;
    std::array<std::uint8_t,UDP_BYTES> buffer_{};
};

bool interrupted();
// Only the open-ended sender can defer its first SIGINT to a cycle boundary.
void enable_manual_stop(bool enabled);
bool finish_requested();
void install_signal_handlers();
struct TrialResult {
    std::uint64_t cycles{}, confirmed{}, peak_ns{}, above100{}, missing{};
    std::string p50, p99, p999;
    double rate{};
};
int run_sender(const Config& c,std::string *output_csv=nullptr, TrialResult* report=nullptr);
int run_receiver(const Config& c);
[[noreturn]] void intentional_crash();
} // namespace archlab
#endif
