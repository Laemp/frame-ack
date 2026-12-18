#include "archlab.hpp"
#include <iostream>
#include <string>
#include <stdexcept>

using namespace archlab;
void require(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
constexpr auto minimal="role=sender\nnode_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\nexpected=2@192.168.77.2\n";
void rejects(std::string s){try{(void)parse_config(s);}catch(const ConfigError&){return;}throw std::runtime_error("invalid config accepted");}
int main(){
    const auto c=read_config("tools/configs/pc1-two.conf"), c3=read_config("tools/configs/pc1-three.conf");
    require(c.role==Role::Sender&&c.duration_s==300&&c.peers.size()==1,"2-PC config");
    require(c3.peers.size()==2,"3-PC config");
    require(read_config("tools/configs/pc2.conf").node_id==2&&read_config("tools/configs/pc3.conf").node_id==3,"receiver configs");
    require(parse_config(minimal).peers.size()==1,"minimal config");
    require(parse_config(minimal).duration_s==300,"default duration");
    for(std::uint64_t t:std::array<std::uint64_t,10>{0,1,300,301,600,601,3600,86400,1ULL<<38,UINT64_MAX})
        require(parse_config(std::string(minimal)+"duration_s="+std::to_string(t)+"\n").duration_s==t,"valid duration");
    for(std::string t:{"-1","1.5","18446744073709551616","1s",""})
        rejects(std::string(minimal)+"duration_s="+t+"\n");
    rejects("");rejects(std::string(minimal)+"frame_bytes=2000\n");
    rejects(std::string(minimal)+"node_id=1\n");rejects(std::string(minimal)+"group=127.0.0.1\n");
    rejects(std::string(minimal)+"unknown=true\n");rejects(std::string(minimal)+"clock_mode=common\n");
    rejects(std::string(minimal)+std::string("\0",1));rejects(std::string(65537,'a'));
    rejects("role=sender\nnode_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\nexpected=2@192.168.77.2,2@192.168.77.3\n");
    rejects("role=sender\nnode_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\nexpected=2@192.168.77.2,3@192.168.77.2\n");
    rejects("role=sender\nnode_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\nexpected=2@192.168.77.2,\n");
    auto p=make_data({Kind::Data,123,456,789});auto h=parse_data(p);
    require(h&&h->run==123&&h->seq==456&&h->tx_common_ns==789,"data encoding");
    require(14+20+8+p.size()+4==2048,"full Ethernet frame byte count");
    set_tx_common(p,1234567890123ULL);require(parse_data(p)->tx_common_ns==1234567890123ULL,"timestamp update");
    p.back()=0;require(!parse_data(p),"corrupted payload rejected");
    require(!parse_data(std::span<const std::uint8_t>(p.data(),39)),"short payload rejected");
    Ack a{Kind::Data,3,123,456,999,456,0,0,1234567890ULL};auto w=make_ack(a);auto decoded=parse_ack(w);
    require(decoded&&decoded->node_id==3&&decoded->processed==456&&decoded->done_common_ns==999&&decoded->done_raw_ns==1234567890ULL&&w.size()==72,"ACK encoding");
    w[0]=0;require(!parse_ack(w),"malformed ACK rejected");
    Barrier b(c3.peers);b.reset(123,456,Kind::Data);
    auto ip2=ipv4("192.168.77.2"),ip3=ipv4("192.168.77.3");
    require(b.add(a,ip2,70)==AckDecision::ForeignOrStale,"wrong source rejected");
    require(b.add(a,ip3,70)==AckDecision::Accepted&&!b.complete(),"first ACK insufficient");
    require(b.add(a,ip3,71)==AckDecision::Duplicate&&!b.complete(),"duplicate insufficient");
    a.node_id=2;a.seq=455;require(b.add(a,ip2,80)==AckDecision::ForeignOrStale,"stale rejected");
    a.seq=456;require(b.add(a,ip2,81)==AckDecision::Accepted&&b.complete(),"barrier completes only after both ACKs");
    b.reset(123,457,Kind::Data);require(!b.complete(),"next round resets barrier");
    require(evaluate_timing(99000,0,0,c).proof==TimingProof::Confirmed,"conservative ACK margin");
    require(evaluate_timing(99001,0,0,c).proof==TimingProof::Unconfirmed,"ACK margin crossing limit");
    require(evaluate_timing(150000,0,0,c).proof==TimingProof::Unconfirmed,"ACK > 100us is not a definite forward violation");
    auto sync=c;sync.clock_mode=ClockMode::CommonRealtime;sync.clock_error_ns=5000;
    require(evaluate_timing(150000,1000000,1090000,sync).proof==TimingProof::Confirmed,"common-clock upper bound pass");
    require(evaluate_timing(150000,1000000,1110000,sync).proof==TimingProof::Violation,"definite one-way violation");
    require(evaluate_timing(150000,1000000,1102000,sync).proof==TimingProof::Unconfirmed,"uncertainty overlaps threshold");
    require(!evaluate_timing(50000,1000000,1110000,sync).one_way_ns,"invalid common clock comparison");
    std::cout<<"PASS: configuration, 2048-byte wire size, codecs, barrier, timing criteria\n";
}
