// Independent verification fixture: substitute localhost UDP sockets ONLY for raw-link I/O.
#include "join.hpp"
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <poll.h>
#include <iostream>
#include <cerrno>
#include <cstring>

namespace archlab {
namespace test {
using namespace join;
sockaddr_in destination(std::string path){
    sockaddr_in a{};
    a.sin_family=AF_INET;
    a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    a.sin_port=htons(atoi(getenv("TESTPORT"))+(path.starts_with("data")?5:0)+path.back()-'0');
    return a;
}
std::string sockname(const char* name,unsigned n) {return std::string(name)+std::to_string(n);}
struct Socket{
    int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
    std::string name;
    unsigned me,receivers;
    Socket(const char* channel,const Config& c):name(channel),me(c.node_id),receivers(c.peers.size()){
        auto a=destination(sockname(channel,me));
        if(::bind(fd,(const sockaddr*)&a,sizeof a))throw std::runtime_error("bind");
    }
    ~Socket(){::close(fd);}
    void post(std::span<const std::uint8_t> bytes){
        for(unsigned i=me==1?2:1;i<=(me==1?1+receivers:1);++i){
            auto a=destination(sockname(name.c_str(),i));
            auto rc=sendto(fd,bytes.data(),bytes.size(),0,(const sockaddr*)&a,sizeof a);
            if(rc<0 && name=="setup" && (errno==ENOENT||errno==ECONNREFUSED))continue;
            if(rc!=(ssize_t)bytes.size())throw std::runtime_error("datagram send");
        }
    }
    Frame read(std::uint64_t deadline){
        pollfd p{fd,POLLIN,0};auto now=monotonic_ns();
        if(now>=deadline||poll(&p,1,(deadline-now+999999)/1000000)<=0)return {};
        Frame v(4096);auto n=recv(fd,v.data(),v.size(),0);
        if(n<0)throw std::runtime_error("datagram read");
        v.resize(n);return v;
    }
};
struct TestWire:Channel{
    Socket socket;
    TestWire(const Config& c):socket("setup",c) {local={2,0,0,0,0,std::uint8_t(c.node_id)};}
    void post(const Frame& f)override{socket.post(f);}
    Frame receive_until(std::uint64_t t)override{return socket.read(t);}
    std::uint64_t now()const override{return monotonic_ns();}
};
struct Data:Socket{
    Frame buffer;
    unsigned txSize,rxSize;
    Data(const Config& c):Socket("data",c){
        auto ack=c.compact_ack?60:114;
        txSize=me==1?2044:ack;
        rxSize=me==1?ack:2044;
    }
};
}
namespace join{
Session prepare(Config& c){
    test::TestWire io(c);
    return negotiate(c,io,c.node_id==1?new_run_id():0);
}
void ready(const Config& c,const Session& s){
    test::TestWire io(c);announce(c,s,io);
}
}
EthernetTransport::EthernetTransport(const Config& c,const std::string&,int){
    std::vector<ether::Neighbor> peers;
    if(c.node_id==1)for(unsigned i=0;i<c.peers.size();++i)peers.push_back({c.link_macs.at(i+1),ipv4(c.peers[i].ip)});
    else peers.push_back({c.link_macs.at(1),ipv4(c.sender_ip)});
    codec_.emplace(c,c.link_macs.at(0),peers);mapping_=new test::Data(c);
}
EthernetTransport::~EthernetTransport(){delete static_cast<test::Data*>(mapping_);}
void EthernetTransport::send(std::span<const std::uint8_t> p){
    auto& io=*static_cast<test::Data*>(mapping_);auto wire=codec_->encode(p);
    if(wire.size()!=io.txSize)throw std::logic_error("wrong frame size");
    io.post(wire);
}
std::optional<DatagramView> EthernetTransport::receive(std::uint64_t deadline,WaitMode){
    auto& io=*static_cast<test::Data*>(mapping_);io.buffer=io.read(deadline);
    if(io.buffer.empty())return {};
    if(io.buffer.size()!=io.rxSize)throw std::logic_error("wrong frame size");
    return codec_->decode(io.buffer,monotonic_ns());
}
}
