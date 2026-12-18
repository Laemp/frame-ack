#include "archlab.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <charconv>
#include <fstream>
#include <map>
#include <set>

namespace archlab {
namespace {
constexpr std::size_t MAX_CONFIG = 65536;
std::string_view trim(std::string_view s) {
    const auto first=s.find_first_not_of(" \t\r");
    if(first==s.npos) return {};
    return s.substr(first,s.find_last_not_of(" \t\r")-first+1);
}
[[noreturn]] void bad(std::string_view k, std::string_view why) {
    throw ConfigError(std::string(k)+": "+std::string(why));
}
std::uint64_t number(std::string_view key,std::string_view value,std::uint64_t lo,std::uint64_t hi) {
    std::uint64_t n=0;
    const auto [ptr,ec]=std::from_chars(value.data(),value.data()+value.size(),n);
    if(ec!=std::errc{} || ptr!=value.data()+value.size() || n<lo || n>hi)
        bad(key,"integer outside permitted range");
    return n;
}
bool boolean(std::string_view key,std::string_view v) {
    if(v=="true" || v=="1") return true;
    if(v=="false" || v=="0") return false;
    bad(key,"use true or false");
}
bool unicast(std::uint32_t addr) {
    const auto a=ntohl(addr);
    return a!=0 && a!=0xffffffffU && (a>>24)<224 && (a>>24)!=0;
}
using Mac=std::array<std::uint8_t,6>;
std::vector<Mac> parse_macs(std::string_view input) {
    std::vector<Mac> result;
    for (;;) {
        if(input.size()<17 || result.size()==3) bad("link_macs","invalid count or size");
        Mac m{};
        for(unsigned i=0;i<6;i++) {
            const char* ptr=input.data()+3*i;
            const auto [end,ec]=std::from_chars(ptr,ptr+2,m[i],16);
            if(ec!=std::errc{} || end!=ptr+2 || (i<5 && ptr[2]!=':'))
                bad("link_macs","use six hexadecimal octets");
        }
        if(m==Mac{} || (m[0]&1) || std::find(result.begin(),result.end(),m)!=result.end())
            bad("link_macs","expected distinct unicast addresses");
        result.push_back(m);
        if(input.size()==17)break;
        if(input[17]!=',')bad("link_macs","comma required");
        input.remove_prefix(18);
    }
    return result;
}
std::vector<Peer> peers_from(std::string_view s) {
    std::vector<Peer> result;
    std::set<std::uint32_t> ids, addresses;
    while(!s.empty()) {
        const auto comma=s.find(',');
        auto v=trim(s.substr(0,comma));
        const auto at=v.find('@');
        if(at==v.npos || at==0 || at+1==v.size()) bad("expected","use id@IPv4[,id@IPv4]");
        const auto id=static_cast<std::uint32_t>(number("expected node_id",trim(v.substr(0,at)),2,65535));
        std::string ip(trim(v.substr(at+1)));
        const auto addr=ipv4(ip);
        if(!unicast(addr) || !ids.insert(id).second || !addresses.insert(addr).second)
            bad("expected","duplicate or invalid peer");
        result.push_back({id,std::move(ip)});
        if(result.size()>2) bad("expected","only one or two receivers in this lab");
        if(comma==s.npos) break;
        s=s.substr(comma+1);
        if(trim(s).empty()) bad("expected","trailing comma");
    }
    return result;
}
}
std::uint32_t ipv4(std::string_view text) {
    if(text.empty() || text.size()>15 || text.find('\0')!=text.npos) bad("IPv4","invalid address");
    in_addr addr{};
    std::string s(text);
    if(inet_pton(AF_INET,s.c_str(),&addr)!=1) bad("IPv4",s);
    return addr.s_addr;
}
const char* transport_name(Transport t) {
    switch (t) {
    case Transport::Udp: return "udp";
    case Transport::Ethernet: return "l2";
    case Transport::EthernetBypass: return "l2-bypass";
    }
    throw ConfigError("unknown transport");
}
Transport parse_transport(std::string_view t) {
    if (t=="udp") return Transport::Udp;
    if (t=="l2") return Transport::Ethernet;
    if (t=="l2-bypass") return Transport::EthernetBypass;
    bad("transport", "use udp, l2 or l2-bypass");
}
std::uint64_t parse_seconds(std::string_view text){
    return number("duration_s",text,0,UINT64_MAX);
}
Config parse_config(std::string_view bytes) {
    if(bytes.empty() || bytes.size()>MAX_CONFIG) bad("config","empty or larger than 64 KiB");
    for(unsigned char c:bytes) if((c<32 && c!='\n' && c!='\r' && c!='\t') || c==127)
        bad("config","unexpected control character");
    std::map<std::string,std::string,std::less<>> kv;
    constexpr std::array allowed={"transport","role","node_id","local_ip","sender_ip","interface","group","data_port","ack_port","expected","duration_s","warmup_rounds","ack_timeout_ms","idle_timeout_ms","startup_timeout_ms","wait_mode","clock_mode","clock_error_ns","local_margin_ns","multicast_loop","output_dir","frame_bytes","limit_us","link_macs","site","summary_only","auto_pair","compact_ack"};
    while(!bytes.empty()) {
        auto nl=bytes.find('\n');
        auto line=trim(bytes.substr(0,nl));
        bytes=nl==bytes.npos?std::string_view{}:bytes.substr(nl+1);
        if(line.empty() || line.front()=='#') continue;
        if(line.size()>4096) bad("config","line too long");
        const auto at=line.find('=');
        if(at==line.npos) bad("config","expected key=value");
        const auto key=trim(line.substr(0,at));
        const auto val=trim(line.substr(at+1));
        if(std::find(allowed.begin(),allowed.end(),key)==allowed.end()) bad(key,"unknown key");
        if(val.empty() || !kv.emplace(std::string(key),std::string(val)).second) bad(key,"empty or duplicate value");
    }
    auto get=[&](std::string_view k,std::string_view def={}) -> std::string_view {
        auto it=kv.find(k); return it==kv.end()?def:std::string_view(it->second);
    };
    auto req=[&](std::string_view k) -> std::string_view {
        auto v=get(k); if(v.empty()) bad(k,"required"); return v;
    };
    auto u=[&](std::string_view k,std::uint64_t lo,std::uint64_t hi,std::string_view def) {
        return number(k,get(k,def),lo,hi);
    };
    Config c;
    const auto role=req("role");
    if(role=="sender") c.role=Role::Sender;
    else if(role=="receiver") c.role=Role::Receiver;
    else bad("role","use sender or receiver");
    c.node_id=static_cast<std::uint32_t>(number("node_id",req("node_id"),1,65535));
    c.local_ip=req("local_ip"); c.sender_ip=req("sender_ip");
    c.interface=get("interface","auto"); c.group=get("group","239.255.77.77");
    const auto local=ipv4(c.local_ip), sender=ipv4(c.sender_ip), group=ntohl(ipv4(c.group));
    if(!unicast(local)||!unicast(sender)) bad("local_ip/sender_ip","unicast address required");
    if((group&0xf0000000U)!=0xe0000000U || (group&0xffffff00U)==0xe0000000U)
        bad("group","require IPv4 multicast outside 224.0.0.0/24");
    if(c.interface.empty() || c.interface.size()>15 || c.interface.find_first_of(" \t/")!=std::string::npos)
        bad("interface","invalid Linux interface name");
    c.data_port=static_cast<std::uint16_t>(u("data_port",1024,65535,"55001"));
    c.ack_port=static_cast<std::uint16_t>(u("ack_port",1024,65535,"55002"));
    if(c.data_port==c.ack_port) bad("ports","data and ACK ports must differ");
    if(c.role==Role::Sender) {
        if(c.node_id!=SENDER_ID || local!=sender) bad("sender","node_id=1 and local_ip=sender_ip required");
        c.peers=peers_from(req("expected"));
        if(c.peers.empty()) bad("expected","at least one receiver required");
        for(const auto& p:c.peers) if(ipv4(p.ip)==local) bad("expected","receiver IP equals sender IP");
    } else {
        if(c.node_id==SENDER_ID || local==sender) bad("receiver","different node_id and IP from sender required");
        if(kv.contains("expected")) bad("expected","only for sender");
    }
    c.duration_s=parse_seconds(get("duration_s","300"));
    c.warmup_rounds=static_cast<std::uint32_t>(u("warmup_rounds",0,10000,"100"));
    c.ack_timeout_ms=static_cast<std::uint32_t>(u("ack_timeout_ms",10,30000,"1000"));
    c.idle_timeout_ms=static_cast<std::uint32_t>(u("idle_timeout_ms",10,120000,"5000"));
    c.startup_timeout_ms=static_cast<std::uint32_t>(u("startup_timeout_ms",1000,600000,"120000"));
    if(c.idle_timeout_ms<=c.ack_timeout_ms) bad("idle_timeout_ms","must exceed ACK timeout");
    const auto w=get("wait_mode","spin");
    if(w=="spin") c.wait_mode=WaitMode::Spin; else if(w=="poll") c.wait_mode=WaitMode::Poll; else bad("wait_mode","use spin or poll");
    const auto t=get("clock_mode","ack");
    if(t=="ack") c.clock_mode=ClockMode::AckBound;
    else if(t=="common") c.clock_mode=ClockMode::CommonRealtime;
    else bad("clock_mode","use ack or common");
    c.clock_error_ns=u("clock_error_ns",0,1000000000,"0");
    if(c.clock_mode==ClockMode::CommonRealtime && c.clock_error_ns==0) bad("clock_error_ns","common mode requires externally verified nonzero error bound");
    if(c.clock_mode==ClockMode::AckBound && c.clock_error_ns!=0) bad("clock_error_ns","set 0 for ACK-only mode");
    c.local_margin_ns=u("local_margin_ns",0,LIMIT_NS,"1000");
    c.transport=parse_transport(get("transport","udp"));
    c.multicast_loop=boolean("multicast_loop",get("multicast_loop","false"));
    const bool local_loop=(ntohl(local)>>24)==127;
    if(local_loop && c.transport!=Transport::Udp) bad("transport","L2 requires Ethernet");
    if(local_loop && !c.multicast_loop) bad("multicast_loop","loopback test requires true");
    if(!local_loop && c.multicast_loop) bad("multicast_loop","must be false on physical lab");
    if(local_loop != ((ntohl(sender)>>24)==127)) bad("sender_ip","cannot mix loopback and physical IPs");
    for(const auto& p:c.peers) if(local_loop != ((ntohl(ipv4(p.ip))>>24)==127)) bad("expected","cannot mix loopback and physical IPs");
    c.site=get("site","unspecified");
    if(c.site!="unspecified" && c.site!="campus" && c.site!="home")
        bad("site","use campus, home or unspecified");
    c.summary_only=boolean("summary_only",get("summary_only","false"));
    if(c.summary_only && c.clock_mode!=ClockMode::AckBound)
        bad("summary_only","requires ACK mode");
    if(kv.contains("link_macs")){
        c.link_macs=parse_macs(req("link_macs"));
        if(c.transport==Transport::Udp || c.interface=="auto" ||
           c.link_macs.size()!=(c.role==Role::Sender?1+c.peers.size():2))
            bad("link_macs","set an L2 interface and one MAC per local and remote node");
    }
    if(c.site!="unspecified" && (c.link_macs.empty() || (c.role==Role::Sender &&
        (c.peers.size()!=2 || c.peers[0].id!=2 || c.peers[1].id!=3)) ||
        (c.role==Role::Receiver && c.node_id!=2 && c.node_id!=3)))
        bad("site","explicit MACs and three ordered lab roles required");
    c.auto_pair=boolean("auto_pair",get("auto_pair","false"));
    c.compact_ack=boolean("compact_ack",get("compact_ack","false"));
    if(c.compact_ack && (!c.auto_pair||c.role!=Role::Sender))
        bad("compact_ack","only auto-paired PC1 selects the ACK format");
    if(c.auto_pair){
        if(c.transport!=Transport::Ethernet || c.interface=="auto" || c.site!="unspecified" ||
           !c.link_macs.empty() || c.clock_mode!=ClockMode::AckBound || !c.summary_only || c.multicast_loop)
            bad("auto_pair","use named L2, ACK summary and no fixed site or MACs");
        if(c.role==Role::Sender) {
            if(c.peers.front().id!=2 || (c.peers.size()==2 && c.peers[1].id!=3))bad("expected","need PC2 or PC2 then PC3");
        } else if(c.node_id!=2 && c.node_id!=3)bad("node_id","expected 2 or 3");
    }
    c.output_dir=std::string(get("output_dir","results"));
    if(c.output_dir.empty()||c.output_dir.string().size()>512) bad("output_dir","invalid length");
    (void)u("frame_bytes",FRAME_BYTES,FRAME_BYTES,"2048");
    (void)u("limit_us",100,100,"100");
    return c;
}
Config read_config(const std::filesystem::path& path) {
    std::ifstream f(path,std::ios::binary);
    if(!f) throw ConfigError("cannot open "+path.string());
    std::string s(MAX_CONFIG+1,'\0');
    f.read(s.data(),static_cast<std::streamsize>(s.size()));
    if(f.bad()) throw ConfigError("cannot read "+path.string());
    s.resize(static_cast<std::size_t>(f.gcount()));
    return parse_config(s);
}
} // namespace archlab
