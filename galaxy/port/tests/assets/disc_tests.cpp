#include "platform/native_disc.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using namespace galaxy::assets;
using namespace galaxy::platform;
namespace {
void require(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
template<class F> void rejects(F f, const char* text) {
    try { f(); } catch (const AssetError&) { return; }
    throw std::runtime_error(text);
}
void put(std::vector<std::uint8_t>& data, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) data.at(offset+i) = value >> (24-8*i);
}
std::vector<std::uint8_t> fixture() {
    constexpr char names[] = "\0Dir\0Hello.bin\0Sub\0Child\0root.bin\0";
    std::vector<std::uint8_t> data(72+sizeof names);
    std::memcpy(data.data()+72, names, sizeof names);
    put(data,0,0x01000000); put(data,8,6);
    put(data,12,0x01000001); put(data,20,5);
    put(data,24,5); put(data,28,0xf0000000); put(data,32,5);
    put(data,36,0x0100000f); put(data,40,1); put(data,44,5);
    put(data,48,19); put(data,52,0x100); put(data,56,3);
    put(data,60,25); put(data,64,0x200); put(data,68,0);
    return data;
}
Bytes read_bytes(const char* path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    require(bool(f),"open FST fixture"); const auto size=f.tellg();
    require(size >= 0 && size <= 8*1024*1024,"FST test byte bound");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));f.seekg(0);
    require(data.empty() || bool(f.read(reinterpret_cast<char*>(data.data()), data.size())),"read FST fixture");
    return Bytes(std::move(data));
}
struct Temporary {
    std::string root;
    Temporary() { char name[]="/tmp/galaxy-disc-XXXXXX";auto* p=mkdtemp(name);require(p,"create fixture directory");root=p; }
    ~Temporary() {
        for (auto name : {"/Dir/Hello.bin","/Dir/Sub/Child","/root.bin","/outside","/Dir/Sub","/Dir"}) {
            const auto path=root+name; if (::unlink(path.c_str())) ::rmdir(path.c_str());
        }
        ::rmdir(root.c_str());
    }
    std::string at(const char* suffix) const { return root+suffix; }
    void file(const char* suffix, const char* data) {
        std::ofstream f(at(suffix),std::ios::binary|std::ios::trunc);f << data;require(bool(f),"create fixture file");
    }
};
void file_tests() {
    Temporary t;
    require(!mkdir(t.at("/Dir").c_str(),0700) && !mkdir(t.at("/Dir/Sub").c_str(),0700),"create fixture hierarchy");
    t.file("/Dir/Hello.bin","abcde");t.file("/Dir/Sub/Child","xyz");t.file("/root.bin","");t.file("/outside","abcde");
    const auto bytes=Bytes(fixture());DiscFilesystem fs(bytes,t.root.c_str());
    auto f=fs.open(2);std::array<unsigned char,40> output;output.fill(0xa5);
    f.read(output.data()+1,32,0);
    require(output[0]==0xa5 && output[33]==0xa5 && !std::memcmp(output.data()+1,"abcde",5),"read and destination bounds");
    for (unsigned i=6;i<33;++i) require(output[i]==0,"aligned EOF padding");
    f.read(output.data(),2,2);require(output[0]=='c'&&output[1]=='d',"positional read");
    f.read(nullptr,0,5);
    rejects([&]{f.read(output.data(),32,5);},"padding limit");
    rejects([&]{f.read(output.data(),0,6);},"offset after EOF");
    rejects([&]{f.read(nullptr,1,0);},"null destination");
    rejects([&]{fs.open(1);},"open directory");
    auto moved=std::move(f);rejects([&]{f.read(nullptr,0,0);},"read moved descriptor");
    moved.read(output.data(),5,0);require(!std::memcmp(output.data(),"abcde",5),"file move ownership");
    t.file("/Dir/Hello.bin","a");
    rejects([&]{moved.read(output.data(),5,0);},"truncated open file");
    rejects([&]{fs.open(2);},"FST length mismatch");
    require(!::unlink(t.at("/Dir/Hello.bin").c_str()),"remove owned fixture");
    require(!::symlink("../outside",t.at("/Dir/Hello.bin").c_str()),"create fixture symlink");
    rejects([&]{fs.open(2);},"symlink file is not original disc data");
    require(!::unlink(t.at("/Dir/Hello.bin").c_str()),"remove fixture link");
    require(!::mkfifo(t.at("/Dir/Hello.bin").c_str(),0600),"create FIFO fixture");
    rejects([&]{fs.open(2);},"special file cannot block a disc open");
    auto empty=fs.open(5);empty.read(output.data(),31,0);
    for (unsigned i=0;i<31;++i) require(output[i]==0,"empty file aligned read");
    auto retained=[&]{DiscFilesystem short_lived(bytes,t.root.c_str());return short_lived.open(4);}();
    retained.read(output.data(),3,0);require(!std::memcmp(output.data(),"xyz",3),"open file outlives filesystem");
}
void corpus(const char* fst, const char* files) {
    DiscFilesystem fs(read_bytes(fst),files);std::uint64_t bytes=0;std::size_t count=0;
    for (std::uint32_t i=1;i<fs.table().size();++i) {
        require(fs.table().resolve(fs.table().path(i))==i,"original entry/path round trip");
        if (fs.table().entry(i).directory) continue;
        auto f=fs.open(i);std::array<unsigned char,32> sample{};
        f.read(sample.data(),std::min<std::size_t>(sample.size(),f.length()),0);
        if (f.length()) f.read(sample.data(),std::min<std::size_t>(sample.size(),f.length()),f.length()-std::min<std::size_t>(sample.size(),f.length()));
        bytes+=f.length();++count;
    }
    std::cout << "original FST entries=" << fs.table().size() << " files=" << count << " file_bytes=" << bytes << " metadata/open/edge-read checks passed\n";
}
}
int main(int argc,char** argv) {
    try {
        if(argc==4 && std::string(argv[1])=="--corpus") corpus(argv[2],argv[3]);
        else { require(argc==1,"usage: galaxy_disc_tests [--corpus FST FILES]");file_tests();std::cout << "extracted-file tests passed\n"; }
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
