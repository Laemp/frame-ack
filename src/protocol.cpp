#include "archlab.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <random>
#include <ctime>
#include <cstring>
#include <csignal>
#include <limits>

namespace archlab {
namespace {
constexpr std::uint32_t MAGIC=0x414c4142; // ALAB
constexpr std::uint8_t VERSION=PROTOCOL_VERSION, DATA_TYPE=0x44, ACK_TYPE=0x41, FILL=0xa5;
void put(std::span<std::uint8_t> b,std::size_t i,std::uint64_t x,std::size_t n) {
    if constexpr(std::endian::native==std::endian::little)x=__builtin_bswap64(x);
    std::memcpy(b.data()+i,reinterpret_cast<const std::uint8_t*>(&x)+8-n,n);
}
std::uint64_t get(std::span<const std::uint8_t> b,std::size_t i,std::size_t n) {
    std::uint64_t x=0;
    std::memcpy(reinterpret_cast<std::uint8_t*>(&x)+8-n,b.data()+i,n);
    if constexpr(std::endian::native==std::endian::little)x=__builtin_bswap64(x);
    return x;
}
bool valid_kind(std::uint8_t k) { return k>=1 && k<=3; }
void header(std::span<std::uint8_t> b,std::uint8_t type,Kind kind,std::uint64_t run,std::uint64_t seq) {
    put(b,0,MAGIC,4); b[4]=VERSION; b[5]=type; b[6]=static_cast<std::uint8_t>(kind); b[7]=0;
    put(b,8,run,8); put(b,16,seq,8);
}
bool valid_header(std::span<const std::uint8_t> b,std::uint8_t type) {
    return get(b,0,4)==MAGIC && b[4]==VERSION && b[5]==type && valid_kind(b[6]) && b[7]==0 && get(b,8,8)!=0 && get(b,16,8)!=0;
}
std::uint64_t get_clock(clockid_t id) {
    timespec t{}; if(clock_gettime(id,&t)!=0 || t.tv_sec<0) throw std::runtime_error("clock_gettime failed");
    return static_cast<std::uint64_t>(t.tv_sec)*1000000000ULL+static_cast<std::uint64_t>(t.tv_nsec);
}
volatile std::sig_atomic_t stop_signal=0;
volatile std::sig_atomic_t defer_int=0, finish_signal=0;
void on_signal(int sig) {
    if(sig==SIGINT && defer_int && !finish_signal)finish_signal=1;
    else stop_signal=1;
}
}
void update_data(DataView b, const DataHeader& h) {
    header(b,DATA_TYPE,h.kind,h.run,h.seq);
    put(b,24,h.tx_common_ns,8); put(b,32,SENDER_ID,4); put(b,36,UDP_BYTES,4);
}
DataPacket make_data(const DataHeader& h) {
    DataPacket b;
    update_data(b,h);
    std::fill(b.begin()+DATA_HEADER_BYTES,b.end(),FILL);
    return b;
}
void set_tx_common(DataView p,std::uint64_t x) { put(p,24,x,8); }
std::optional<DataHeader> parse_data(std::span<const std::uint8_t> b) {
    if(b.size()!=UDP_BYTES || !valid_header(b,DATA_TYPE) || get(b,32,4)!=SENDER_ID || get(b,36,4)!=UDP_BYTES) return {};
    // Keep the complete integrity check. libc can vectorize the comparison.
    static constexpr auto expected=[]{
        std::array<std::uint8_t,UDP_BYTES-DATA_HEADER_BYTES> bytes{};
        bytes.fill(FILL);
        return bytes;
    }();
    if(std::memcmp(b.data()+DATA_HEADER_BYTES,expected.data(),expected.size())!=0) return {};
    return DataHeader{static_cast<Kind>(b[6]),get(b,8,8),get(b,16,8),get(b,24,8)};
}
AckPacket make_ack(const Ack& a) {
    AckPacket b{}; header(b,ACK_TYPE,a.kind,a.run,a.seq);
    put(b,24,a.node_id,4); put(b,28,a.app_ns,4); put(b,32,a.done_common_ns,8);
    put(b,40,a.processed,8); put(b,48,a.duplicates,8); put(b,56,a.errors,8);
    put(b,64,a.done_raw_ns,8);
    return b;
}
std::optional<Ack> parse_ack(std::span<const std::uint8_t> b) {
    if(b.size()!=ACK_BYTES || !valid_header(b,ACK_TYPE) || get(b,24,4)<2 || get(b,24,4)>65535) return {};
    return Ack{static_cast<Kind>(b[6]),static_cast<std::uint32_t>(get(b,24,4)),get(b,8,8),get(b,16,8),get(b,32,8),get(b,40,8),get(b,48,8),get(b,56,8),get(b,64,8),static_cast<std::uint32_t>(get(b,28,4))};
}
// A separate 26-byte Ethernet + channel prefix carries the version, group and ports.
// Reject unrepresentable counters. Never truncate or discard a protocol error.
CompactAck make_compact_ack(const Ack& a) {
    if(a.node_id<2 || a.node_id>3 || a.done_common_ns || !a.run || !a.seq ||
       a.errors>UINT16_MAX || a.duplicates>UINT16_MAX ||
       !valid_kind(static_cast<std::uint8_t>(a.kind)))
        throw std::runtime_error("compact ACK value out of range");
    CompactAck b{};
    b[0]=static_cast<std::uint8_t>(a.kind); b[1]=static_cast<std::uint8_t>(a.node_id);
    put(b,2,a.run,8);
    if(a.seq>UINT32_MAX || a.processed>UINT32_MAX){
        // The high-bit format stores both high words once. In a clean
        // exchange seq == processed (+1 for END). Fail closed on mismatch.
        if(a.seq<=UINT32_MAX || a.processed!=a.seq-std::uint64_t(a.kind==Kind::End))
            throw std::runtime_error("wide compact ACK counter mismatch");
        b[0]|=0x80;
        put(b,10,a.seq,8);
    }else{put(b,10,a.seq,4);put(b,14,a.processed,4);}
    put(b,18,a.duplicates,2);put(b,20,a.errors,2);
    put(b,22,a.done_raw_ns,8);put(b,30,a.app_ns,4);
    return b;
}
std::optional<Ack> parse_compact_ack(std::span<const std::uint8_t> b) {
    if(b.size()!=CompactAck{}.size() || !valid_kind(b[0]&0x7f) || b[1]<2 || b[1]>3 ||
       !get(b,2,8) || !get(b,10,4))return {};
    const bool wide=b[0]&0x80;
    const auto kind=static_cast<Kind>(b[0]&0x7f);
    const auto seq=get(b,10,wide?8:4);
    const auto count=wide ? seq-std::uint64_t(kind==Kind::End) : get(b,14,4);
    return Ack{kind,b[1],get(b,2,8),seq,0,count,
        get(b,18,2),get(b,20,2),get(b,22,8),static_cast<std::uint32_t>(get(b,30,4))};
}
std::uint64_t monotonic_ns() { return get_clock(CLOCK_MONOTONIC_RAW); }
std::uint64_t common_ns() { return get_clock(CLOCK_REALTIME); }
std::uint64_t new_run_id() {
    std::random_device r; auto id=(std::uint64_t(r())<<32)^std::uint64_t(r())^common_ns(); return id?id:1;
}
void install_signal_handlers() { std::signal(SIGINT,on_signal); std::signal(SIGTERM,on_signal); }
bool interrupted() { return stop_signal!=0; }
void enable_manual_stop(bool enabled) { defer_int=enabled; }
bool finish_requested() { return finish_signal!=0; }
Barrier::Barrier(const std::vector<Peer>& p) {
    if(p.empty()||p.size()>slots_.size()) throw std::invalid_argument("barrier needs one or two peers");
    size_=p.size();
    for(std::size_t i=0;i<size_;++i) {
        slots_[i].id=p[i].id;slots_[i].address=ipv4(p[i].ip);
        for(std::size_t j=0;j<i;++j) if(slots_[j].id==slots_[i].id||slots_[j].address==slots_[i].address)
            throw std::invalid_argument("duplicate barrier peer");
    }
}
void Barrier::reset(std::uint64_t run,std::uint64_t seq,Kind kind) {
    run_=run;seq_=seq;kind_=kind;
    for(std::size_t i=0;i<size_;++i){slots_[i].present=false;slots_[i].ack={};slots_[i].received_ns=0;}
}
AckDecision Barrier::add(const Ack& a,std::uint32_t addr,std::uint64_t received) {
    if(a.run!=run_||a.seq!=seq_||a.kind!=kind_) return AckDecision::ForeignOrStale;
    for(std::size_t i=0;i<size_;++i){auto& s=slots_[i];if(s.id!=a.node_id||s.address!=addr)continue;
        if(s.present)return AckDecision::Duplicate;
        s.present=true;s.ack=a;s.received_ns=received;return AckDecision::Accepted;
    }
    return AckDecision::ForeignOrStale;
}
bool Barrier::complete()const { for(std::size_t i=0;i<size_;++i)if(!slots_[i].present)return false;return true; }
Timing evaluate_timing(std::uint64_t upper,std::uint64_t tx,std::uint64_t done,const Config& c) {
    Timing result;
    const bool bound_ok=upper<=LIMIT_NS && c.local_margin_ns<=LIMIT_NS-upper;
    if(c.clock_mode==ClockMode::CommonRealtime && tx>0 && done>=tx){
        const auto l=done-tx;result.one_way_ns=l;
        // A measured one-way interval larger than its causal ACK bound beyond the error budgets
        // indicates incompatible clocks; do not use that direct value as evidence.
        if(l>upper && l-upper>c.clock_error_ns+c.local_margin_ns)result.one_way_ns.reset();
        else if(l>LIMIT_NS && l-LIMIT_NS>c.clock_error_ns){result.proof=bound_ok?TimingProof::Unconfirmed:TimingProof::Violation;return result;}
        else if(l<=LIMIT_NS && c.clock_error_ns<=LIMIT_NS-l){result.proof=TimingProof::Confirmed;return result;}
    }
    result.proof=bound_ok?TimingProof::Confirmed:TimingProof::Unconfirmed;return result;
}
} // namespace archlab
