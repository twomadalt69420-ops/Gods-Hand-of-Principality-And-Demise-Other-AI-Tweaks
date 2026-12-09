#include "ghx/reader.hpp"
#include "ghx/temporal.hpp"
#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <string_view>
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t n){
    if(n<2||n>65536)return 0;
    std::string_view input(reinterpret_cast<const char*>(data+1),n-1);
    try{
        switch(data[0]%5){
            case 0:ghx::validate_note_json(input);break;
            case 1:ghx::validate_json_value(input);break;
            case 2:ghx::validate_event_json(input);break;
            case 3:ghx::validate_events_json(input);break;
            case 4:{ghx::validate_note_json(input);ghx::TemporalBoundsAccumulator a;a.add(input);(void)a.finish();break;}
        }
    }catch(const std::runtime_error&){}
    return 0;
}
