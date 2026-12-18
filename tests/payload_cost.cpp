// Repeat the v2 / v3 payload validation policy on hot, valid lab data.
// Excludes all networking and all header parsing. Do not use as a link benchmark.
#include "archlab.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <iomanip>

using namespace archlab;
namespace {
constexpr auto fill_value=0xa5;
constexpr std::size_t N=UDP_BYTES-DATA_HEADER_BYTES;
[[gnu::noinline]] bool scalar(const std::uint8_t* p) {
    return std::all_of(p,p+N,[](auto c){return c==fill_value;});
}
[[gnu::noinline]] bool bulk(const std::uint8_t* p) {
    static constexpr auto expected=[]{
        std::array<std::uint8_t,N> x{};
        x.fill(fill_value);
        return x;
    }();
    return !std::memcmp(p,expected.data(),N);
}
using Check=bool(*)(const std::uint8_t*);
double time_check(Check check,const std::uint8_t* p) {
    constexpr int n=100000;
    int ok=0;
    auto t0=monotonic_ns();
    for(int i=0;i<n;++i){
        std::atomic_signal_fence(std::memory_order_seq_cst);
        ok+=check(p);
    }
    auto elapsed=monotonic_ns()-t0;
    if(ok!=n)throw std::runtime_error("unexpected rejection");
    return static_cast<double>(elapsed)/n;
}
}
int main(){
    auto d=make_data({Kind::Data,99,1,0});
    const auto* p=d.data()+DATA_HEADER_BYTES;
    d.back()=0;
    if(scalar(p)||bulk(p))return 1;
    d.back()=fill_value;
    std::array<double,11> a{},b{};
    for(std::size_t i=0;i<a.size();i++){
        if(i%2){b[i]=time_check(bulk,p);a[i]=time_check(scalar,p);}
        else{a[i]=time_check(scalar,p);b[i]=time_check(bulk,p);}
    }
    std::sort(a.begin(),a.end());std::sort(b.begin(),b.end());
    std::cout<<std::fixed<<std::setprecision(2)<<"Payload check only, "<<N<<" bytes, hot cache, median of 11 x 100000.\n"
             <<"v2 all_of "<<a[5]<<" ns; v3 memcmp "<<b[5]<<" ns. No network.\n";
}
