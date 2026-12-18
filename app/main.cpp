#include "archlab.hpp"
#include "../src/join.hpp"
#include <charconv>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <string_view>
#include <thread>
#include <sched.h>

namespace {
using namespace archlab;
int integer(std::string_view s,int lo,int hi,const char* msg) {
    int n=0;
    auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),n);
    if(ec!=std::errc{}||end!=s.data()+s.size()||n<lo||n>hi)throw ConfigError(msg);
    return n;
}

int start(Config c,int cpu,bool suite,bool compare){
    cpu_set_t original{},single{};
    if(cpu>=0) {
        if(::sched_getaffinity(0,sizeof(original),&original)!=0||!CPU_ISSET(cpu,&original))
            throw ConfigError("requested CPU is offline or not allowed");
        CPU_ZERO(&single);
        CPU_SET(cpu,&single);
    }
    auto affinity=[&](bool pin) {
        if(cpu>=0 && ::sched_setaffinity(0,sizeof(original),pin?&single:&original)!=0)
            throw std::runtime_error("sched_setaffinity failed");
    };
    const bool sender=c.role==Role::Sender;
    if(compare) {
        // Use one CPU throughout. Pair afresh between trials and alternate ACK formats.
        affinity(cpu>=0);
        std::array<TrialResult,4> rows{};
        constexpr bool small[]={false,true,true,false};
        for(unsigned k=0;k<rows.size();++k) {
            if(k&&sender)std::this_thread::sleep_for(std::chrono::milliseconds(700));
            if(interrupted())return 2;
            c.comparison_step=k+1;
            c.compact_ack=small[k];
            if(k&&!sender)c.startup_timeout_ms=35000;
            std::cout<<"TRIAL "<<k+1<<"/4 | DATA 2048 B | ACK "<<(small[k]?64:118)<<" B"<<std::endl;
            const int rc=sender?run_sender(c,nullptr,&rows[k]):run_receiver(c);
            if(rc!=0 && rc!=3)return rc;
        }
        if(sender) {
            std::cout<<"\nLast ACK per cycle (us) | percentiles rounded up to 0.1 us\n"
                     <<" #   ACK    cycles     cycles/s     P50      P99    P99.9        max    >100    proof%\n";
            for(unsigned k=0;k<rows.size();++k) {
                const auto& t=rows[k];
                std::cout<<std::setw(2)<<k+1<<std::setw(6)<<(small[k]?64:118)
                    <<std::setw(10)<<t.cycles<<std::fixed<<std::setprecision(1)<<std::setw(13)<<t.rate
                    <<std::setw(8)<<t.p50<<std::setw(9)<<t.p99<<std::setw(9)<<t.p999
                    <<std::setprecision(3)<<std::setw(11)<<double(t.peak_ns)/1000
                    <<std::setw(8)<<t.above100<<std::setw(10)<<(t.cycles?100.*t.confirmed/t.cycles:0)<<'\n';
            }
            std::cout<<"proof% = cycles with last ACK + "<<c.local_margin_ns/1000.0
                     <<" us margin <= 100 us. A late ACK alone cannot prove a late computation.\n";
        }
        std::cout<<"COMPARISON COMPLETE | diagnostic only | see individual verdicts"<<std::endl;
        return 0;
    }
    if(!suite) {
        affinity(cpu>=0);
        return sender?run_sender(c):run_receiver(c);
    }
    // Keep the first/last controls and repeat both Ethernet configurations.
    // Spaces between runs are outside the measurement interval.
    struct Step { Transport method; bool pin; };
    using enum Transport;
    constexpr Step steps[]={{Udp,false},{Udp,true},{Ethernet,true},{EthernetBypass,true},
                            {EthernetBypass,true},{Ethernet,true},{Udp,true},{Udp,false}};
    for(std::size_t i=0;i<std::size(steps);++i) {
        if(sender&&i)std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        if(interrupted())return 2;
        c.transport=steps[i].method;
        affinity(steps[i].pin);
        const int pin=steps[i].pin?cpu:-1;
        std::cout<<"TRIAL "<<i+1<<"/"<<std::size(steps)<<" "<<transport_name(c.transport)
                 <<" cpu="<<pin<<std::endl;
        std::string path;
        const auto result=sender?run_sender(c,&path):run_receiver(c);
        if(!path.empty())std::cout<<"SAMPLE "<<pin<<" "<<path<<std::endl;
        // NOT_CONFIRMED is a valid experiment. Never continue on protocol errors.
        if(result!=0 && result!=3)return result;
    }
    std::cout<<"SUITE COMPLETE (diagnostic only; check each run separately)"<<std::endl;
    return 0;
}
}
int main(int argc,char** argv){
    using namespace archlab;
    try{
        if(argc==3 && std::string_view(argv[1])=="--probe-port") {
            join::probe_port(argv[2]);
            std::cout<<"PORT PROBE OK | local AF_PACKET, multicast and RX ring | no frames sent\n";
            return 0;
        }
        if(argc==3 && std::string_view(argv[1])=="--check-cpu") {
            const int cpu=integer(argv[2],0,CPU_SETSIZE-1,"invalid CPU");
            cpu_set_t allowed{},single{};
            if(sched_getaffinity(0,sizeof(allowed),&allowed) || !CPU_ISSET(cpu,&allowed))
                throw ConfigError("CPU is offline or not allowed");
            CPU_ZERO(&single);
            CPU_SET(cpu,&single);
            if(sched_setaffinity(0,sizeof(single),&single))throw ConfigError("cannot set CPU affinity");
            return 0;
        }
        if(argc==2&&std::string_view(argv[1])=="--crash")intentional_crash();
        if(argc<2||std::string_view(argv[1])=="--help"){
            std::cout<<"Usage: archlab CONFIG [--seconds N] [--wait spin|poll] [--transport udp|l2|l2-bypass]\n"
                     <<"                      [--cpu N] [--check] [--suite | --compare]\n"
                     <<"       Use whole seconds. 0 runs until Ctrl+C on the sender (single trial).\n"
                     <<"       archlab --probe-port NAME | --check-cpu N\n"
                     <<"       archlab --crash (deliberate abort for GDB)\n";
            return argc<2?1:0;
        }
        auto c=read_config(argv[1]);
        bool check=false,suite=false,compare=false,explicit_transport=false,seconds=false;
        int cpu=-1;
        for(int i=2;i<argc;++i){
            std::string_view key(argv[i]);
            if(key=="--check"){check=true;continue;}
            if(key=="--compare"){compare=true;continue;}
            if(key=="--suite"){suite=true;continue;}
            if(i+1>=argc)throw ConfigError("missing CLI argument");
            std::string_view value(argv[++i]);
            if(key=="--seconds"){
                c.duration_s=parse_seconds(value);
                seconds=true;
            }else if(key=="--wait"){
                if(value=="spin")c.wait_mode=WaitMode::Spin;
                else if(value=="poll")c.wait_mode=WaitMode::Poll;
                else throw ConfigError("--wait spin or poll");
            }else if(key=="--transport"){
                c.transport=parse_transport(value);
                explicit_transport=true;
            }else if(key=="--cpu"){
                cpu=integer(value,0,CPU_SETSIZE-1,"invalid --cpu");
            }else throw ConfigError("unknown CLI option: "+std::string(key));
        }
        if(c.multicast_loop && (c.transport!=Transport::Udp || suite))
            throw ConfigError("loopback supports UDP only");
        if(c.auto_pair && (suite || explicit_transport))throw ConfigError("automatic setup uses L2 only");
        if(!c.link_macs.empty() && (c.transport==Transport::Udp || suite))
            throw ConfigError("configured L2 MACs cannot be used with UDP or a suite");
        if(c.summary_only && suite)throw ConfigError("suite requires CSV logging");
        if(compare){
            if(!seconds)c.duration_s=10;
            if(!c.auto_pair || c.compact_ack || suite || !c.duration_s)
                throw ConfigError("--compare requires automatic L2 pairing, no --suite or compact_ack override and positive seconds");
        }
        if(suite){
            if(!seconds)c.duration_s=10;
            if(cpu<0 || explicit_transport || !c.duration_s || c.clock_mode!=ClockMode::AckBound)
                throw ConfigError("--suite requires --cpu N, no --transport, positive seconds and clock_mode=ack");
        }
        if(check){
            std::cout<<"Config OK: node="<<c.node_id<<" role="<<(c.role==Role::Sender?"sender":"receiver")
                     <<" local="<<c.local_ip<<" frame="<<FRAME_BYTES
                     <<" duration="<<(c.auto_pair && c.role==Role::Receiver ? "from-PC1" : duration_label(c.duration_s))
                     <<" transport="<<(suite?"comparison":transport_name(c.transport))<<'\n';
            return 0;
        }
        install_signal_handlers();
        return start(c,cpu,suite,compare);
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<'\n';return 2;}
}
