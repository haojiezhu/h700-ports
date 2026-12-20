#include "platform/native_game_memory.hpp"
#include "platform/native_decomp.hpp"
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JKernel/JKRAramPiece.hpp>
#include <JSystem/JKernel/JKRDecomp.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#include "assets/yaz0.hpp"

namespace {
void require(bool ok,const char* message){if(!ok){std::fprintf(stderr,"ARAM command: %s\n",message);std::abort();}}
uintptr_t completed=0;
void completion(uintptr_t command){completed=command;}
void transfer(JKRAMCommand& command,int direction,uintptr_t source,uintptr_t destination,u32 bytes){
    command.mTransferDirection=direction;command.mSrc=source;command.mDst=destination;command.mDataLength=bytes;
    JKRAramPiece::startDMA(&command);
}
void yaz(){
    // 16-byte header, one literal group then an overlapping three-byte reference.
    const std::array<u8,22> input{'Y','a','z','0',0,0,0,6,0,0,0,0,0,0,0,0,0xe0,'A','B','C',0x10,2};
    auto* allocated=static_cast<u8*>(JKRHeap::sRootHeap->alloc(input.size(),32));
    require(allocated,"compressed source allocation");std::memcpy(allocated,input.data(),input.size());
    std::array<u8,8> result;result.fill(0xcd);
    JKRDecomp::decodeSZS(allocated,result.data()+1,6,0);
    require(std::memcmp(result.data()+1,"ABCABC",6)==0&&result[0]==0xcd&&result[7]==0xcd,"real decoder, big-endian length and native end pointer");
    result.fill(0xcd);JKRDecomp::decodeSZS(allocated,result.data()+1,3,3);
    require(std::memcmp(result.data()+1,"ABC",3)==0&&result[0]==0xcd&&result[4]==0xcd,"skip and output budget semantics");
    JKRHeap::sRootHeap->free(allocated);
    bool rejected=false;try{galaxy::platform::decode_yaz0_slice({input.data(),20},result.data(),6,0);}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"truncated token rejected");
}
}
void corpus(const char* path){
    std::ifstream stream(path,std::ios::binary);require(bool(stream),"original Yaz0 input");
    std::vector<u8> input{std::istreambuf_iterator<char>(stream),std::istreambuf_iterator<char>()};
    auto expected=galaxy::assets::decompress_yaz0(galaxy::assets::ByteView(input.data(),input.size()),32<<20);
    for(auto skip: {0u,1u,4095u,4096u,8193u,static_cast<unsigned>(expected.size())}){
        if(skip>expected.size())continue;
        const auto count=std::min<std::size_t>(65537,expected.size()-skip);std::vector<u8> output(count+2,0xcd);
        galaxy::platform::decode_yaz0_slice({input.data(),input.size()},output.data()+1,count,skip);
        require(!std::memcmp(output.data()+1,expected.data()+skip,count)&&output.front()==0xcd&&output.back()==0xcd,"original Yaz0 slices and history wrap match independent whole-file reader");
    }
    std::printf("original Yaz0 corpus: %zu decoded bytes, six history/slice boundaries passed\n",expected.size());
}
int main(int argc,char** argv){
    alignas(64) static std::array<u8,8<<20> primary;
    alignas(64) static std::array<u8,32<<20> secondary;
    require(galaxy::platform::configure_game_arenas(primary.data(),primary.size(),secondary.data(),secondary.size()),"arenas");
    galaxy::platform::create_game_root_heaps();ARInit(nullptr,0);
    OSInitMutex(&JKRFileLoader::sVolumeListMutex);
    alignas(32) std::array<u8,256> source,result;
    for(unsigned i=0;i<source.size();++i)source[i]=u8(i*37+19);
    result.fill(0xcd);
    require(reinterpret_cast<uintptr_t>(source.data())>UINT32_MAX,"full-width main RAM");
    JKRAramPiece::lock();JKRAramPiece::lock();JKRAramPiece::unlock();JKRAramPiece::unlock();
    auto* command=JKRAramPiece::prepareCommand(0,reinterpret_cast<uintptr_t>(source.data()),0x4000,256,nullptr,completion);
    require(reinterpret_cast<uintptr_t>(command)>UINT32_MAX&&command->mSrc==reinterpret_cast<uintptr_t>(source.data()),"command and stored source retain native pointer width");
    JKRAramPiece::startDMA(command);
    require(completed==reinterpret_cast<uintptr_t>(command),"callback receives exact full-width command");
    command->mCallback=nullptr;
    transfer(*command,1,0x4000,reinterpret_cast<uintptr_t>(result.data()),256);
    OSMessage message=nullptr;
    require(OSReceiveMessage(&command->mMessageQueue,&message,OS_MESSAGE_NOBLOCK)&&message==command,"own queue receives exact command after transfer");
    require(result==source,"bidirectional real command transfer");
    require(!JKRAramPiece::sync(command,1),"nonblocking sync on an empty completion queue");
    transfer(*command,1,0x4000,reinterpret_cast<uintptr_t>(result.data()),256);
    require(JKRAramPiece::sync(command,0),"blocking SDK sync consumes actual transfer completion with recursive mutex");
    OSMessageQueue external;OSMessage slot;OSInitMessageQueue(&external,&slot,1);command->field_0x5C=&external;
    transfer(*command,0,reinterpret_cast<uintptr_t>(source.data()),0x4020,32);
    require(OSReceiveMessage(&external,&message,OS_MESSAGE_NOBLOCK)&&message==command,"external completion queue");
    JKRDecompCommand decompression;OSMessage decompSlot;OSInitMessageQueue(&JKRDecomp::sMessageQueue,&decompSlot,1);
    command->field_0x60=2;command->mDecompCommand=&decompression;
    transfer(*command,0,reinterpret_cast<uintptr_t>(source.data()),0x4040,32);
    require(OSReceiveMessage(&JKRDecomp::sMessageQueue,&message,OS_MESSAGE_NOBLOCK)&&message==&decompression,"real DMA to decompression handoff");
    delete command;yaz();if(argc==2)corpus(argv[1]);
    JKRHeap::sRootHeap->destroy();require(galaxy::platform::release_game_arenas(),"teardown");
    std::puts("native ARAM command bytes, full-width callbacks, completion queues and Yaz0 pointer/length checks passed");
}
