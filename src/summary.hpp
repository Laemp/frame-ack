#pragma once
#include "archlab.hpp"
#include <ostream>
namespace archlab {
// Bounded-memory ACK statistics. The full CSV path is still available.
// Each closed interval ends at the stated number of microseconds.
struct Summary {
    static constexpr std::array<std::uint64_t,10> edges{25,50,75,100,125,150,200,300,500,1000};
    std::array<std::uint64_t,11> bins{};
    // Keep full-width counts even for open-ended runs.
    std::array<std::uint64_t,10002> fine{};
    std::string quantile(unsigned permille)const {
        if(!n)return "n/a";
        auto target=(n/1000)*permille + ((n%1000)*permille+999)/1000;
        std::uint64_t accumulated=0;
        for(unsigned k=0;k<=10000;k++){
            accumulated+=fine[k];
            if(accumulated>=target)return std::to_string(k/10)+"."+std::to_string(k%10);
        }
        return ">1000";
    }
    std::uint64_t n=0,confirmed=0,over=0,peak=0,peak_seq=0;
    void add(std::uint64_t ns,std::uint64_t seq,std::uint64_t margin) {
        ++n;
        ++fine[ns>1000000?10001:(ns+99)/100];
        if(ns<=LIMIT_NS && margin<=LIMIT_NS-ns)++confirmed;
        if(ns>LIMIT_NS)++over;
        if(ns>peak){peak=ns;peak_seq=seq;}
        std::size_t k=0;
        while(k<edges.size()&&ns>edges[k]*1000)++k;
        ++bins[k];
    }
    void save(std::ostream& os,std::uint64_t run,std::uint32_t node)const {
        os<<run<<','<<node<<','<<n<<','<<confirmed<<','<<over<<','<<peak<<','<<peak_seq;
        for(auto b:bins)os<<','<<b;
        os<<'\n';
    }
};

struct RunTotal {
    std::uint64_t id,elapsed,sent,completed,acks,missing,ends;
    std::string result;
};
void print_histogram(std::ostream&,const Config&,const std::array<Summary,2>&,const Summary&);
void save_graph(const std::filesystem::path&,const Config&,const std::array<Summary,2>&,const Summary&, const RunTotal&);
}
