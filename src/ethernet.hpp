#pragma once
#include "archlab.hpp"
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <cerrno>
#include <system_error>
#include <sys/socket.h>

namespace archlab::ether {
// Older kernels may lack this optimization. Exact EtherType, source,
// destination, role and payload validation are still mandatory in both paths.
inline void ignore_own_frames(int fd) {
#ifdef PACKET_IGNORE_OUTGOING
    const int one=1;
    if(setsockopt(fd,SOL_PACKET,PACKET_IGNORE_OUTGOING,&one,sizeof(one))<0
       && errno!=ENOPROTOOPT && errno!=EINVAL)
        throw std::system_error(errno,std::generic_category(),"PACKET_IGNORE_OUTGOING");
#else
    (void)fd;
#endif
}
using Mac = std::array<std::uint8_t,6>;
struct Neighbor { Mac mac; std::uint32_t ip; };
inline constexpr std::uint16_t TYPE = ETH_P_802_EX1; // IEEE local experimental
inline constexpr std::size_t PREFIX = ETH_HLEN+28;
inline constexpr std::size_t SHORT_PREFIX=ETH_HLEN+12;
static_assert(SHORT_PREFIX+CompactAck{}.size()==ETH_ZLEN);
static_assert(ETH_ZLEN+ETH_FCS_LEN==64);
inline constexpr std::size_t SLOT = 4096;
inline constexpr unsigned BLOCK = 65536, BLOCKS = 4, SLOTS = BLOCK*BLOCKS/SLOT;
static_assert(PREFIX+UDP_BYTES+ETH_FCS_LEN==FRAME_BYTES);
static_assert(PREFIX+ACK_BYTES+ETH_FCS_LEN==118);
using Prefix = std::array<std::uint8_t,PREFIX>;

// DATA uses a 28-byte channel tag in place of IPv4+UDP. The optional
// 64-byte ACK has a separate 12-byte tag. Both are local Ethernet frames.
class Codec {
public:
    Codec(const Config&, Mac local, std::span<const Neighbor>);
    Mac group() const { return group_; }
    DataView stage(const DataPacket&);
    std::span<const std::uint8_t> encode(std::span<const std::uint8_t>);
    std::optional<DatagramView> decode(std::span<const std::uint8_t>,std::uint64_t stamp) const;
private:
    Mac group_{};
    std::array<Prefix,2> expected_{};
    std::array<std::uint32_t,2> addresses_{};
    std::size_t n_{}, tx_size_{}, rx_size_{}, tx_prefix_=PREFIX, rx_prefix_=PREFIX;
    alignas(64) std::array<std::uint8_t,FRAME_BYTES-ETH_FCS_LEN> tx_{};
};

// Single consumer. A successful read holds a slot until the next read.
class Ring {
public:
    explicit Ring(void* base):base_(static_cast<std::uint8_t*>(base)) {}
    std::optional<DatagramView> read(const Codec&, int fd, std::uint64_t deadline, WaitMode);
private:
    tpacket2_hdr* current() {
        return reinterpret_cast<tpacket2_hdr*>(base_+index_*SLOT);
    }
    void release();
    std::uint8_t* base_;
    unsigned index_{};
    bool held_{};
};
} // archlab::ether

namespace archlab {
class EthernetTransport {
public:
    EthernetTransport(const Config&,const std::string& name,int index);
    EthernetTransport(const EthernetTransport&) = delete;
    EthernetTransport& operator=(const EthernetTransport&) = delete;
    ~EthernetTransport();
    DataView stage(const DataPacket& p) {return codec_->stage(p);}
    void send(std::span<const std::uint8_t>);
    std::optional<DatagramView> receive(std::uint64_t deadline,WaitMode mode);
private:
    int fd_=-1;
    void* mapping_=nullptr;
    std::optional<ether::Codec> codec_;
    std::optional<ether::Ring> ring_;
    void close_link() noexcept;
};
} // archlab
