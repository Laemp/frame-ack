#include "archlab.hpp"
#include <cstddef>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,std::size_t size){
    try{(void)archlab::parse_config({reinterpret_cast<const char*>(data),size});}
    catch(const archlab::ConfigError&){} // Invalid inputs are expected; other failures are not suppressed.
    return 0;
}
