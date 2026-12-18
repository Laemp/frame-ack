#include "join.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <system_error>
#include <unistd.h>

namespace archlab::join {
namespace {
constexpr std::uint64_t MS=1000000;
constexpr std::size_t INVITE=FRAME_BYTES-ETH_FCS_LEN, READY=60;
constexpr std::string_view MARK="ALAB-J02";
bool good(Mac m){ return m!=Mac{} && !(m[0]&1); }
std::string format(Mac m) {
    std::ostringstream s;
    s<<std::hex<<std::setfill('0');
    for (std::size_t i=0;i<m.size();++i) {
        if(i)s<<':';
        s<<std::setw(2)<<unsigned(m[i]);
    }
    return s.str();
}
void put(Frame& f,unsigned off,unsigned n,std::uint64_t v) {
    while(n){f[off+--n]=v&255;v>>=8;}
}
std::uint64_t get(const Frame& f,unsigned off,unsigned n) {
    std::uint64_t v{};
    while(n--)v=(v<<8)|f[off++];
    return v;
}
struct Message { Mac from; unsigned role; Session session; };
std::optional<Message> decode(const Frame& f,const Config& c,Mac local) {
    const auto receiving=c.role==Role::Receiver;
    const auto to=receiving?group_of(c):local;
    if(f.size()!=(receiving?INVITE:READY) ||
       !std::equal(to.begin(),to.end(),f.begin()) ||
       get(f,12,2)!=ether::TYPE || !std::equal(MARK.begin(),MARK.end(),f.begin()+14) ||
       f[22]!=PROTOCOL_VERSION || get(f,26,4)!=ntohl(ipv4(c.group)) ||
       get(f,30,2)!=c.data_port || get(f,32,2)!=c.ack_port ||
       get(f,42,2)!=FRAME_BYTES || get(f,44,4)!=c.warmup_rounds ||
       f[25]>9 || !std::all_of(f.begin()+56,f.end(),[](auto x){return x==0x5a;}))
        return {};
    Mac from{};
    std::copy_n(f.begin()+6,6,from.begin());
    const unsigned role=f[23];
    Session session{get(f,34,8),f[24],get(f,48,8),f[25]};
    if(!good(from)||from==local||!session.id||(!session.seconds && (session.flags>>1))||
       (session.count!=1&&session.count!=2)||
       (receiving?(role!=1 || c.node_id>1u+session.count):(role<2 || role>1u+session.count)))return {};
    return Message{from,role,session};
}
[[noreturn]] void fail(const char* where){throw std::system_error(errno,std::generic_category(),where);}
struct Handle {
    int fd=::socket(AF_PACKET,SOCK_RAW|SOCK_CLOEXEC,0);
    ~Handle(){if(fd>=0)::close(fd);}
};
class Wire final: public Channel {
    Handle handle;
public:
    Wire(const Config& c,bool subscribe){
        const int fd=handle.fd;
        if(fd<0)fail("AF_PACKET, check CAP_NET_RAW");
        if(c.interface.empty()||c.interface.size()>=IFNAMSIZ)throw ConfigError("invalid Ethernet device");
        ifreq req{};
        std::memcpy(req.ifr_name,c.interface.c_str(),c.interface.size()+1);
        if(ioctl(fd,SIOCGIFINDEX,&req)<0)fail("device index");
        const int index=req.ifr_ifindex;
        if(ioctl(fd,SIOCGIFHWADDR,&req)<0)fail("device MAC");
        if(req.ifr_hwaddr.sa_family!=ARPHRD_ETHER)throw ConfigError("not Ethernet");
        std::memcpy(local.data(),req.ifr_hwaddr.sa_data,local.size());
        if(!good(local))throw ConfigError("invalid Ethernet MAC");
        if(ioctl(fd,SIOCGIFMTU,&req)<0)fail("MTU");
        if(req.ifr_mtu<int(MIN_IP_MTU))throw ConfigError("need MTU >= 2030");
        if(ioctl(fd,SIOCGIFFLAGS,&req)<0)fail("interface flags");
        if((req.ifr_flags&(IFF_UP|IFF_MULTICAST))!=(IFF_UP|IFF_MULTICAST))throw ConfigError("need UP and MULTICAST");
        ether::ignore_own_frames(fd);
        sockaddr_ll a{};
        a.sll_family=AF_PACKET;a.sll_ifindex=index;a.sll_protocol=htons(ether::TYPE);
        if(::bind(fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))<0)fail("bind lab link");
        if(subscribe) {
            packet_mreq m{};
            const auto group=group_of(c);
            m.mr_ifindex=index;m.mr_type=PACKET_MR_MULTICAST;m.mr_alen=6;
            std::copy(group.begin(),group.end(),m.mr_address);
            if(setsockopt(fd,SOL_PACKET,PACKET_ADD_MEMBERSHIP,&m,sizeof(m))<0)fail("join lab group");
        }
    }
    void post(const Frame& f) override {
        const auto n=::send(handle.fd,f.data(),f.size(),MSG_DONTWAIT);
        if(n<0)fail("send setup frame");
        if(std::size_t(n)!=f.size())throw std::runtime_error("short setup frame");
    }
    std::uint64_t now() const override {return monotonic_ns();}
    Frame receive_until(std::uint64_t deadline) override {
        while(!interrupted()){
            const auto t=now();
            if(t>=deadline)break;
            pollfd p{handle.fd,POLLIN,0};
            const auto rc=::poll(&p,1,int(std::min<std::uint64_t>(250,(deadline-t+MS-1)/MS)));
            if(rc<0){if(errno==EINTR)continue;fail("pair poll");}
            if(rc==0)continue;
            if(p.revents&(POLLERR|POLLHUP|POLLNVAL))throw std::runtime_error("link lost during setup");
            Frame f(INVITE);
            auto n=::recv(handle.fd,f.data(),f.size(),MSG_DONTWAIT|MSG_TRUNC);
            if(n<0){if(errno==EINTR||errno==EAGAIN)continue;fail("pair read");}
            if(std::size_t(n)>f.size())continue;
            f.resize(n);
            return f;
        }
        return {};
    }
};
}
Mac group_of(const Config& c){
    const auto id=ntohl(ipv4(c.group));
    return {0x03,0x41,0x4c,std::uint8_t(id>>16),std::uint8_t(id>>8),std::uint8_t(id)};
}
Frame encode(const Config& c,const Session& s,const Mac& from,const Mac& to) {
    Frame f(c.role==Role::Sender?INVITE:READY,0x5a);
    std::copy(to.begin(),to.end(),f.begin());
    std::copy(from.begin(),from.end(),f.begin()+6);
    put(f,12,2,ether::TYPE);
    std::copy(MARK.begin(),MARK.end(),f.begin()+14);
    f[22]=PROTOCOL_VERSION;f[23]=std::uint8_t(c.node_id);f[24]=s.count;f[25]=s.flags;
    put(f,26,4,ntohl(ipv4(c.group)));put(f,30,2,c.data_port);put(f,32,2,c.ack_port);
    put(f,34,8,s.id);put(f,42,2,FRAME_BYTES);put(f,44,4,c.warmup_rounds);put(f,48,8,s.seconds);
    return f;
}
Session negotiate(Config& c,Channel& link,std::uint64_t id) {
    if(!good(link.local)||!c.auto_pair||!c.link_macs.empty())throw ConfigError("bad automatic setup");
    c.link_macs.push_back(link.local);
    const auto start=link.now();
    if(c.role==Role::Receiver) {
        std::cout<<"WAIT PC"<<c.node_id<<" | "<<c.interface<<" | "<<format(link.local)
                 <<" | waiting for PC1 on channel "<<c.group<<std::endl;
        const auto until=start+MS*c.startup_timeout_ms;
        while(!interrupted()&&link.now()<until) {
            auto msg=decode(link.receive_until(until),c,link.local);
            if(!msg)continue;
            if((msg->session.flags>>1)!=c.comparison_step)
                throw ConfigError("Run --compare on all PCs or omit it everywhere. Restart all roles.");
            if(c.comparison_step && c.compact_ack!=bool(msg->session.flags&1))
                throw ConfigError("Unexpected comparison mode");
            c.compact_ack=bool(msg->session.flags&1);
            c.link_macs.push_back(msg->from);
            c.duration_s=msg->session.seconds;
            c.site=msg->session.count==2?"campus":"two";
            c.startup_timeout_ms=35000;
            std::cout<<"PC1 "<<format(msg->from)<<" | run="<<msg->session.id<<" | duration="<<duration_label(c.duration_s)<<std::endl;
            return msg->session;
        }
        throw std::runtime_error("No PC1 invitation. Use archlab-plus on all roles. Check the channel, cables and 2048-byte frame support.");
    }
    if(c.peers.empty() || c.peers.size()>2 || !id)throw ConfigError("invalid team");
    const Session session{id,std::uint8_t(c.peers.size()),c.duration_s,
                          std::uint8_t((c.comparison_step<<1)|unsigned(c.compact_ack))};
    const auto hello=encode(c,session,link.local,group_of(c));
    const auto limit=start+20000*MS;
    std::uint64_t next=start,settle=0;
    c.link_macs.resize(1+c.peers.size());
    unsigned joined=0;
    std::cout<<"PC1 start | "<<format(link.local)<<" | waiting for "<<unsigned(session.count)
             <<(session.count==1?" ready reply | ":" ready replies | ")<<c.group<<std::endl;
    while(!interrupted()) {
        const auto t=link.now();
        if(settle && t>=settle){c.site=session.count==2?"campus":"two";return session;}
        if(!settle && t>=limit)break;
        if(!settle && t>=next){link.post(hello);next=t+250*MS;}
        auto m=decode(link.receive_until(settle?settle:std::min(next,limit)),c,link.local);
        if(!m||m->session.id!=id||m->session.flags!=session.flags||m->session.count!=session.count||m->session.seconds!=session.seconds)continue;
        auto& slot=c.link_macs.at(m->role-1);
        if(slot==m->from)continue;
        if(slot!=Mac{})throw std::runtime_error("Multiple ports selected PC"+std::to_string(m->role));
        if(std::find(c.link_macs.begin(),c.link_macs.end(),m->from)!=c.link_macs.end())
            throw std::runtime_error("Two roles share a MAC address. Check the connections.");
        slot=m->from;
        std::cout<<"Ready PC"<<m->role<<" | "<<format(slot)<<std::endl;
        if(++joined==session.count)settle=link.now()+180*MS;
    }
    std::string missing;
    for(std::size_t i=1;i<c.link_macs.size();++i)if(c.link_macs[i]==Mac{})missing+=" PC"+std::to_string(i+1);
    const std::string version_hint=" Run the same archlab-plus release on every PC.";
    throw std::runtime_error("No ready reply from"+missing+"."+version_hint+" Check roles, channel, MTU and switch. Restart all receivers.");
}
void announce(const Config& c,const Session& session,Channel& link){
    if(c.link_macs.size()!=2 || c.link_macs[0]!=link.local || !session.id)throw ConfigError("interface changed");
    const auto msg=encode(c,session,link.local,c.link_macs[1]);
    for(unsigned i=0;i<3&&!interrupted();++i){
        if(i)::usleep(20000);
        link.post(msg);
    }
}
// Local, receive-only preflight. Never post a frame and never report a timing verdict.
// The real setup socket verifies MTU, multicast membership and binding. The second
// socket has protocol zero and checks the same ring allocation as the data path.
void probe_port(const std::string& name) {
    Config c;
    c.interface=name;
    Wire wire(c,true);
    Handle silent;
    if(silent.fd<0)fail("probe AF_PACKET");
    const int version=TPACKET_V2;
    if(setsockopt(silent.fd,SOL_PACKET,PACKET_VERSION,&version,sizeof(version))<0)fail("probe TPACKET_V2");
    const tpacket_req req{ether::BLOCK,ether::BLOCKS,ether::SLOT,ether::SLOTS};
    if(setsockopt(silent.fd,SOL_PACKET,PACKET_RX_RING,&req,sizeof(req))<0)fail("probe PACKET_RX_RING");
    constexpr auto length=ether::BLOCK*ether::BLOCKS;
    auto* memory=::mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_POPULATE,silent.fd,0);
    if(memory==MAP_FAILED)fail("probe mmap RX ring");
    if(::munmap(memory,length)<0)fail("probe munmap RX ring");
}
Session prepare(Config& c) {
    if(!c.auto_pair)return {};
    Wire w(c,c.role==Role::Receiver);
    return negotiate(c,w,c.role==Role::Sender?new_run_id():0);
}
void ready(const Config& c,const Session& s) {
    if(!c.auto_pair)return;
    Wire w(c,false);
    announce(c,s,w);
}
}
