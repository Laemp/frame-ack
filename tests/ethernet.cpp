#include "../src/ethernet.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace archlab;
using namespace archlab::ether;
namespace {
void check(bool ok,const char* what){ if(!ok)throw std::runtime_error(what); }
template<class F> void must_throw(F f){
    try { f(); }catch(const std::exception&){return;}
    throw std::runtime_error("expected failure");
}
using Byte = std::uint8_t;
constexpr Mac left{2,0,0,0,0,1},right{2,0,0,0,0,2},third{2,0,0,0,0,3};
constexpr auto limit=1000000000ULL;
struct EmulatedRing {
    alignas(64) std::array<Byte,BLOCK*BLOCKS> buf{};
    Ring rx{buf.data()};
    tpacket2_hdr& slot(unsigned i) {
        return *reinterpret_cast<tpacket2_hdr*>(buf.data()+i*SLOT);
    }
    void inject(unsigned i,std::span<const Byte> bytes) {
        auto& h=slot(i);
        check(h.tp_status==TP_STATUS_KERNEL,"slot not released");
        h.tp_len=h.tp_snaplen=bytes.size();
        h.tp_mac=66;
        std::memcpy(buf.data()+i*SLOT+h.tp_mac,bytes.data(),bytes.size());
        __atomic_store_n(&h.tp_status,TP_STATUS_USER|TP_STATUS_TS_SOFTWARE,__ATOMIC_RELEASE);
    }
};
}
int main() {
    const auto c1=read_config("tools/configs/pc1-three.conf"), c2=read_config("tools/configs/pc2.conf"), c3=read_config("tools/configs/pc3.conf");
    const std::array<Neighbor,2> receivers{{{right,ipv4(c2.local_ip)},{third,ipv4(c3.local_ip)}}};
    const std::array<Neighbor,1> src{{{left,ipv4(c1.local_ip)}}};
    Codec sender(c1,left,receivers),r2(c2,right,src),r3(c3,third,src);
    auto data=make_data({Kind::Warmup,123,456,0});
    update_data(data,{Kind::Data,42,1,0});
    auto wire=sender.encode(data);
    check(wire.size()+4==2048&&wire[12]==0x88&&wire[13]==0xb5,"frame size and type");
    check(wire[0]==3&&wire[1]==0x41&&wire[2]==0x4c,"group address");
    check((wire[6]&1)==0,"source unicast");
    check(!sender.decode(wire,10),"no self reception");
    for(auto* receiver:{&r2,&r3}) {
        auto d=receiver->decode(wire,123);
        check(d && d->received_ns==123 && d->source_address==src[0].ip,"multicast delivery");
        auto h=parse_data(d->view());
        check(h && h->kind==Kind::Data && h->seq==1 && h->run==42,"data body");
    }
    for(std::size_t j=0;j<PREFIX;++j){
        std::vector<Byte> wrong(wire.begin(),wire.end());
        wrong[j]^=0x40;
        check(!r2.decode(wrong,1),"wrong address, channel, or reserved bytes accepted");
    }
    check(r2.decode(wire.first(wire.size()-1),0)->bytes.empty(),"truncated frame");
    check(!r3.decode(wire.first(1),0),"short header");
    must_throw([&]{r3.encode(data);});
    must_throw([&]{auto n=receivers;n[1].mac=right;Codec bad(c1,left,n);});
    must_throw([&]{auto n=receivers;n[1].ip=n[0].ip;Codec bad(c1,left,n);});
    check(parse_transport("l2")==Transport::Ethernet,"L2 option");
    check(parse_transport("l2-bypass")==Transport::EthernetBypass,"bypass option");
    must_throw([]{parse_transport("bogus");});
    Barrier barrier(c1.peers);
    barrier.reset(42,1,Kind::Data);
    for(int i:{3,2}){
        Ack a{Kind::Data,static_cast<unsigned>(i),42,1,0,1,0,0,10000,239};
        auto w=(i==2?r2:r3).encode(make_ack(a));
        check(w.size()+4==118&&std::memcmp(w.data(),left.data(),6)==0,"unicast ACK size");
        check(!r2.decode(w,0)&&!r3.decode(w,0),"no ACK on other receivers");
        auto reply=sender.decode(w,25000);
        check(reply.has_value(),"unicast ACK missing");
        auto parsed=parse_ack(reply->view());
        check(parsed&&parsed->app_ns==239,"APP interval");
        check(barrier.add(*parsed,reply->source_address,reply->received_ns)==AckDecision::Accepted,"source validated");
        check(barrier.complete()==(i==2),"second receiver barrier");
    }
    EmulatedRing ring;
    std::vector<Byte> unrelated(wire.begin(),wire.end());
    unrelated[0]^=1;
    ring.inject(0,unrelated);
    for(unsigned seq=1;seq<=3*SLOTS;++seq){
        update_data(data,{Kind::Data,44,seq,0});
        auto w=sender.encode(data);
        ring.inject(seq%SLOTS,w);
        auto d=ring.rx.read(r2,-1,monotonic_ns()+limit,WaitMode::Spin);
        check(d && parse_data(d->bytes)->seq==seq,"ring slot order");
        check(!ring.slot((seq-1)%SLOTS).tp_status,"previous slot released");
        check(ring.slot(seq%SLOTS).tp_status&TP_STATUS_USER,"view lifetime");
    }
    check(!ring.rx.read(r2,-1,monotonic_ns(),WaitMode::Spin),"spin timeout");
    check(!ring.rx.read(r2,-1,monotonic_ns(),WaitMode::Poll),"poll timeout");
    for(auto flags:{TP_STATUS_LOSING,TP_STATUS_COPY,TP_STATUS_VLAN_VALID,0}){
        EmulatedRing f;
        f.inject(0,wire);
        f.slot(0).tp_status |= flags;
        if(!flags)f.slot(0).tp_mac=SLOT-10;
        must_throw([&]{f.rx.read(r3,-1,monotonic_ns()+limit,WaitMode::Poll);});
    }
    std::cout<<"PASS: offline Ethernet data/ACK sizes, multicast, peer validation, reverse ACKs, barrier, TPACKET_V2 slot wrap/release, truncation, drops, timeout\n";
}
