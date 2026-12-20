#include "RVLFaceLibInternal.h"
#include "assets/rfl.hpp"
#include "platform/native_nand.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_alarm.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#include <unistd.h>

extern "C" void RFLiAllocateDB(RFLiDatabase*);

namespace {
using galaxy::assets::RflBundle;
using galaxy::assets::ByteView;
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "Native RFL: %s\n", why); std::abort(); } }
void be16(std::vector<unsigned char>& b, std::size_t at, unsigned n) { b[at] = n >> 8; b[at+1] = n; }
void be32(std::vector<unsigned char>& b, std::size_t at, unsigned n) { be16(b,at,n>>16); be16(b,at+2,n); }
std::vector<unsigned char> synthetic() {
    constexpr unsigned magic[18] = {0x62657264,0,0,0x66616365,0,0x66726864,0x676c6173,0,0x68616972,0x6d61736b,0,0,0,0x6e6f7365,0x6e736c6e,0,0x6361705f,0};
    std::vector<unsigned char> data(76);
    be16(data,0,18); be16(data,2,925);
    for (unsigned i = 0; i < 18; ++i) {
        const auto at = data.size();
        const unsigned length = magic[i] ? (i == 3 ? 42 : 6) : 64;
        data.resize(at + 12 + length);
        be32(data,4+i*4,at); be16(data,at,1); be16(data,at+2,length); be32(data,at+8,length);
        const auto file = at + 12;
        if (magic[i]) be32(data,file,magic[i]);
        else { be16(data,file+2,8); be16(data,file+4,8); be32(data,file+28,32); }
    }
    return data;
}
void templates() {
    require(!RFLiIsValidID(nullptr) && !RFLiIsTemporaryID(nullptr) && !RFLiIsSameID(nullptr,nullptr), "null ID safety");
    RFLiCharInfo temporary{}; RFLiSetTemporaryID(&temporary);
    require(temporary.createID.data[0] == 0x20 && RFLiIsTemporaryID(&temporary.createID) && !RFLiIsSpecialID(&temporary.createID), "canonical temporary ID flags");
    require(!RFLiIsSameID(&temporary.createID,&temporary.createID), "temporary profiles are never persistent identity matches");
    constexpr unsigned colors[]{4,5,0,2,6,7};
    for (unsigned i = 0; i < 6; ++i) {
        RFLiCharInfo info;
        std::memset(&info, 0xa5, sizeof(info));
        RFLiGetDefaultData(&info,i);
        require(info.personal.color == colors[i] && info.personal.sex == (i >= 3), "original default colors and sex");
        constexpr PetariChar16 name[]{'n','o',' ','n','a','m','e',0};
        require(!std::memcmp(info.personal.name,name,sizeof(name)), "original default UTF-16 name");
        require(RFLiCheckValidInfo(&info), "default profile passes actual primary validation");
        RFLiCharData raw{};
        RFLiConvertInfo2Raw(&info,&raw);
        const auto* bytes = reinterpret_cast<const unsigned char*>(&raw);
        require(bytes[0] == (i >= 3 ? 0x40 : 0) && bytes[1] == colors[i] * 2 && bytes[2] == 0 && bytes[3] == 'n', "canonical raw bits and text");
        RFLiCharInfo again{};
        RFLiConvertRaw2Info(&raw,&again);
        require(!std::memcmp(&info,&again,sizeof(info)), "canonical default round trip");
        info.personal.bmonth = 12; info.personal.bday = 31; info.personal.favorite = 1;
        info.personal.creator[0] = 0x3042; info.personal.creator[1] = 0x00e9;
        RFLiConvertInfo2Raw(&info,&raw); RFLiConvertRaw2Info(&raw,&again);
        require(again.personal.creator[0] == 0x3042 && again.personal.creator[1] == 0xe9 && again.personal.bmonth == 12 && again.personal.bday == 31, "non-ASCII creator and birthday");
        RFLiHiddenCharData hidden{};
        RFLiConvertInfo2HRaw(&info,&hidden); RFLiConvertHRaw2Info(&hidden,&again);
        require(again.personal.bmonth == 0 && again.personal.bday == 0 && again.personal.favorite && again.personal.creator[0] == 0, "hidden record wire contract");
        RFLiHiddenCharData copied{}; RFLiConvertRaw2HRaw(&raw,&copied);
        require(!std::memcmp(&hidden,&copied,sizeof(hidden)), "raw to hidden keeps identical canonical fields");
    }
    struct Guard { RFLiDatabase database; unsigned char after[32]; } guarded;
    std::memset(&guarded,0xa5,sizeof(guarded));
    RFLiAllocateDB(&guarded.database);
    require(guarded.database.identifier == 0xa5a5a5a5, "database clear preserves identifier");
    require(std::all_of(std::begin(guarded.after),std::end(guarded.after),[](auto v) { return v == 0xa5; }), "database clear does not overrun");
    auto* bytes = reinterpret_cast<unsigned char*>(&guarded.database);
    require(std::all_of(bytes+4,bytes+sizeof(guarded.database),[](auto v) { return v == 0; }), "entire database body cleared");
}
void resources(const std::vector<unsigned char>& data, bool corpus) {
    const auto original = data;
    RflBundle bundle(ByteView(data.data(),data.size()));
    require(bundle.version == 925, "resource version");
    unsigned files = 0;
    for (unsigned arc = 0; arc < 18; ++arc) {
        for (unsigned i = 0; i < bundle.archives[arc].count; ++i) {
            const auto file = bundle.file(arc,i);
            std::vector<unsigned char> output(file.size()+32,0xa5);
            galaxy::assets::native_rfl_resource(file,arc,output.data(),file.size());
            require(std::all_of(output.begin()+file.size(),output.end(),[](auto n) { return n == 0xa5; }), "conversion output bounds");
            if (!corpus && arc == 1) {
                u16 width = 0; std::memcpy(&width,output.data()+2,2);
                u32 image = 0; std::memcpy(&image,output.data()+28,4);
                require(width == 8 && image == 32 && !std::memcmp(file.data()+32,output.data()+32,32), "native header with exact pixels");
            }
            ++files;
        }
    }
    require(data == original, "original bundle remains immutable");
    if (corpus) require(files == 472, "all original records covered");
    std::printf("Native RFL: validated %u resource records (%zu bytes)\n",files,data.size());
}
void malformed(const std::vector<unsigned char>& data) {
    for (std::size_t size = 0; size < data.size(); ++size) {
        bool rejected = false;
        try { RflBundle bundle(ByteView(data.data(),size)); } catch (const galaxy::assets::AssetError&) { rejected = true; }
        require(rejected, "every bundle truncation rejected");
    }
    for (const auto word : {0u,4u,76u,80u,84u}) {
        auto bad = data; be32(bad,word,0xffffffff);
        bool rejected = false;
        try { RflBundle bundle(ByteView(bad.data(),bad.size())); } catch (const galaxy::assets::AssetError&) { rejected = true; }
        require(rejected, "malformed bundle header/range rejected");
    }
}
void startup(std::vector<unsigned char>& data) {
    char root[] = "/tmp/galaxy-rfl-XXXXXX";
    require(mkdtemp(root), "isolated fixture directory");
    galaxy::platform::start_native_alarms();
    galaxy::platform::start_native_nand(root);
    for (unsigned repeat = 0; repeat < 4; ++repeat) {
        const auto size = RFLGetWorkSize(FALSE);
        void* raw = nullptr;
        require(!posix_memalign(&raw,32,size+32), "RFL caller workspace");
        std::memset(raw,0xa5,size+32);
        const auto status = RFLInitResAsync(raw,data.data(),data.size(),FALSE);
        require(status == RFLErrcode_Busy || status == RFLErrcode_Success, "actual RFL init submitted");
        require(RFLWaitAsync() == RFLErrcode_Success && RFLAvailable() && RFLIsResourceCached(), "actual cached initialization completes");
        require(RFLiGetLoader()->version == 925 && RFLiGetLoader()->archives[1].numFiles > 0, "native cached archive metadata");
        RFLAdditionalInfo additional{};
        require(RFLGetAdditionalInfo(&additional,RFLDataSource_Default,nullptr,0) == RFLErrcode_Success && additional.color == RFLFavoriteColor_Green, "public default profile after real initialization");
        require(!RFLIsAvailableOfficialData(0), "missing isolated database has no official profile");
        RFLExit();
        require(!RFLAvailable(), "RFL shutdown");
        auto* bytes = static_cast<unsigned char*>(raw);
        require(std::all_of(bytes+size,bytes+size+32,[](auto n) { return n == 0xa5; }), "RFL workspace canary");
        std::free(raw);
    }
    galaxy::platform::stop_native_nand(); galaxy::platform::stop_native_alarms();
    char path[128];
    for (const auto* sub : {"data","tmp"}) { std::snprintf(path,sizeof(path),"%s/%s",root,sub); require(!rmdir(path),"owned fixture subdir cleanup"); }
    require(!rmdir(root), "owned fixture cleanup");
}
}
int main(int argc, char** argv) {
    galaxy::platform::start_native_clock();
    templates();
    auto data = synthetic();
    resources(data,false); malformed(data); startup(data);
    if (argc == 2) {
        std::ifstream input(argv[1],std::ios::binary);
        require(bool(input),"open original resource");
        std::vector<unsigned char> original{std::istreambuf_iterator<char>(input),{}};
        resources(original,true); startup(original);
    }
    std::puts("Native RFL: canonical profiles, resource bounds, real cached startup and repeated heap teardown passed");
}
