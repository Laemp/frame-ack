#include "archlab.hpp"
#include <iostream>
#include <random>
#include <string>
int main(){
    std::mt19937 rng(0x414c4142);
    const std::string seed="role=sender\nnode_id=1\nlocal_ip=192.168.77.1\nsender_ip=192.168.77.1\nexpected=2@192.168.77.2\n";
    auto try_one=[](const std::string& s){try{(void)archlab::parse_config(s);}catch(const archlab::ConfigError&){};};
    for(unsigned i=0;i<40000;++i){
        std::string s;
        if(i%2==0){s=seed;unsigned edits=1+rng()%8;for(unsigned j=0;j<edits;++j){auto n=rng()%(s.size()+1);auto op=rng()%3;if(op==0&&!s.empty()&&n<s.size())s.erase(n,1);else if(op==1&&!s.empty()&&n<s.size())s[n]=static_cast<char>(rng());else s.insert(n,1,static_cast<char>(rng()));}}
        else{s.resize(rng()%2048);for(auto& ch:s)ch=static_cast<char>(rng());}
        try_one(s);
    }
    for(std::size_t k: {0UL,4096UL,65535UL,65536UL,65537UL,131072UL})try_one(std::string(k,'x'));
    std::cout<<"PASS: 40006 deterministic mutation/random/boundary inputs through the real configuration parser (ASan/UBSan build).\n";
}
