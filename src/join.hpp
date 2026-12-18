#pragma once
#include "ethernet.hpp"

namespace archlab::join {
// L2 startup messages are distinct from the timed ALAB-L2 protocol.
// Only the named interface and the selected local group are used.
using ether::Mac;
using Frame = std::vector<std::uint8_t>;
struct Session {
    std::uint64_t id{};
    std::uint8_t count{};
    std::uint64_t seconds{};
    std::uint8_t flags{};
};
struct Channel {
    Mac local;
    virtual ~Channel()=default;
    virtual void post(const Frame&)=0;
    virtual Frame receive_until(std::uint64_t when)=0;
    virtual std::uint64_t now() const=0;
};
Mac group_of(const Config&);
Frame encode(const Config&,const Session&,const Mac& from,const Mac& to);
Session negotiate(Config&,Channel&,std::uint64_t id);
void announce(const Config&,const Session&,Channel&);
void probe_port(const std::string&);
Session prepare(Config&);
void ready(const Config&,const Session&);
}
