#include "summary.hpp"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace archlab {
namespace {
std::string number(std::uint64_t n){
    auto s=std::to_string(n);
    for(int j=int(s.size())-3;j>0;j-=3)s.insert(static_cast<std::size_t>(j),1,',');
    return s;
}
std::string decimal(double x,int prec=3){
    std::ostringstream s;
    s<<std::fixed<<std::setprecision(prec)<<x;
    return s.str();
}
}
// Emit one compact table after the last ACK, never inside a timed round.
// The per-node columns count all observed replies. The bars use complete cycles.
void print_histogram(std::ostream& out,const Config& c,const std::array<Summary,2>& stats,
                     const Summary& worst){
    std::ostringstream s;
    s<<"\nACK histogram (us) | right edge included | bars show last ACK per cycle\n";
    for(std::size_t i=0;i<c.peers.size();++i){
        const auto& p=stats[i];
        s<<"PC"<<c.peers[i].id<<" | P50 "<<p.quantile(500)<<" | P99 "<<p.quantile(990)
         <<" | max "<<(p.n?decimal(double(p.peak)/1000):"n/a")<<" us | >100 us "<<p.over<<'\n';
    }
    s<<std::setw(10)<<"Range";
    for(const auto& peer:c.peers)s<<std::setw(11)<<("PC"+std::to_string(peer.id));
    s<<std::setw(11)<<"Last ACK"<<std::setw(10)<<"Share"<<"  Distribution\n";
    for(std::size_t i=0;i<worst.bins.size();++i){
        std::string label;
        if(i==0)label="<=25";
        else if(i==Summary::edges.size())label=">1000";
        else label=std::to_string(Summary::edges[i-1])+"-"+std::to_string(Summary::edges[i]);
        s<<std::setw(10)<<label;
        for(std::size_t j=0;j<c.peers.size();++j)s<<std::setw(11)<<stats[j].bins[i];
        const auto k=worst.bins[i];
        const double pct=worst.n?100.*k/worst.n:0.;
        std::string share=worst.n?(k && pct<0.01?"<0.01%":decimal(pct,2)+"%"):"n/a";
        if(k<worst.n && pct>=99.995)share=">99.99%";
        const auto width=static_cast<unsigned>(pct*0.22+0.5);
        s<<std::setw(11)<<k<<std::setw(10)<<share<<"  "<<(k && !width?"+":std::string(width,'#'))<<"\n";
    }
    s<<"Complete cycles: "<<worst.n<<" | + marks a small nonzero share\n"
     <<"ACK time includes the return path. The proof uses the timing margin.\n\n";
    out<<s.str()<<std::flush;
}
// Only trusted labels and numeric fields are inserted into the SVG.
void save_graph(const std::filesystem::path& base,const Config& c,const std::array<Summary,2>& stats,
                const Summary& worst, const RunTotal& r){
    auto svg_path=base; svg_path+=".svg";
    auto tx=base; tx+=".summary.txt";
    std::ofstream g(svg_path),log(tx);
    if(!g||!log)throw std::runtime_error("cannot open report files");
    const bool two=c.peers.size()==2;
    const int h=two?1110:606;
    const std::string mode=c.multicast_loop?"Local UDP loopback test":
      (c.site=="home"?"Rehearsal on two computers":
       (two?"Two receivers":"One receiver"));
    const std::string title=std::string("ArchLab   /   ")+transport_name(c.transport)+"   /   DATA 2048 B   /   ACK "+
                            (c.compact_ack?"64":"118")+" B   /   "+decimal(double(r.elapsed)/1e9)+" s";
    const auto counts="Completed "+number(r.completed)+" of "+number(r.sent)+" cycles    |    ACKs "+
          number(r.acks)+"    |    Missing "+number(r.missing)+"    |    END "+number(r.ends)+"/"+number(c.peers.size());
    const auto detail="Confirmed within 100 us    "+number(worst.confirmed)+" of "+number(r.sent)+" cycles"+
         (r.sent?"    ("+decimal(100.*worst.confirmed/r.sent,3)+"%)":"")+
         "    |    Margin "+decimal(double(c.local_margin_ns)/1000)+" us";
    const std::string meaning="ACK time includes the return path. A late ACK alone cannot prove a late computation.";
    const auto label=!c.duration_s?"MANUAL STOP   /   DIAGNOSTIC":(c.multicast_loop||!two||c.site=="home"||c.duration_s<LAB_DURATION_S)?
            "DIAGNOSTIC":(c.duration_s>LAB_DURATION_S?"EXTENDED RUN":"300 S TEST   /   VERIFY THREE PHYSICAL PCS");
    g<<"<svg xmlns='http://www.w3.org/2000/svg' width='1240' height='"<<h
     <<"' viewBox='0 0 1240 "<<h<<"'><rect width='1240' height='"<<h
     <<"' fill='#f1f5f8'/><g font-family='DejaVu Sans, Arial, sans-serif'>\n";
    auto text=[&](int x,int y,const std::string& t,int size=16,std::string_view col="#16374d",bool bold=false,std::string_view align="start"){
        g<<"<text x='"<<x<<"' y='"<<y<<"' font-size='"<<size<<"' font-weight='"<<(bold?700:400)
         <<"' text-anchor='"<<align<<"' fill='"<<col<<"'>"<<t<<"</text>\n";
    };
    text(42,49,title,25,"#15384d",true);
    text(1198,46,r.result,21,r.result=="PASS_BOUND"?"#087462":"#a8411c",true,"end");
    text(42,83,mode+"    /    "+label,16,"#406376",true);
    text(1198,83,"ID "+std::to_string(r.id),15,"#406376",false,"end");
    text(42,122,counts,17);
    text(42,155,detail,17,"#15384d",true);
    log<<title<<"  |  "<<r.result<<'\n'<<mode<<"  |  "<<label<<"  |  ID "<<r.id<<'\n'<<counts<<'\n'<<detail<<'\n'<<meaning<<'\n';
    constexpr std::array<const char*,11> names={"0-25","25-50","50-75","75-100","100-125","125-150","150-200","200-300","300-500","500-1000",">1000"};
    auto chart=[&](int n,const Summary& s,const std::string& name){
        const int y=180+n*252;
        g<<"<rect x='28' y='"<<y<<"' width='1184' height='238' rx='13' fill='white'/>\n";
        const auto peak=s.n?decimal(double(s.peak)/1000)+" us (seq "+std::to_string(s.peak_seq)+")":"n/a";
        text(50,y+33,name,19,"#15384d",true);
        auto line="Samples "+number(s.n)+"    |    Above 100 us "+number(s.over)+"    |    Maximum "+peak;
        text(1188,y+33,line,15,"#406376",false,"end");
        const auto pct="P50  "+s.quantile(500)+" us      |      P99  "+s.quantile(990)+" us      |      P99.9  "+s.quantile(999)+" us";
        text(50,y+60,pct,15,"#365872");
        log<<'\n'<<name<<"    "<<line<<'\n'<<pct<<'\n';
        auto top=std::max<std::uint64_t>(1,*std::max_element(s.bins.begin(),s.bins.end()));
        for(unsigned j=0;j<names.size();++j){
            int x=46+int(j)*105,bar=s.bins[j]?std::max(1,int(99.0*s.bins[j]/top)):0;
            auto col=(j<4?"#087868":"#ad4b21");
            g<<"<rect x='"<<x<<"' y='"<<y+192-bar<<"' width='96' height='"<<bar<<"' rx='3' fill='"<<col<<"'/>\n";
            text(x+48,y+183-bar,number(s.bins[j]),13,col,true,"middle");
            text(x+48,y+218,names[j],14,"#244861",false,"middle");
            log<<names[j]<<" us   "<<s.bins[j]<<'\n';
        }
    };
    for(std::size_t i=0;i<c.peers.size();++i)
        chart(int(i),stats[i],"PC"+std::to_string(c.peers[i].id)+"    /    Time to ACK");
    if(two)chart(2,worst,"Last ACK per cycle");
    const std::array<std::string,4> notes{
        "Time in us. Bins include the right edge. Each chart has its own vertical scale. Nonzero bars have a minimum height of 1 px.",
        "Percentiles use the nearest rank, rounded up to 0.1 us. Values above 1000 us share the last bin.",
        meaning,
        "Full test: three separate PCs and a switch, 300 s, no protocol errors and every last ACK plus margin within 100 us."
    };
    for(unsigned i=0;i<notes.size();++i){
        text(42,h-125+int(i)*31,notes[i],15,"#365872");
        if(i!=2)log<<notes[i]<<'\n';
    }
    g<<"</g></svg>\n";
    g.close();log.close();
    if(!g||!log)throw std::runtime_error("cannot finish summary");
}
}
