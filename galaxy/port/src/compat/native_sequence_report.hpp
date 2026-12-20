#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace galaxy::compat {
// Sequence bytecode stores four byte-sized operands after its terminated format.
template<class Read,class Register,class Text>
std::string sequence_report(Read read,Register reg,Text text){
    std::string format;std::array<char,4> types{};unsigned arguments=0;bool terminated=false;
    for(unsigned n=0;n<128;++n){
        char c=read();if(!c){terminated=true;break;}
        if(c=='\\'){c=read();if(!c){terminated=true;break;}if(c=='n')c='\r';if(c=='%')format+="%%";else format+=c;continue;}
        format+=c;
        if(c!='%')continue;
        const char type=read();++n;
        if(type=='%'){format+=type;continue;}
        if(type!='d'&&type!='x'&&type!='s'&&type!='r'&&type!='R')throw std::runtime_error("unsupported sequence report conversion");
        if(arguments==types.size())throw std::runtime_error("too many sequence report operands");
        types[arguments++]=type;format+=type;
    }
    if(!terminated)throw std::runtime_error("unterminated sequence report format");
    std::array<std::uint8_t,4> operands{};for(unsigned i=0;i<arguments;++i)operands[i]=read();
    std::string result;unsigned operand=0;
    auto append=[&](std::string_view part){if(result.size()<63)result.append(part.data(),std::min<std::size_t>(part.size(),63-result.size()));};
    for(std::size_t i=0;i<format.size();++i){
        if(format[i]!='%'){append(std::string_view(format.data()+i,1));continue;}
        const auto type=format[++i];
        if(type=='%'){append("%");continue;}
        const auto argument=operands[operand++];
        if(type=='s'){append(text(argument));continue;}
        const std::uint32_t value=(type=='r'||type=='R')?reg(argument):argument;
        char buffer[32];
        if(type=='d'||type=='r'){
            const auto signed_value=value<=INT32_MAX?std::int64_t(value):std::int64_t(value)-0x100000000ll;
            std::snprintf(buffer,sizeof(buffer),"%lld",static_cast<long long>(signed_value));
        }else std::snprintf(buffer,sizeof(buffer),"%x",static_cast<unsigned>(value));
        append(buffer);
    }
    return result;
}
}
