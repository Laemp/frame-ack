#include "ethernet.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>

namespace archlab {
namespace {
[[noreturn]] void fail(const char* where) {
    throw std::system_error(errno,std::generic_category(),where);
}
template<class T> void option(int fd, int key, const T& x, const char* what) {
    if (setsockopt(fd,SOL_PACKET,key,&x,sizeof(x))<0) fail(what);
}
bool unicast(const ether::Mac& m) {
    return !(m.front()&1) && m!=ether::Mac{};
}
ether::Mac get_mac(const sockaddr& a) {
    if(a.sa_family!=ARPHRD_ETHER) throw std::runtime_error("L2 requires an Ethernet device");
    ether::Mac m;
    std::memcpy(m.data(),a.sa_data,m.size());
    if(!unicast(m)) throw std::runtime_error("invalid unicast MAC address");
    return m;
}
// Resolve only the configured lab peers. No ARP requests in the measured loop.
ether::Codec resolve_peers(const Config& c,const std::string& name) {
    if(name.empty()||name.size()>=IFNAMSIZ) throw std::runtime_error("invalid interface");
    struct Control {
        int fd=::socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
        ~Control(){if(fd>=0)::close(fd);}
    } ctl;
    if(ctl.fd<0)fail("neighbor control socket");
    ifreq r{};
    std::memcpy(r.ifr_name,name.c_str(),name.size()+1);
    if(::ioctl(ctl.fd,SIOCGIFHWADDR,&r)<0)fail("SIOCGIFHWADDR");
    const auto local=get_mac(r.ifr_hwaddr);
    std::vector<ether::Neighbor> peers;
    if(!c.link_macs.empty()) {
        if(c.link_macs.front()!=local ||
           c.link_macs.size()!=(c.role==Role::Sender?1+c.peers.size():2))
            throw std::runtime_error("local MAC or peer count mismatch");
        if(::ioctl(ctl.fd,SIOCGIFFLAGS,&r)<0)fail("SIOCGIFFLAGS");
        const auto need=IFF_UP|IFF_MULTICAST;
        if((r.ifr_flags&need)!=need)throw std::runtime_error("L2 device not UP or not multicast");
        if(c.role==Role::Sender) {
            for(std::size_t i=0;i<c.peers.size();++i)
                peers.push_back({c.link_macs[i+1],ipv4(c.peers[i].ip)});
        } else peers.push_back({c.link_macs[1],ipv4(c.sender_ip)});
        return {c,local,peers};
    }
    auto add=[&](const std::string& ip) {
        arpreq a{};
        sockaddr_in dst{};
        dst.sin_family=AF_INET;
        dst.sin_addr.s_addr=ipv4(ip);
        static_assert(sizeof(dst)==sizeof(a.arp_pa));
        std::memcpy(&a.arp_pa,&dst,sizeof(dst));
        std::memcpy(a.arp_dev,name.c_str(),name.size()+1);
        if(::ioctl(ctl.fd,SIOCGARP,&a)<0 || !(a.arp_flags&ATF_COM))
            throw std::runtime_error("no complete neighbor entry on "+name+" for "+ip+
                ". Run ping -I "+name+" -c 1 "+ip+" and retry on both PCs");
        peers.push_back({get_mac(a.arp_ha),dst.sin_addr.s_addr});
    };
    if(c.role==Role::Sender)for(const auto& p:c.peers)add(p.ip);
    else add(c.sender_ip);
    return {c,local,peers};
}

ether::Prefix prefix(ether::Mac dst,ether::Mac src,const Config& c, bool compact) {
    ether::Prefix h{};
    std::memcpy(h.data(),dst.data(),6);
    std::memcpy(h.data()+6,src.data(),6);
    const auto type=htons(ether::TYPE);
    std::memcpy(h.data()+12,&type,2);
    if(compact){
        std::memcpy(h.data()+14,"ACK",3);
        h[17]=PROTOCOL_VERSION;
        const auto group=ipv4(c.group);
        std::memcpy(h.data()+18,&group,4);
        const auto data=htons(c.data_port),ack=htons(c.ack_port);
        std::memcpy(h.data()+22,&data,2);
        std::memcpy(h.data()+24,&ack,2);
        return h;
    }
    std::memcpy(h.data()+14,"ALAB-L2",7);
    h[21]=PROTOCOL_VERSION;
    const auto group=ipv4(c.group);
    std::memcpy(h.data()+22,&group,4);
    const auto data=htons(c.data_port), ack=htons(c.ack_port);
    std::memcpy(h.data()+26,&data,2);
    std::memcpy(h.data()+28,&ack,2);
    // 12 reserved zero bytes are also checked on reception.
    return h;
}
}
namespace ether {
Codec::Codec(const Config& c,Mac local,std::span<const Neighbor> peers) {
    const bool sender=c.role==Role::Sender;
    if(!unicast(local)||peers.empty()||peers.size()>2 ||
       peers.size()!=(sender?c.peers.size():1)) throw std::invalid_argument("L2 peer count or MAC");
    const auto id=ntohl(ipv4(c.group));
    group_={0x03,0x41,0x4c,std::uint8_t(id>>16),std::uint8_t(id>>8),std::uint8_t(id)};
    n_=peers.size();
    for(std::size_t i=0;i<n_;++i) {
        const auto& p=peers[i];
        if(!unicast(p.mac)||p.mac==local||(i&&peers.front().mac==p.mac) ||
            p.ip!=ipv4(sender?c.peers[i].ip:c.sender_ip))
            throw std::invalid_argument("L2 requires unique peer MACs on one Ethernet segment");
        addresses_[i]=p.ip;
        expected_[i]=prefix(sender?local:group_,p.mac,c,sender && c.compact_ack);
    }
    const auto tx=prefix(sender?group_:peers.front().mac,local,c,!sender && c.compact_ack);
    std::copy(tx.begin(),tx.end(),tx_.begin());
    const auto ack=c.compact_ack?CompactAck{}.size():ACK_BYTES;
    if(c.compact_ack)(sender?rx_prefix_:tx_prefix_)=SHORT_PREFIX;
    tx_size_=sender?UDP_BYTES:ack;
    rx_size_=sender?ack:UDP_BYTES;
}
DataView Codec::stage(const DataPacket& p) {
    if(tx_size_!=UDP_BYTES)throw std::logic_error("only PC1 can stage a DATA frame");
    encode(p);
    return DataView(tx_.data()+PREFIX,UDP_BYTES);
}
std::span<const std::uint8_t> Codec::encode(std::span<const std::uint8_t> body) {
    if(body.size()!=tx_size_)throw std::invalid_argument("L2 data/ACK size");
    // The staged benchmark already updates the header in this buffer.
    if(body.data()!=tx_.data()+tx_prefix_)std::memmove(tx_.data()+tx_prefix_,body.data(),body.size());
    return {tx_.data(),tx_prefix_+body.size()};
}
std::optional<DatagramView> Codec::decode(std::span<const std::uint8_t> frame,std::uint64_t stamp) const {
    if(frame.size()<rx_prefix_)return {};
    for(std::size_t i=0;i<n_;++i) {
        if(std::memcmp(expected_[i].data(),frame.data(),rx_prefix_)!=0)continue;
        const auto body=frame.size()==rx_prefix_+rx_size_?frame.subspan(rx_prefix_):frame.first(0);
        return DatagramView{body,addresses_[i],stamp};
    }
    return {};
}

void Ring::release() {
    __atomic_store_n(&current()->tp_status,TP_STATUS_KERNEL,__ATOMIC_RELEASE);
    index_=(index_+1)%SLOTS;
    held_=false;
}
std::optional<DatagramView> Ring::read(const Codec& codec,int fd,std::uint64_t deadline,WaitMode mode) {
    if(held_)release();
    unsigned spins=0;
    while(!interrupted()) {
        auto* h=current();
        const auto status=__atomic_load_n(&h->tp_status,__ATOMIC_ACQUIRE);
        if(status & TP_STATUS_USER) {
            const auto stamp=monotonic_ns();
            held_=true;
            if(stamp>deadline){release();return {};}
            if(status & (TP_STATUS_LOSING|TP_STATUS_COPY|TP_STATUS_VLAN_VALID))
                throw std::runtime_error("L2 ring reports dropped, copied or tagged traffic");
            if(h->tp_len!=h->tp_snaplen || h->tp_mac<TPACKET2_HDRLEN ||
               h->tp_mac>SLOT || h->tp_snaplen>SLOT-h->tp_mac)
                throw std::runtime_error("truncated or inconsistent L2 ring frame");
            const auto* p=reinterpret_cast<const std::uint8_t*>(h)+h->tp_mac;
            if(auto view=codec.decode({p,h->tp_snaplen},stamp))return view;
            release(); // different channel or unrelated peer
            continue;
        }
        if(mode==WaitMode::Spin) {
            if((++spins&63)==0 && monotonic_ns()>=deadline)return {};
#if defined(__i386__) || defined(__x86_64__)
            __builtin_ia32_pause();
#endif
            continue;
        }
        const auto now=monotonic_ns();
        if(now>=deadline)return {};
        const int ms=static_cast<int>(std::min<std::uint64_t>(1000,(deadline-now+999999)/1000000));
        pollfd item{fd,POLLIN,0};
        const int rc=::poll(&item,1,ms);
        if(rc<0 && errno!=EINTR)fail("poll L2");
        if(rc>0 && item.revents&(POLLERR|POLLNVAL|POLLHUP))throw std::runtime_error("L2 poll error");
    }
    return {};
}
} // ether

EthernetTransport::EthernetTransport(const Config& c,const std::string& name,int index) {
    using namespace ether;
    if(c.multicast_loop||index<=0)throw std::runtime_error("L2 requires a physical lab or veth interface");
    codec_=resolve_peers(c,name);
    // Protocol 0 is silent until bind. Never use ETH_P_ALL or promiscuous mode.
    fd_=::socket(AF_PACKET,SOCK_RAW|SOCK_CLOEXEC,0);
    if(fd_<0)fail("AF_PACKET (L2 needs CAP_NET_RAW for this process)");
    try {
        const int version=TPACKET_V2;
        option(fd_,PACKET_VERSION,version,"TPACKET_V2");
        ignore_own_frames(fd_);
        if(c.transport==Transport::EthernetBypass)
            option(fd_,PACKET_QDISC_BYPASS,1,"PACKET_QDISC_BYPASS");
        const tpacket_req req{BLOCK,BLOCKS,SLOT,SLOTS};
        option(fd_,PACKET_RX_RING,req,"PACKET_RX_RING");
        void* base=::mmap(nullptr,BLOCK*BLOCKS,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_POPULATE,fd_,0);
        if(base==MAP_FAILED)fail("mmap RX ring");
        mapping_=base;
        ring_.emplace(base);
        sockaddr_ll addr{};
        addr.sll_family=AF_PACKET;
        addr.sll_ifindex=index;
        addr.sll_protocol=htons(TYPE);
        if(::bind(fd_,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0)fail("bind L2");
        if(c.role==Role::Receiver) {
            packet_mreq m{};
            m.mr_ifindex=index;
            m.mr_type=PACKET_MR_MULTICAST;
            const auto group=codec_->group();
            m.mr_alen=group.size();
            std::copy(group.begin(),group.end(),m.mr_address);
            option(fd_,PACKET_ADD_MEMBERSHIP,m,"L2 multicast membership");
        }
    } catch(...) {close_link();throw;}
}
void EthernetTransport::close_link() noexcept {
    if(mapping_)::munmap(mapping_,ether::BLOCK*ether::BLOCKS);
    if(fd_>=0)::close(fd_);
}
EthernetTransport::~EthernetTransport(){close_link();}
void EthernetTransport::send(std::span<const std::uint8_t> p) {
    const auto bytes=codec_->encode(p);
    ssize_t n;
    do {n=::send(fd_,bytes.data(),bytes.size(),MSG_DONTWAIT);}
    while(n<0 && errno==EINTR && !interrupted());
    if(n<0)fail("L2 send (check MTU/queue)");
    if(std::size_t(n)!=bytes.size())throw std::runtime_error("short L2 send");
}
std::optional<DatagramView> EthernetTransport::receive(std::uint64_t deadline,WaitMode mode) {
    return ring_->read(*codec_,fd_,deadline,mode);
}
} // archlab
