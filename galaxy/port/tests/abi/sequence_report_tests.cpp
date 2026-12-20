#include "compat/native_sequence_report.hpp"
#include <array>
#include <revolution/types.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
namespace{
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"sequence report: %s\n",why);std::abort();}}
std::string report(const char* format,std::initializer_list<u8> args){
    std::vector<u8> bytes(format,format+std::char_traits<char>::length(format)+1);bytes.insert(bytes.end(),args);std::size_t cursor=0;
    const std::string text="native string above 4 GiB";require(reinterpret_cast<uintptr_t>(text.data())>UINT32_MAX,"full-width string fixture");
    auto result=galaxy::compat::sequence_report([&]{return bytes.at(cursor++);},[](u8 index){return index==3?UINT32_MAX:0xabcdef01u;},[&](u8 offset){require(offset==7,"string byte operand");return std::string_view(text);});require(cursor==bytes.size(),"exact sequence operand consumption");return result;
}
}
int main(){
    require(report("100%%",{})=="100%","literal percent");
    require(report("plain",{})=="plain","literal without unused uninitialized operands");
    require(report("%d %x %s %r",{255,254,7,3})=="255 fe native string above 4 GiB -1","typed decimal, hex, full-width string, signed register");
    require(report("%R\\n",{4})=="abcdef01\r","register hex and newline bytecode semantics");
    require(report(std::string(100,'a').c_str(),{})==std::string(63,'a'),"existing report ring truncation");
    for(const char* bad:{"%n","%d%d%d%d%d"}){bool rejected=false;try{report(bad,{});}catch(const std::runtime_error&){rejected=true;}require(rejected,"invalid format rejected");}
    std::puts("typed native sequence diagnostics and exact operand consumption passed");
}
