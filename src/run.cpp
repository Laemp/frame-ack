#include "summary.hpp"
#include "archlab.hpp"
#include "join.hpp"
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <type_traits>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <sys/resource.h>
#include <sched.h>

namespace archlab {
namespace {
constexpr std::uint64_t MS=1000000, SECOND=1000000000ULL;
struct Usage {
    rusage before{};
    int start_cpu{-1};
    void start() {
        start_cpu=sched_getcpu();
        if(getrusage(RUSAGE_THREAD,&before))throw std::runtime_error("getrusage start");
    }
    void print(const char* role) const {
        rusage after{};
        if(getrusage(RUSAGE_THREAD,&after))return;
        std::cout<<role<<" CPU start="<<start_cpu<<" end="<<sched_getcpu()
                 <<" minflt="<<after.ru_minflt-before.ru_minflt
                 <<" majflt="<<after.ru_majflt-before.ru_majflt
                 <<" voluntary="<<after.ru_nvcsw-before.ru_nvcsw
                 <<" involuntary="<<after.ru_nivcsw-before.ru_nivcsw<<std::endl;
    }
};
struct Round {
    std::uint64_t seq{}, started{}, common_started{}, submitted{};
    bool sent=false;
    std::string error;
    std::array<Slot,2> slots{};
    std::size_t n{};
    bool complete()const {if(!sent)return false;for(std::size_t i=0;i<n;++i)if(!slots[i].present)return false;return true;}
};
struct Counters {std::uint64_t duplicate_acks=0,foreign_acks=0,invalid_acks=0;};
struct Record {
    std::uint64_t seq{}, t0{}, ack_time{}, t0_common{}, done_common{}, counter{}, done_raw{}, submitted{};
    std::uint32_t node{}, app_ns{};
    bool present{};
};
// The main launcher uses fixed histograms. For optional full CSV logging,
// keep a fixed staging area and spool long traces in blocks rather than
// allocating duration * line_rate bytes before the run. File I/O in this
// legacy mode can affect timing. The temporary file is closed on all exits.
class DetailedRecords {
    static_assert(std::is_trivially_copyable_v<Record>);
    static constexpr std::size_t block=524288;
    struct Close { void operator()(FILE* fp) const { std::fclose(fp); } };
    std::unique_ptr<FILE,Close> tmp;
    std::vector<Record> data;
    std::uint64_t total=0;
public:
    explicit DetailedRecords(bool active){if(active)data.reserve(block);}
    void push_back(const Record& r){
        if(data.size()==block){
            if(!tmp)tmp.reset(std::tmpfile());
            if(!tmp || std::fwrite(data.data(),sizeof(Record),block,tmp.get())!=block)
                throw std::runtime_error("cannot write temporary CSV data");
            data.clear();
        }
        data.push_back(r);
        ++total;
    }
    std::uint64_t size() const {return total;}
    template<class Fn> void each(Fn fn){
        if(tmp){
            if(std::fseek(tmp.get(),0,SEEK_SET))throw std::runtime_error("cannot rewind temporary CSV data");
            std::vector<Record> page(4096);
            for(std::uint64_t left=total-data.size();left;){
                const auto count=std::min<std::uint64_t>(left,page.size());
                if(std::fread(page.data(),sizeof(Record),count,tmp.get())!=count)
                    throw std::runtime_error("cannot read temporary CSV data");
                for(std::size_t i=0;i<count;++i)fn(page[i]);
                left-=count;
            }
        }
        for(const auto& r:data)fn(r);
    }
};
Round execute_round(SenderTransport& transport,DataView packet,Barrier& barrier,const Config& c,Kind kind,std::uint64_t run,std::uint64_t seq,Counters& counts,std::uint64_t measured_start=0){
    Round r;r.seq=seq;
    barrier.reset(run,seq,kind);
    r.n=barrier.slots().size();
    try {
        update_data(packet,{kind,run,seq,0});
        r.started=monotonic_ns();
        // Compare elapsed whole seconds without overflowing start + seconds * 1e9.
        if(kind==Kind::Data && c.duration_s && (r.started-measured_start)/SECOND>=c.duration_s)return r;
        if(c.clock_mode==ClockMode::CommonRealtime){r.common_started=common_ns();set_tx_common(packet,r.common_started);}
        transport.send(packet);r.sent=true;
        if(!c.summary_only)r.submitted=monotonic_ns();
        const auto deadline=r.started+std::uint64_t(c.ack_timeout_ms)*MS;
        while(!barrier.complete()&&!interrupted()){
            auto d=transport.receive(deadline,c.wait_mode);if(!d)break;
            const auto a=c.compact_ack?parse_compact_ack(d->view()):parse_ack(d->view());
            if(!a){++counts.invalid_acks;continue;}
            switch(barrier.add(*a,d->source_address,d->received_ns)){
                case AckDecision::Accepted:break;
                case AckDecision::Duplicate:++counts.duplicate_acks;break;
                case AckDecision::ForeignOrStale:++counts.foreign_acks;break;
            }
        }
    } catch(const std::exception& e) {r.error=e.what();}
    std::copy(barrier.slots().begin(),barrier.slots().end(),r.slots.begin());
    return r;
}
bool valid_count(const Round& r,std::uint64_t expected){
    if(!r.error.empty()||!r.complete())return false;
    for(std::size_t i=0;i<r.n;++i){const auto& a=r.slots[i].ack;
        if(a.processed!=expected || a.duplicates!=0 || a.errors!=0 || (a.kind!=Kind::End && a.done_raw_ns==0))return false;
    }
    return true;
}
const char* proof_name(TimingProof p){switch(p){case TimingProof::Confirmed:return "CONFIRMED";case TimingProof::Violation:return "VIOLATION";case TimingProof::Unconfirmed:return "UNCONFIRMED";}return "UNCONFIRMED";}
std::string json_string(std::string_view s){
    std::ostringstream o;o<<'"';for(unsigned char c:s){if(c=='"'||c=='\\')o<<'\\'<<static_cast<char>(c);else if(c<32||c>=127)o<<"\\u00"<<std::hex<<std::setw(2)<<std::setfill('0')<<static_cast<int>(c)<<std::dec;else o<<static_cast<char>(c);}o<<'"';return o.str();
}
void checked_stream(std::ofstream& out,const std::filesystem::path& p){out.flush();if(!out)throw std::runtime_error("cannot write "+p.string());out.close();if(!out)throw std::runtime_error("cannot close "+p.string());}
}
int run_receiver(const Config& input){
    auto c=input;
    const auto session=join::prepare(c);
    ReceiverTransport transport(c);
    join::ready(c,session); // data socket and multicast group are armed before READY
    const auto sender=ipv4(c.sender_ip);
    std::uint64_t run=0,next_seq=1,duplicates=0,errors=0,warmups=0,data_count=0;
    std::uint64_t last_done=0,last_done_raw=0;
    std::atomic<std::uint64_t> processed{0}; // observable computation, not optimized away
    auto deadline=monotonic_ns()+std::uint64_t(c.startup_timeout_ms)*MS;
    bool ended=false;
    Usage usage;usage.start();
    if(c.auto_pair)std::cout<<"ACK size "<<(c.compact_ack?64:118)<<" bytes including FCS"<<std::endl;
    if(c.auto_pair)std::cout<<"Lab addresses are protocol labels. No IP assignment is needed."<<std::endl;
    std::cout<<"READY node="<<c.node_id<<" local="<<c.local_ip<<" transport="<<transport_name(c.transport)<<" channel="<<c.group<<":"<<c.data_port<<std::endl;
    while(!interrupted()){
        auto d=transport.receive(deadline,run?c.wait_mode:WaitMode::Poll);
        if(!d)break;
        if(d->source_address!=sender)continue;
        auto h=parse_data(d->view());
        if(!h){++errors;continue;}
        if(run==0){if((session.id && h->run!=session.id) || h->kind==Kind::End||h->seq!=1)continue;run=h->run;}
        if(h->run!=run)continue;
        deadline=d->received_ns+std::uint64_t(c.idle_timeout_ms)*MS;
        if(h->kind==Kind::End){
            if(h->seq!=next_seq)++errors;
            transport.reply({Kind::End,c.node_id,run,h->seq,0,processed.load(),duplicates,errors},c.compact_ack);
            ended=true;break;
        }
        if(h->seq<next_seq){
            ++duplicates;
            // Do not recompute a repeated data packet. Only re-ack the last completed sequence.
            if(h->seq+1==next_seq)transport.reply({h->kind,c.node_id,run,h->seq,last_done,processed.load(),duplicates,errors,last_done_raw},c.compact_ack);
            continue;
        }
        if(h->seq!=next_seq){++errors;continue;}
        if(h->kind==Kind::Warmup && data_count>0){++errors;continue;}
        const auto result=processed.fetch_add(1,std::memory_order_relaxed)+1;
        std::atomic_signal_fence(std::memory_order_seq_cst);
        // The timestamp and ACK follow the observable computation above.
        last_done_raw=monotonic_ns();
        last_done=c.clock_mode==ClockMode::CommonRealtime?common_ns():0;
        const auto app_ns=last_done_raw-d->received_ns;
        if(app_ns>std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("RX processing took over 4.29 s");
        transport.reply({h->kind,c.node_id,run,h->seq,last_done,result,duplicates,errors,last_done_raw,
                                     static_cast<std::uint32_t>(app_ns)},c.compact_ack);
        ++next_seq;
        if(h->kind==Kind::Data)++data_count;else ++warmups;
    }
    usage.print("receiver (includes startup wait and warmup)");
    std::cout<<"RECEIVER node="<<c.node_id<<" run="<<run<<" warmup="<<warmups<<" data_processed="<<data_count
             <<" duplicates="<<duplicates<<" errors="<<errors<<" end="<<(ended?"yes":"no")<<std::endl;
    return ended&&duplicates==0&&errors==0?0:2;
}

int run_sender(const Config& input,std::string* output_csv,TrialResult* report){
    auto c=input;
    const auto session=join::prepare(c);
    const auto run=session.id?session.id:new_run_id();
    std::filesystem::create_directories(c.output_dir);
    const auto base=c.output_dir/("run_"+std::to_string(run));
    if(c.summary_only&&c.clock_mode!=ClockMode::AckBound)throw std::runtime_error("summary requires ACK clock");
    auto csv_path=base;csv_path+=c.summary_only?".hist.csv":".csv"; auto meta_path=base;meta_path+=".json";
    SenderTransport transport(c);Barrier barrier(c.peers);Counters counts;
    auto storage=make_data({Kind::Data,run,1,0});
    auto packet=transport.stage(storage);
    DetailedRecords records(!c.summary_only);
    std::array<Summary,2> node_stats{};
    Summary worst;
    // Check output files before sending anything; transport and log allocation have succeeded.
    if(std::filesystem::exists(csv_path)||std::filesystem::exists(meta_path))throw std::runtime_error("run output already exists");
    std::ofstream csv(csv_path),meta(meta_path);if(!csv||!meta)throw std::runtime_error("cannot open results files");
    std::uint64_t seq=0,warmup_sent=0,warmup_completed=0,sent=0,completed=0,start=0,end=0;
    std::string reason="ok";bool duration_completed=false;
    bool end_confirmed=false;
    std::uint64_t receiver_duplicates=0,receiver_errors=0,end_acks=0;
    std::cout<<"RUN "<<run<<" peers="<<c.peers.size()<<" duration="<<duration_label(c.duration_s)<<" warmup="<<c.warmup_rounds
             <<" transport="<<transport_name(c.transport)<<" ack_bytes="<<(c.compact_ack?64:118)<<" wait="<<(c.wait_mode==WaitMode::Spin?"spin":"poll")<<" clock="<<(c.clock_mode==ClockMode::AckBound?"ack":"common")<<std::endl;
    try{
        for(std::uint32_t i=0;i<c.warmup_rounds&&!interrupted();++i){
            auto r=execute_round(transport,packet,barrier,c,Kind::Warmup,run,seq+1,counts);if(r.sent){++warmup_sent;++seq;}
            if(!r.error.empty()){reason="warmup_network_error: "+r.error;break;}
            if(!valid_count(r,seq)){reason=r.complete()?"warmup_receiver_error":"warmup_ack_timeout";break;}++warmup_completed;
        }
        if(interrupted())reason="interrupted";
        if(reason=="ok"){
            if(!c.duration_s)enable_manual_stop(true);
            std::cout<<"MEASURING "<<(c.summary_only?"(no per-packet console or disk output)":
                     "(detailed CSV mode, long traces may use temporary storage)")
                     <<(c.duration_s?"":" | Press Ctrl+C once on PC1 to finish and save.")<<std::endl;
            Usage usage;usage.start();
            start=monotonic_ns();
            while(!interrupted() && (c.duration_s || !finish_requested())){
                auto r=execute_round(transport,packet,barrier,c,Kind::Data,run,seq+1,counts,start);
                if(!r.sent){if(!r.error.empty())reason="send_error: "+r.error;break;}
                ++sent;++seq;
                if(c.summary_only) {
                    std::uint64_t largest=0;
                    for(std::size_t i=0;i<r.n;++i) {
                        const auto& s=r.slots[i];
                        if(!s.present)continue;
                        if(s.received_ns<r.started)throw std::runtime_error("invalid time order");
                        const auto ns=s.received_ns-r.started;
                        node_stats[i].add(ns,r.seq,c.local_margin_ns);
                        largest=std::max(largest,ns);
                    }
                    if(r.complete())worst.add(largest,r.seq,c.local_margin_ns);
                } else for(std::size_t i=0;i<r.n;++i){auto& s=r.slots[i];
                    records.push_back({r.seq,r.started,s.received_ns,r.common_started,s.present?s.ack.done_common_ns:0,s.present?s.ack.processed:0,s.present?s.ack.done_raw_ns:0,r.submitted,s.id,s.present?s.ack.app_ns:0,s.present});
                }
                if(!r.error.empty()){reason="receive_error: "+r.error;break;}
                if(!valid_count(r,seq)){reason=r.complete()?"receiver_count_or_error":"ack_timeout";break;}
                ++completed;
            }
            end=monotonic_ns();usage.print("sender");duration_completed=!interrupted() &&
                (c.duration_s ? (end-start)/SECOND>=c.duration_s : finish_requested()) &&
                reason=="ok" && sent>0 && sent==completed;
            if(interrupted())reason="interrupted";
        }
    }catch(const std::exception& e){reason=std::string("network_error: ")+e.what();if(start&&!end)end=monotonic_ns();}
    // End is an explicit, unmeasured control exchange. It reports the receiver's final
    // counters, including any duplicates observed after the last regular ACK.
    if(seq&&!interrupted())try{
        auto r=execute_round(transport,packet,barrier,c,Kind::End,run,seq+1,counts);
        end_confirmed=r.complete()&&r.error.empty();
        if(!r.error.empty()&&reason=="ok")reason="end_network_error: "+r.error;
        for(std::size_t i=0;i<r.n;++i){const auto& s=r.slots[i];if(!s.present)continue;++end_acks;
            receiver_duplicates+=s.ack.duplicates;receiver_errors+=s.ack.errors;
            if(s.ack.processed!=warmup_sent+sent||s.ack.duplicates||s.ack.errors)end_confirmed=false;
        }
    }catch(const std::exception& e){if(reason=="ok")reason=std::string("end_error: ")+e.what();}
    enable_manual_stop(false);
    if(!end_confirmed&&reason=="ok")reason="end_ack_or_receiver_count";
    if(!c.summary_only)csv<<"run_id,seq,node_id,t0_raw_ns,ack_raw_ns,upper_ns,t0_common_ns,done_common_ns,one_way_ns,processed,status,timing_proof,done_receiver_raw_ns,tx_return_raw_ns,rx_app_ns\n";
    std::uint64_t ack_count=0,missing=0,over_upper=0,over_direct=0,confirmed=0,violations=0,unconfirmed=0,max_upper=0;
    if(c.summary_only){
        csv<<"run_id,node_id,count,confirmed,over_100us,peak_ns,peak_seq,b25,b50,b75,b100,b125,b150,b200,b300,b500,b1000,above1000\n";
        for(std::size_t i=0;i<c.peers.size();++i) {
            const auto& s=node_stats[i];
            s.save(csv,run,c.peers[i].id);
            ack_count+=s.n;confirmed+=s.confirmed;over_upper+=s.over;
            max_upper=std::max(max_upper,s.peak);
        }
        missing=sent*c.peers.size()-ack_count;
        unconfirmed=ack_count-confirmed;
        worst.save(csv,run,0);
    }
    std::size_t column=0, received=0;
    std::uint64_t row_peak=0;
    records.each([&](const Record& r){
        const auto pos=column++;
        if(column==c.peers.size())column=0;
        if(!pos){row_peak=0;received=0;}
        if(r.present && r.ack_time>=r.t0){
            const auto ns=r.ack_time-r.t0;
            node_stats[pos].add(ns,r.seq,c.local_margin_ns);
            row_peak=std::max(row_peak,ns);
            if(++received==c.peers.size())worst.add(row_peak,r.seq,c.local_margin_ns);
        }
        csv<<run<<','<<r.seq<<','<<r.node<<','<<r.t0<<',';
        if(!r.present){++missing;csv<<",,"<<r.t0_common<<",,,0,MISSING,UNCONFIRMED,,"<<r.submitted<<",\n";return;}
        ++ack_count;
        if(r.ack_time<r.t0)throw std::runtime_error("local monotonic clock order invalid");
        const auto u=r.ack_time-r.t0;max_upper=std::max(max_upper,u);if(u>LIMIT_NS)++over_upper;
        const auto t=evaluate_timing(u,r.t0_common,r.done_common,c);
        if(t.one_way_ns&&*t.one_way_ns>LIMIT_NS)++over_direct;
        switch(t.proof){case TimingProof::Confirmed:++confirmed;break;case TimingProof::Violation:++violations;break;case TimingProof::Unconfirmed:++unconfirmed;break;}
        csv<<r.ack_time<<','<<u<<','<<r.t0_common<<','<<r.done_common<<',';
        if(t.one_way_ns)csv<<*t.one_way_ns;
        csv<<','<<r.counter<<",ACK,"<<proof_name(t.proof)<<','<<r.done_raw<<','<<r.submitted<<','<<r.app_ns<<'\n';
    });
    const bool protocol_ok=duration_completed&&end_confirmed&&missing==0&&(c.summary_only?worst.n==sent:records.size()==sent*c.peers.size())&&counts.duplicate_acks==0&&counts.invalid_acks==0&&counts.foreign_acks==0&&receiver_duplicates==0&&receiver_errors==0;
    std::string result;
    if(!protocol_ok){result="FAIL_PROTOCOL_OR_INCOMPLETE";if(reason=="ok")reason="unexpected_ack_or_record_inconsistency";}
    else if(violations>0)result="FAIL_LATENCY";
    else if(unconfirmed==0&&confirmed==ack_count&&ack_count>0)result="PASS_BOUND";
    else result="NOT_CONFIRMED";
    const auto elapsed=end>start&&start?end-start:0;
    const double rate=elapsed?double(sent)*double(SECOND)/double(elapsed):0.0;
    checked_stream(csv,csv_path);
    meta<<"{\n  \"site\": "<<json_string(c.site)
        <<",\n  \"auto_pair\": "<<(c.auto_pair?"true":"false")
        <<",\n  \"explicit_macs\": "<<(c.link_macs.empty()?"false":"true")
        <<",\n  \"summary_only\": "<<(c.summary_only?"true":"false")
        <<",\n  \"transport\": "<<json_string(transport_name(c.transport))
        <<",\n  \"ack_frame_bytes\": "<<(c.compact_ack?64:118)<<",\n  \"comparison_step\": "<<c.comparison_step<<",\n  \"app_bytes\": "<<UDP_BYTES
        <<",\n  \"protocol_version\": "<<static_cast<unsigned>(PROTOCOL_VERSION)<<",\n  \"receiver_clock\": \"CLOCK_MONOTONIC_RAW\",\n  \"run_id\": "<<run<<",\n  \"local_ip\": "<<json_string(c.local_ip)<<",\n  \"group\": "<<json_string(c.group)<<",\n  \"interface\": "<<json_string(c.interface)<<",\n  \"expected_peers\": [";
    for(std::size_t i=0;i<c.peers.size();++i){if(i)meta<<',';meta<<"{\"id\":"<<c.peers[i].id<<",\"ip\":"<<json_string(c.peers[i].ip)<<"}";}
    meta<<"],\n  \"frame_bytes\": "<<FRAME_BYTES<<",\n  \"udp_payload_bytes\": "<<(c.transport==Transport::Udp?std::to_string(UDP_BYTES):"null")<<",\n  \"limit_ns\": "<<LIMIT_NS
        <<",\n  \"clock_mode\": "<<json_string(c.clock_mode==ClockMode::AckBound?"ack":"common")
        <<",\n  \"wait_mode\": "<<json_string(c.wait_mode==WaitMode::Spin?"spin":"poll")
        <<",\n  \"clock_error_ns\": "<<c.clock_error_ns<<",\n  \"local_margin_ns\": "<<c.local_margin_ns
        <<",\n  \"duration_s\": "<<c.duration_s<<",\n  \"manual_stop\": "<<(!c.duration_s&&finish_requested()?"true":"false")<<",\n  \"warmup_sent\": "<<warmup_sent<<",\n  \"warmup_completed\": "<<warmup_completed
        <<",\n  \"data_port\": "<<c.data_port<<",\n  \"ack_port\": "<<c.ack_port<<",\n  \"ack_timeout_ms\": "<<c.ack_timeout_ms
        <<",\n  \"multicast_loop\": "<<(c.multicast_loop?"true":"false")<<",\n  \"elapsed_ns\": "<<elapsed
        <<",\n  \"cycles_sent\": "<<sent<<",\n  \"cycles_completed\": "<<completed<<",\n  \"ack_count\": "<<ack_count
        <<",\n  \"missing_acks\": "<<missing<<",\n  \"duplicate_acks\": "<<counts.duplicate_acks<<",\n  \"foreign_or_stale_acks\": "<<counts.foreign_acks
        <<",\n  \"invalid_acks\": "<<counts.invalid_acks<<",\n  \"end_acks\": "<<end_acks<<",\n  \"receiver_duplicates\": "<<receiver_duplicates
        <<",\n  \"receiver_errors\": "<<receiver_errors<<",\n  \"over_upper_limit\": "<<over_upper<<",\n  \"over_direct_limit\": "<<over_direct
        <<",\n  \"confirmed\": "<<confirmed<<",\n  \"definite_violations\": "<<violations<<",\n  \"unconfirmed\": "<<unconfirmed
        <<",\n  \"cycle_p50_us_ceil\": "<<(c.summary_only?json_string(worst.quantile(500)):"null")
        <<",\n  \"cycle_p99_us_ceil\": "<<(c.summary_only?json_string(worst.quantile(990)):"null")
        <<",\n  \"cycle_p999_us_ceil\": "<<(c.summary_only?json_string(worst.quantile(999)):"null")
        <<",\n  \"max_upper_ns\": "<<max_upper<<",\n  \"rate_packets_per_s\": "<<std::fixed<<std::setprecision(2)<<rate
        <<",\n  \"duration_completed\": "<<(duration_completed?"true":"false")<<",\n  \"end_confirmed\": "<<(end_confirmed?"true":"false")
        <<",\n  \"result\": "<<json_string(result)<<",\n  \"reason\": "<<json_string(reason)<<"\n}\n";
    checked_stream(meta,meta_path);
    if(c.summary_only) {
        if(report)*report={sent,worst.confirmed,worst.peak,worst.over,missing,worst.quantile(500),worst.quantile(990),worst.quantile(999),rate};
        save_graph(base,c,node_stats,worst,{run,elapsed,sent,completed,ack_count,missing,end_acks,result});
        std::cout<<"Last ACK per cycle (us, rounded up to 0.1)   P50 "<<worst.quantile(500)
                 <<"   P99 "<<worst.quantile(990)<<"   P99.9 "<<worst.quantile(999)
                 <<"   ACK frame "<<(c.compact_ack?64:118)<<" B"<<std::endl;
        std::cout<<"CYCLES confirmed="<<worst.confirmed<<" / "<<sent<<"   SVG "<<base.string()<<".svg"<<std::endl;
    }
    print_histogram(std::cout,c,node_stats,worst);
    if(output_csv)*output_csv=csv_path.string();
    std::cout<<"RESULT "<<result<<" reason="<<reason<<"\n"
             <<"duration="<<std::fixed<<std::setprecision(3)<<double(elapsed)/double(SECOND)<<"s sent="<<sent<<" completed="<<completed
             <<" missing_ack="<<missing<<" end_ack="<<end_acks<<" rate="<<std::setprecision(1)<<rate<<" packets/s\n"
             <<"max ACK upper bound="<<std::setprecision(3)<<double(max_upper)/1000.0<<" us; over 100us (ACK bound)="<<over_upper
             <<"; definite one-way violations="<<violations<<"; not proven="<<unconfirmed<<"\n"
             <<"CSV "<<csv_path.string()<<"\nMETA "<<meta_path.string()<<std::endl;
    if(c.site=="home")std::cout<<"HOME REHEARSAL: two hosts, three roles. Not three physical computers.\n";
    if(!c.duration_s)
        std::cout<<"MANUAL RUN | Diagnostic only. The standard three-PC test is 300 s.\n";
    else if(c.multicast_loop||c.site=="home"||c.peers.size()!=2||c.duration_s<LAB_DURATION_S)
        std::cout<<"INTERMEDIATE RUN: not final three-PC acceptance.\n";
    else if(c.duration_s>LAB_DURATION_S)
        std::cout<<"EXTENDED RUN | "<<c.duration_s<<" s | The standard three-PC test is 300 s.\n";
    return result=="PASS_BOUND"?0:(result=="NOT_CONFIRMED"?3:2);
}
[[gnu::noinline,noreturn]] void intentional_crash(){std::abort();}
} // namespace archlab
