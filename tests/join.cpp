// In-memory setup channel. No actual network calls or ambient privileges.
#include "../src/join.hpp"
#include "../src/summary.hpp"
#include <deque>
#include <iostream>
#include <stdexcept>
using namespace archlab;
using namespace archlab::join;
namespace {
constexpr Mac one{2,0,0,0,0,1},two{2,0,0,0,0,2},three{2,0,0,0,0,3},extra{2,0,0,0,0,4};
constexpr std::uint64_t id=0xFEEEDDCCBBAA3322ULL;
void check(bool ok){if(!ok)throw std::runtime_error("unexpected test result");}
template<class Fn>void reject(Fn fn){
    try{fn();}catch(const std::runtime_error&){return;}
    throw std::runtime_error("expected rejection");
}
struct Virtual:Channel{
    std::deque<Frame> incoming;
    std::vector<Frame> sent;
    std::uint64_t current=1000000000;
    explicit Virtual(Mac here){local=here;}
    Frame receive_until(std::uint64_t deadline)override{
        if(incoming.empty()){current=deadline;return {};}
        auto f=incoming.front();incoming.pop_front();current+=5000;return f;
    }
    void post(const Frame& f)override{sent.push_back(f);}
    std::uint64_t now()const override{return current;}
};
std::string settings(unsigned n,bool solo=false) {
    auto label=std::to_string(n);
    auto s="node_id="+label+"\nlocal_ip=192.168.77."+label+
       "\nsender_ip=192.168.77.1\ninterface=enp1s0\nauto_pair=true\ntransport=l2\nsummary_only=true\n";
    s+=n==1?(solo?"role=sender\nexpected=2@192.168.77.2\n":"role=sender\nexpected=2@192.168.77.2,3@192.168.77.3\n"):"role=receiver\n";
    return s;
}
void simulated(bool solo,bool compact=false,unsigned step=0,std::uint64_t seconds=LAB_DURATION_S){
    auto a=parse_config(settings(1,solo)+"duration_s="+std::to_string(seconds)+"\n"), b=parse_config(settings(2)), c=parse_config(settings(3));
    Virtual sender(one), rx2(two), rx3(three);
    a.compact_ack=compact;
    if(step)b.compact_ack=c.compact_ack=compact;
    a.comparison_step=b.comparison_step=c.comparison_step=step;
    Session session{id,std::uint8_t(solo?1:2),a.duration_s,std::uint8_t((step<<1)|unsigned(compact))};
    const auto offer=encode(a,session,one,group_of(a));
    check(offer.size()==2044);
    for(int i:{1,12,14,22,25,26,31,33,44,56,1200}){
        Frame bad=offer;bad[i]^=0x80;rx2.incoming.push_back(bad);
    }
    rx2.incoming.push_back(Frame(20,0));rx2.incoming.push_back(offer);
    const auto x=negotiate(b,rx2,0);check(x.id==id&&x.count==session.count&&rx2.incoming.empty());
    check(x.seconds==seconds && b.duration_s==seconds);
    announce(b,x,rx2);check(rx2.sent.size()==3 && rx2.sent[0].size()==60);
    rx3.incoming.push_back(offer);
    if(!solo){
        const auto y=negotiate(c,rx3,0);
        check(y.seconds==seconds && c.duration_s==seconds);
        announce(c,y,rx3);
        for(const auto& f:rx3.sent)sender.incoming.push_back(f);
    }else reject([&]{negotiate(c,rx3,0);});
    auto stale=rx2.sent[0];stale[35]^=1;sender.incoming.push_back(stale);
    sender.incoming.push_back(Frame{0x12});
    sender.incoming.push_back(rx2.sent.back());
    const auto z=negotiate(a,sender,id);
    check(z.seconds==seconds);
    check(z.id==id&&a.link_macs.size()==1u+session.count&&a.link_macs[1]==two);
    check(sender.sent.front()==offer && b.link_macs[1]==one);
    if(!solo)check(a.link_macs[2]==three);
    // Use registered MACs to pass an actual frame and each ACK through the v3 codec and barrier.
    std::vector<ether::Neighbor> peers;
    for(std::size_t k=0;k<a.peers.size();k++)peers.push_back({a.link_macs[k+1],ipv4(a.peers[k].ip)});
    ether::Codec tx(a,one,peers);Barrier barrier(a.peers);barrier.reset(id,101,Kind::Data);
    auto src=make_data({Kind::Warmup,id,100,0});
    auto staged=tx.stage(src);
    update_data(staged,{Kind::Data,id,101,0});
    const auto wire=tx.encode(staged);
    ether::Codec legacy(a,one,peers);
    const auto check_wire=legacy.encode(make_data({Kind::Data,id,101,0}));
    check(std::equal(wire.begin(),wire.end(),check_wire.begin(),check_wire.end()));
    check(staged.data()==wire.data()+ether::PREFIX);
    check(wire.size()==2044);
    for(unsigned n=2;n<=1u+session.count;++n){
        const Config& r=n==2?b:c;
        std::array<ether::Neighbor,1> uplink{{{r.link_macs[1],ipv4(r.sender_ip)}}};
        ether::Codec rx(r,r.link_macs[0],uplink);
        check(!rx.decode(offer,0));
        const auto d=rx.decode(wire,10000);
        check(d&&parse_data(d->view())->seq==101);
        check(r.compact_ack==compact);
        const Ack replyData{Kind::Data,n,id,101,0,101,0,0,20000,120};
        const auto ack=compact?rx.encode(make_compact_ack(replyData)):rx.encode(make_ack(replyData));
        check(ack.size()==(compact?60:114));
        Frame badTag(ack.begin(),ack.end());badTag[23]^=1;
        check(!tx.decode(badTag,40000));
        const auto reply=tx.decode(ack,40000);
        check(reply.has_value());
        auto decoded=compact?parse_compact_ack(reply->view()):parse_ack(reply->view());
        check(decoded && decoded->processed==101 && decoded->app_ns==120 && decoded->done_raw_ns==20000);
        check(barrier.add(*decoded,reply->source_address,40000)==AckDecision::Accepted);
        check(barrier.complete()==(n==1u+session.count));
    }
}
}
int main(){
    for(bool solo:{true,false}){
        simulated(solo);
        simulated(solo,true);
        for(unsigned step=1;step<=4;step++)simulated(solo,step==2||step==3,step);
    }
    for(auto t : std::array<std::uint64_t,9>{0,1,301,600,601,65536,86400,1ULL<<40,UINT64_MAX}){
        simulated(false,false,0,t);
        simulated(false,true,0,t);
        simulated(true,false,0,t);
    }
    simulated(false,true,2,7200);
    reject([]{auto r=parse_config(settings(2));r.comparison_step=1;Virtual rx(two);
        rx.incoming.push_back(encode(parse_config(settings(1)),{id,2,0,2},one,group_of(r)));
        negotiate(r,rx,0);});
    reject([]{auto r=parse_config(settings(2));Virtual rx(two);
        auto old=encode(parse_config(settings(1)),{id,2,10},one,group_of(r));
        old[21]='1'; rx.incoming.push_back(old);negotiate(r,rx,0);});
    auto single=parse_config(settings(1,true)+"compact_ack=true\n");
    check(single.compact_ack);
    reject([]{parse_config(settings(2)+"compact_ack=true\n");});
    reject([]{auto r=parse_config(settings(2)); Virtual rx(two);
        rx.incoming.push_back(encode(parse_config(settings(1)),{id,2,10,2},one,group_of(r)));
        negotiate(r,rx,0);});
    for(Kind kind:{Kind::Warmup,Kind::Data,Kind::End}){
        Ack a{kind,3,id,0xf1234567,0,0x92345678,0x1234,0x5678,0x123456789abcdef0,0xabcdef01};
        auto bytes=make_compact_ack(a);
        check(bytes.front()==std::uint8_t(kind) && bytes[2]==0xfe && bytes[9]==0x22 && bytes[10]==0xf1 && bytes[13]==0x67);
        check(!parse_ack(bytes)&&!parse_compact_ack(make_ack(a)));
        auto b=parse_compact_ack(bytes).value();
        check(b.kind==a.kind&&b.run==id&&b.seq==a.seq&&b.processed==a.processed&&b.node_id==3&&
              b.done_raw_ns==a.done_raw_ns&&b.app_ns==a.app_ns&&b.errors==a.errors&&b.duplicates==a.duplicates);
        bytes[1]=1;check(!parse_compact_ack(bytes));
        a.duplicates=65536; reject([&]{make_compact_ack(a);});
        a.duplicates=0; a.seq=1ull<<32; reject([&]{make_compact_ack(a);});
        a.processed=a.seq-(kind==Kind::End);
        auto wide=parse_compact_ack(make_compact_ack(a));
        check(wide && wide->seq==a.seq && wide->processed==a.processed &&
              wide->kind==kind && wide->done_raw_ns==a.done_raw_ns && wide->app_ns==a.app_ns);
    }
    const Session session{id,2,300};
    auto b=parse_config(settings(2)),c=parse_config(settings(3));
    const auto r2=encode(b,session,two,one);
    for(int k=0;k<7;++k){
        Virtual tx(one);auto a=parse_config(settings(1));
        tx.incoming.push_back(r2);
        if(k==0)tx.incoming.push_back(encode(c,session,two,one));
        if(k==1)tx.incoming.push_back(encode(b,session,extra,one));
        if(k==2)tx.incoming.push_back(r2);
        if(k==3)tx.incoming.push_back(encode(c,{id-1,2,300},three,one));
        if(k==4)tx.incoming.push_back(encode(c,session,three,extra));
        // Every bit at offsets 48..55 is duration data. Reject a
        // syntactically valid READY that echoes another duration.
        if(k==6)tx.incoming.push_back(encode(c,{id,2,300+(1ULL<<63)},three,one));
        if(k==5){auto d=c;d.group="239.255.77.1";tx.incoming.push_back(encode(d,session,three,one));}
        reject([&]{negotiate(a,tx,id);});
    }
    for(auto suffix:{"site=home\n","link_macs=02:00:00:00:00:02,02:00:00:00:00:01\n"})reject([&]{parse_config(settings(2)+suffix);});
    reject([]{parse_config(settings(4));});
    Summary high;
    high.n=high.fine[300]=UINT32_MAX;
    high.add(30000,1,1000);
    check(high.quantile(999)=="30.0" && high.fine[300]==(1ULL<<32));
    Summary s;
    for(auto n:{99000,99001,100000,100001})s.add(n,n,1000);
    check(s.confirmed==1 && s.over==1 && s.bins[3]==3 && s.bins[4]==1 && s.peak_seq==100001);
    check(s.quantile(500)=="99.1" && s.quantile(990)=="100.1");
    s.add(1000001,3,1000);check(s.quantile(999)==">1000");
    std::cout<<"PASS: simulated L2 enrollment, one/two receivers, actual frame & ACK codecs, different channels, missing and duplicate roles, 99/100 us edges\n";
}
