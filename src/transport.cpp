#include "archlab.hpp"
#include "ethernet.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <memory>
#include <system_error>

namespace archlab {
namespace {
[[noreturn]] void sysfail(const char* operation) { throw std::system_error(errno,std::generic_category(),operation); }
void close_fd(int& fd) { if(fd>=0){::close(fd);fd=-1;} }
int udp() { int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);if(fd<0) sysfail("socket");return fd; }
struct Iface { std::string name; int index{}; std::uint32_t addr{}; };
Iface resolve_iface(const Config& c) {
    const auto address=ipv4(c.local_ip);
    std::string name;
    // 127/8 is usable on Linux even when only 127.0.0.1 appears in getifaddrs.
    if(!c.link_macs.empty()){
        if(c.transport==Transport::Udp || c.multicast_loop || c.interface=="auto" || c.interface.size()>=IFNAMSIZ)
            throw std::runtime_error("link_macs requires a named L2 device");
        name=c.interface;
    }
    else if(c.multicast_loop && (ntohl(address)>>24)==127){name="lo";if(c.interface!="auto" && c.interface!=name)throw std::runtime_error("loopback requires interface=lo or auto");}
    else {
        ifaddrs* raw=nullptr;if(getifaddrs(&raw)!=0)sysfail("getifaddrs");
        std::unique_ptr<ifaddrs,decltype(&freeifaddrs)> list(raw,freeifaddrs);
        for(auto* p=raw;p;p=p->ifa_next){
            if(!p->ifa_addr||p->ifa_addr->sa_family!=AF_INET)continue;
            const auto* a=reinterpret_cast<const sockaddr_in*>(p->ifa_addr);
            if(a->sin_addr.s_addr!=address || (c.interface!="auto" && c.interface!=p->ifa_name))continue;
            if(!(p->ifa_flags&IFF_UP))throw std::runtime_error("configured interface is down");
            if(!(p->ifa_flags&IFF_MULTICAST))throw std::runtime_error("configured interface has no multicast flag");
            if(!name.empty()&&name!=p->ifa_name)throw std::runtime_error("ambiguous local IP; set interface explicitly");
            name=p->ifa_name;
        }
    }
    if(name.empty())throw std::runtime_error("local_ip is not configured on the selected interface: "+c.local_ip);
    const auto index=if_nametoindex(name.c_str());if(index==0)sysfail("if_nametoindex");
    int fd=udp();ifreq req{};std::strncpy(req.ifr_name,name.c_str(),IFNAMSIZ-1);
    const int ret=ioctl(fd,SIOCGIFMTU,&req), saved=errno;::close(fd);if(ret!=0){errno=saved;sysfail("SIOCGIFMTU");}
    if(req.ifr_mtu<static_cast<int>(MIN_IP_MTU))throw std::runtime_error("MTU of "+name+" is "+std::to_string(req.ifr_mtu)+"; require at least 2030");
    return {name,static_cast<int>(index),address};
}
sockaddr_in addr(std::uint32_t address,std::uint16_t port) {sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=address;a.sin_port=htons(port);return a;}
void bind4(int fd,std::uint32_t ip,std::uint16_t p){auto a=addr(ip,p);if(bind(fd,reinterpret_cast<const sockaddr*>(&a),sizeof(a))!=0)sysfail("bind UDP");}
template<typename T> void opt(int fd,int level,int option,const T& value,const char* label){if(setsockopt(fd,level,option,&value,sizeof(value))!=0)sysfail(label);}
void connect_tx(int fd,const sockaddr_in& dst) {
    if(::connect(fd,reinterpret_cast<const sockaddr*>(&dst),sizeof(dst))!=0)sysfail("connect UDP");
}
void send_exact(int fd,std::span<const std::uint8_t> p){
    ssize_t n;do{n=::send(fd,p.data(),p.size(),MSG_DONTWAIT);}while(n<0&&errno==EINTR&&!interrupted());
    if(n<0)sysfail("send (check MTU and route)");
    if(static_cast<std::size_t>(n)!=p.size())throw std::runtime_error("partial UDP datagram");
}
void relax_cpu() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
std::optional<DatagramView> read_until(int fd,std::uint64_t deadline,WaitMode mode,std::span<std::uint8_t> buffer){
    while(!interrupted()){
        // MSG_TRUNC reports real datagram length even if the input exceeds our fixed buffer.
        sockaddr_in src{};socklen_t len=sizeof(src);
        const auto n=recvfrom(fd,buffer.data(),buffer.size(),MSG_DONTWAIT|MSG_TRUNC,reinterpret_cast<sockaddr*>(&src),&len);
        if(n>=0){
            const auto stamp=monotonic_ns();
            if(stamp>deadline)return {};
            const auto length=static_cast<std::size_t>(n);
            return DatagramView{length<=buffer.size()?buffer.first(length):buffer.first(0),src.sin_addr.s_addr,stamp};
        }
        if(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)sysfail("recvfrom");
        const auto now=monotonic_ns();if(now>=deadline)return {};
        if(mode==WaitMode::Spin){relax_cpu();continue;}
        const auto remaining=deadline-now;
        const int ms=static_cast<int>(std::min<std::uint64_t>((remaining+999999)/1000000,1000));
        pollfd p{fd,POLLIN,0};const int rc=poll(&p,1,ms);
        if(rc<0&&errno!=EINTR)sysfail("poll");
        if(rc>0&&(p.revents&(POLLERR|POLLHUP|POLLNVAL)))throw std::runtime_error("UDP socket poll error");
    }
    return {};
}
}
SenderTransport::SenderTransport(const Config& c){
    try{
        const auto iface=resolve_iface(c);
        if(c.transport!=Transport::Udp){
            link_=std::make_unique<EthernetTransport>(c,iface.name,iface.index);
            return;
        }
        tx_=udp();rx_=udp();bind4(tx_,iface.addr,0);bind4(rx_,iface.addr,c.ack_port);
        ip_mreqn out{};out.imr_address.s_addr=iface.addr;out.imr_ifindex=iface.index;
        opt(tx_,IPPROTO_IP,IP_MULTICAST_IF,out,"IP_MULTICAST_IF");
        const unsigned char ttl=1,loop=c.multicast_loop?1:0;
        opt(tx_,IPPROTO_IP,IP_MULTICAST_TTL,ttl,"IP_MULTICAST_TTL");
        opt(tx_,IPPROTO_IP,IP_MULTICAST_LOOP,loop,"IP_MULTICAST_LOOP");
        const int do_not_fragment=IP_PMTUDISC_DO;opt(tx_,IPPROTO_IP,IP_MTU_DISCOVER,do_not_fragment,"IP_MTU_DISCOVER");
        const int rbuf=262144;opt(rx_,SOL_SOCKET,SO_RCVBUF,rbuf,"SO_RCVBUF");
        connect_tx(tx_,addr(ipv4(c.group),c.data_port));
    }catch(...){close_fd(tx_);close_fd(rx_);throw;}
}
SenderTransport::~SenderTransport(){close_fd(tx_);close_fd(rx_);}
DataView SenderTransport::stage(DataPacket& p){return link_?link_->stage(p):DataView(p);}
void SenderTransport::send(ConstDataView p){if(link_)link_->send(p);else send_exact(tx_,p);}
std::optional<DatagramView> SenderTransport::receive(std::uint64_t d,WaitMode m){return link_?link_->receive(d,m):read_until(rx_,d,m,buffer_);}
ReceiverTransport::ReceiverTransport(const Config& c){
    try{
        const auto iface=resolve_iface(c);
        if(c.transport!=Transport::Udp){
            link_=std::make_unique<EthernetTransport>(c,iface.name,iface.index);
            return;
        }
        tx_=udp();rx_=udp();bind4(tx_,iface.addr,0);
        const int yes=1;opt(rx_,SOL_SOCKET,SO_REUSEADDR,yes,"SO_REUSEADDR");
        const int rbuf=262144;opt(rx_,SOL_SOCKET,SO_RCVBUF,rbuf,"SO_RCVBUF");
        bind4(rx_,ipv4(c.group),c.data_port);
        ip_mreqn m{};m.imr_multiaddr.s_addr=ipv4(c.group);m.imr_address.s_addr=iface.addr;m.imr_ifindex=iface.index;
        opt(rx_,IPPROTO_IP,IP_ADD_MEMBERSHIP,m,"IP_ADD_MEMBERSHIP");
#ifdef IP_MULTICAST_ALL
        const int only_memberships=0;opt(rx_,IPPROTO_IP,IP_MULTICAST_ALL,only_memberships,"IP_MULTICAST_ALL");
#endif
        connect_tx(tx_,addr(ipv4(c.sender_ip),c.ack_port));
    }catch(...){close_fd(tx_);close_fd(rx_);throw;}
}
ReceiverTransport::~ReceiverTransport(){close_fd(tx_);close_fd(rx_);}
std::optional<DatagramView> ReceiverTransport::receive(std::uint64_t d,WaitMode m){return link_?link_->receive(d,m):read_until(rx_,d,m,buffer_);}
void ReceiverTransport::reply(const Ack& a,bool compact){
    if(compact){
        if(!link_)throw std::logic_error("compact reply requires L2");
        link_->send(make_compact_ack(a));
    }else send_ack(make_ack(a));
}
void ReceiverTransport::send_ack(const AckPacket& p){if(link_)link_->send(p);else send_exact(tx_,p);}
} // namespace archlab
