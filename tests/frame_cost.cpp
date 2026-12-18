// In-process timing of the sender only. Same encoder, data, header and checks in both cases.
// This is a CPU microbenchmark. It neither measures the NIC nor tests the 100 us bound.
#include "../src/ethernet.hpp"
#include <algorithm>
#include <atomic>
#include <iomanip>
#include <iostream>
#include <numeric>
using namespace archlab;

namespace {
constexpr unsigned N=200000;
double sample(ether::Codec& codec,DataView p) {
    const auto start=monotonic_ns();
    for(unsigned i=1;i<=N;i++){
        update_data(p,{Kind::Data,42,i,0});
        auto bytes=codec.encode(p);
        if(bytes.size()!=2044)throw std::logic_error("bad size");
        std::atomic_signal_fence(std::memory_order_seq_cst);
    }
    const auto elapsed=monotonic_ns()-start;
    if(parse_data(codec.encode(p).subspan(ether::PREFIX)).value().seq!=N)
        throw std::logic_error("wrong DATA");
    return double(elapsed)/N;
}
}
int main(){
    auto a=parse_config("node_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\ninterface=lab0\n"
                        "auto_pair=true\ntransport=l2\nsummary_only=true\nrole=sender\nexpected=2@192.168.77.2\n");
    const ether::Mac one{2,0,0,0,0,1},two{2,0,0,0,0,2};
    std::array<ether::Neighbor,1> peers{{{two,ipv4(a.peers.front().ip)}}};
    ether::Codec old(a,one,peers), staged(a,one,peers);
    auto packet=make_data({Kind::Data,42,1,0});
    auto view=staged.stage(packet);
    std::array<double,11> before{},after{};
    sample(old,packet);
    sample(staged,view);
    for(unsigned k=0;k<before.size();++k){
        if(k%2){after[k]=sample(staged,view);before[k]=sample(old,packet);}
        else{before[k]=sample(old,packet);after[k]=sample(staged,view);}
    }
    auto x=old.encode(packet),y=staged.encode(view);
    if(!std::equal(x.begin(),x.end(),y.begin(),y.end()))return 1;
    std::sort(before.begin(),before.end());
    std::sort(after.begin(),after.end());
    std::cout<<"Frame preparation only | hot cache | median of 11 x "<<N<<" | no network\n"
             <<std::fixed<<std::setprecision(2)<<"Copy "<<before[5]<<" ns | In place "<<after[5]
             <<" ns | Difference "<<before[5]-after[5]<<" ns | Identical frames\n";
}
