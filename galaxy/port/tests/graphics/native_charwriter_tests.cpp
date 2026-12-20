#include "native_charwriter_fixture.hpp"
#include "starlet/gx/draw.hpp"
#include "compat/native_heap.hpp"
#include "compat/native_vertex_sources.hpp"
#include "native_font_fixture.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

void JUTException::panic_f(const char*,int,const char*,...) { std::abort(); }
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool value,const char* message) { if(!value) throw std::runtime_error(message); }
struct Sink : CommandSink {
    std::vector<std::shared_ptr<const DrawPacket>> packets;
    std::string error;
    bool draw(const State& state,const Draw& draw,MemoryReader& memory) override {
        const auto capture=capture_draw(state,draw,memory);
        if(!capture){error=capture.status.message;return false;}
        const auto pipeline=plan_gles_draw(*capture.packet);
        if(!pipeline){error=pipeline.status.message;return false;}
        packets.push_back(capture.packet);return true;
    }
    bool bp_write(const State&,std::uint8_t,std::uint32_t) override {return true;}
    bool invalidate_vertices() override {return true;}
};
void ownership(JKRExpHeap* heap) {
    auto bytes=font_fixture::fixture(); galaxy::assets::BrfntView parsed({bytes.data(),bytes.size()});
    const auto before=heap->getTotalFreeSize();
    {
    Sink sink; NativeLimits limits; limits.token_end=32+parsed.glyphs.sheets.size();
    NativeGx context(sink,limits); NativeGxBinding binding(context);
    {
        nw4r::ut::ResFont original;
        require(original.SetResource(bytes.data(),bytes.size()),"font owner attachment");
        auto copy=original; nw4r::ut::ResFont independent;
        require(independent.SetResource(bytes.data(),bytes.size()),"independent font attachment");
        require(context.source_count()==0,"CPU font attachment has no graphics side effects");
        nw4r::ut::CharWriter writer; writer.SetFont(copy);charwriter_fixture::inherited_state();
        charwriter_fixture::print(writer,'A',0,false);require(context.finish(),"automatic first sheet bind");
        require(context.source_count()==1&&context.source_bytes()==parsed.glyphs.sheets.size(),"exact font sheet lease");
        const auto token=context.canonical_address(parsed.glyphs.sheets.data(),1);
        original.RemoveResource();require(context.source_count()==1,"copied font retains sheet owner");
        writer.SetFont(independent);
        for(unsigned repeat=0;repeat<100;++repeat){charwriter_fixture::print(writer,'E',0,false);require(context.finish(),"independent owner reuses live token within exact budget");sink.packets.clear();}
        require(context.source_count()==1&&context.canonical_address(parsed.glyphs.sheets.data(),1)==token,"independent font shares exact sheet registration");
        copy.RemoveResource();require(context.source_count()==1,"last independent attachment remains valid");
        independent.RemoveResource();require(context.source_count()==0,"last font owner retires all sheet registrations");
        std::array<u8,1> out{};require(!context.copy(token,out.data(),1),"retired font token unreadable");
    }
    }
    require(heap->getTotalFreeSize()==before,"font ownership and payload metadata released");
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    {
        nw4r::ut::ResFont font; nw4r::ut::CharWriter writer;
        require(font.SetResource(bytes.data(),bytes.size()),"reattachment initial font");
        writer.SetFont(font);charwriter_fixture::inherited_state();writer.SetupGX();writer.Print('A');
        require(context.finish(),"reattachment initial draw");
        const auto previous=context.source_generation(parsed.glyphs.sheets.data());
        font.RemoveResource();require(context.source_count()==0,"reattachment retires old source");
        require(font.SetResource(bytes.data(),bytes.size()),"same-address font reattachment");
        writer.Print('A');require(context.finish(),"same writer and glyph reload after token retirement");
        require(context.canonical_address(parsed.glyphs.sheets.data(),1) &&
                context.source_generation(parsed.glyphs.sheets.data())!=previous,"font cache follows the new registration");
    }
    require(context.source_count()==0,"reattached source released");
    auto* child=JKRExpHeap::create(65536,heap,false);require(child,"font child heap");
    const auto child_before=child->getTotalFreeSize();
    for(unsigned repeat=0;repeat<3;++repeat){
        {
            galaxy::compat::HeapAllocationScope allocation(child);
            auto* font=new nw4r::ut::ResFont;
            require(font->SetResource(bytes.data(),bytes.size()),"heap-owned font attachment");
            font->RetainNativeTextureSource();require(context.source_count()==1,"font lease anchored to scene heap");
        }
        child->freeAll();require(context.source_count()==0&&child->getTotalFreeSize()==child_before,"scene disposal releases font metadata and source leases");
    }
    child->destroy();
    // A release that leaves a hole in the token space records it in host storage, never in
    // the scene heap that happens to be active, which may be destroyed while it is listed.
    {
        auto* scene=JKRExpHeap::create(65536,heap,false);require(scene,"registry scene heap");
        std::array<std::array<u8,32>,3> blocks{};std::array<NativeSource,3> sources;
        for(unsigned i=0;i<3;++i)sources[i]=context.register_source(blocks[i].data(),blocks[i].size(),SourceEncoding::canonical_big_endian);
        const auto token=sources[1].token();const auto before=scene->getTotalFreeSize();
        {galaxy::compat::HeapAllocationScope allocation(scene);sources[1].reset();}
        require(scene->getTotalFreeSize()==before,"registry bookkeeping allocated from the active game heap");
        scene->destroy();
        auto again=context.register_source(blocks[1].data(),blocks[1].size(),SourceEncoding::canonical_big_endian);
        require(again&&again.token()==token&&context.error()==NativeError::none,"released range not reused after its scene heap");
    }
    // Host-filled vertex arrays stay registered until the heap that was current disposes them.
    {
        static const std::array<float,8> table{0,0,1,0,0,1,1,1};
        std::array<std::int16_t,6> normals{};
        auto* scene=JKRExpHeap::create(65536,heap,false);require(scene,"vertex scene heap");
        const auto before=context.source_count();
        {
            galaxy::compat::HeapAllocationScope allocation(scene);
            galaxy::compat::retain_vertex_floats(table.data(),sizeof table);
            galaxy::compat::retain_vertex_floats(table.data(),sizeof table);
            galaxy::compat::retain_vertex_shorts(normals.data(),sizeof normals);
        }
        require(context.source_count()==before+2&&context.error()==NativeError::none,"a shared table registers once beside other arrays");
        require(context.array_address(GX_VA_TEX0,table.data())!=0&&context.error()==NativeError::none,"retained table resolves as a vertex array");
        scene->freeAll();
        require(context.source_count()==before,"heap disposal ends the registrations");
        scene->destroy();
    }
}
void exercise(std::vector<u8>& bytes,const char* name) {
    const auto original=bytes;
    Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
    require(context.source_count()==0,"no external font registrations");
    charwriter_fixture::Font font(context,bytes.data(),bytes.size());
    const auto& glyph=font.glyph();
    charwriter_fixture::inherited_state();
    for(bool mapping:{false,true})for(unsigned mode=0;mode<3;++mode){
        const auto old=sink.packets.size();font.draw(mode,mapping);
        if(!context.finish())throw std::runtime_error(std::string("actual CharWriter rejected: ")+sink.error+" decoder="+context.decoder_status().message);
        require(sink.packets.size()==old+1,"CharWriter did not emit one glyph draw");
        const auto& p=*sink.packets.back();const auto& v=p.vertices->vertices();
        require(v.size()==4 && p.vertices->indices().size()==6 && p.texture_mask==1,"glyph quad topology or texture map changed");
        const std::array<u8,4> start{0x31,0x79,0xcb,u8(0xd5*167/255)},end{0xd8,0x43,0x5b,u8(0x91*167/255)};
        require(v[0].colors[0]==start && v[1].colors[0]==(mode==1?end:start) && v[2].colors[0]==(mode?end:start) &&
                v[3].colors[0]==(mode==2?end:start),"non-white gradient/alpha byte order changed");
        require(v[0].position[0]==100+glyph.widths.left*1.25f && v[0].position[1]==120 && v[0].position[2]==-.5f &&
                v[2].position[0]==v[0].position[0]+glyph.widths.glyphWidth*1.25f && v[2].position[1]==120+glyph.height*.75f,
                "actual glyph metrics/scaling changed");
        const auto u=u16(glyph.cellX*32768u/glyph.texWidth),t=u16(glyph.cellY*32768u/glyph.texHeight);
        require(v[0].texcoords[0][0]==float(u)/32768 && v[0].texcoords[0][1]==float(t)/32768,"U16 frac15 coordinates changed");
        const auto& tex=*p.textures[0];const auto& sampler=tex.descriptor().sampler;
        require(tex.descriptor().width==glyph.texWidth && tex.descriptor().height==glyph.texHeight &&
                tex.descriptor().address==font.sheet_token()+static_cast<const u8*>(glyph.pTexture)-font.sheets().data(),
                "glyph does not address its original registered sheet");
        require(sampler.min_filter==TextureMinFilter::linear && sampler.linear_magnification && !sampler.edge_lod &&
                !sampler.min_lod_sixteenths && !sampler.max_lod_sixteenths && sampler.anisotropy==1,"actual font sampler changed");
        require(p.tev->pipeline.stage_count==(mapping?2:1),"font TEV stage count changed");
        if(mapping){require(p.tev->uniforms.registers[1]==TevSignedColor{0x12,0x34,0x56,0x78} &&
                            p.tev->uniforms.registers[2]==TevSignedColor{0xba,0xcd,0xef,0x90},"color mapping register byte order changed");}
        else if(glyph.texFormat==GX_TF_I4 || glyph.texFormat==GX_TF_I8)
            require(p.tev->pipeline.stages[0].color.inputs[3]==TevColorInput::raster_rgb,"intensity font RGB must use vertex color");
        else require(p.tev->pipeline.stages[0].color.inputs[1]==TevColorInput::texture_rgb &&
                     p.tev->pipeline.stages[0].color.inputs[2]==TevColorInput::raster_rgb,"IA/RGBA font modulation table changed");
        const auto pipeline=plan_gles_draw(p);require(bool(pipeline),"captured glyph pipeline rejected");
        require(pipeline.pipeline.coordinate_scale[0]==std::array<float,2>{1,1},"font SU dimensions were not flushed before draw");
    }
    require(bytes==original,"original font source mutated");
    require(context.source_count()==1,"CharWriter allocated transient texture registrations");
    std::cout<<"font "<<name<<" code="<<font.code()<<" format="<<unsigned(glyph.texFormat)<<" six actual glyph captures passed\n";
}
}
int main(int argc,char** argv){
 try {
    alignas(64) static std::array<u8,32*1024*1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"heap arena");
    auto* heap=JKRExpHeap::createRoot(arena.size(),false);require(heap,"root heap");ownership(heap);
    {auto bytes=font_fixture::fixture();exercise(bytes,"synthetic I4");}
    for(int i=1;i<argc;++i){std::ifstream file(argv[i],std::ios::binary);require(bool(file),"original font unavailable");
        std::vector<u8> bytes((std::istreambuf_iterator<char>(file)),{});exercise(bytes,argv[i]);}
    heap->destroy();std::cout<<"native CharWriter capture tests passed\n";return 0;
 }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
