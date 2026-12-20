#include "assets/ast.hpp"
#include <climits>
#include <algorithm>
namespace galaxy::assets {
AstHeader decode_ast_header(ByteView bytes,std::uint32_t file_bytes) {
    if (bytes.size()<64 || bytes.be32(0)!=0x5354524d || file_bytes<64 || file_bytes>INT_MAX ||
        bytes.be32(4)!=file_bytes-64) throw AssetError("invalid AST header or file extent");
    const auto format=bytes.be16(8),bits=bytes.be16(10),channels=bytes.be16(12);
    const auto rate=bytes.be32(16),samples=bytes.be32(20),start=bytes.be32(24),end=bytes.be32(28),block=bytes.be32(32);
    if (format>1 || bits!=16 || !channels || channels>6 || !rate || rate>INT_MAX ||
        !samples || samples>INT_MAX || !end || end>samples || (bytes.be16(14)!=0 && start>=end) || !block ||
        block>INT_MAX || block%(format==0?9:2)) throw AssetError("unsupported or invalid AST metadata");
    const std::uint64_t samples_per_block=format==0?std::uint64_t(block)*16/9:block/2;
    const auto blocks=(samples+samples_per_block-1)/samples_per_block;
    const std::uint64_t stride=32+std::uint64_t(block)*channels;
    if (!blocks || (blocks-1)*stride+32>=file_bytes-64 || blocks*stride<file_bytes-64)
        throw AssetError("AST sample/block count disagrees with file extent");
    return {std::uint8_t(format),bytes.u8(40),channels,bytes.be16(14)!=0,rate,samples,start,end,block};
}
void validate_ast_buffers(const AstHeader& header,std::uint32_t block,std::uint32_t maximum,std::uint32_t aram) {
    if (!block || block!=header.block_bytes || !maximum || maximum>6 ||
        !header.channels || header.channels>maximum || std::uint64_t(block)*header.channels*2>aram)
        throw AssetError("AST exceeds configured stream buffers");
}
AstRead plan_ast_read(std::uint32_t file,std::uint32_t block,std::uint32_t channels,
                     std::uint32_t index,std::uint32_t last,std::size_t capacity) {
    if (!block || !channels || channels>6 || index>last || file<64 || file>INT_MAX)
        throw AssetError("invalid AST read parameters");
    const std::uint64_t stride=32+std::uint64_t(block)*channels;
    if (index>(file-64)/stride) throw AssetError("AST block index exceeds file extent");
    const std::uint64_t offset=64+std::uint64_t(index)*stride;
    if (offset>file) throw AssetError("AST read begins outside file");
    const auto size=index==last?std::min<std::uint64_t>(stride,file-offset):stride;
    if (size<32 || size>capacity || size>file-offset || size>INT_MAX)
        throw AssetError("AST read exceeds file or destination buffer");
    return {std::uint32_t(offset),std::uint32_t(size)};
}
AstBlock decode_ast_block(ByteView bytes,std::uint32_t channels,std::uint32_t block,bool final) {
    if (!channels || channels>6 || bytes.size()<32 || bytes.be32(0)!=0x424c434b)
        throw AssetError("invalid AST block header");
    const auto size=bytes.be32(4);
    if (!size || size>block) throw AssetError("AST channel payload exceeds configured block");
    const auto required=32+std::size_t(size)*channels;
    // Some original streams end up to 32 bytes per channel short; the caller zero-fills the tail.
    const auto missing=required>bytes.size()?required-bytes.size():0;
    if (missing && (!final || missing>32*channels)) throw AssetError("truncated AST block payload");
    AstBlock result;result.channel_bytes=size;result.zero_tail_bytes=missing;
    for (unsigned channel=0;channel<channels;++channel) for (unsigned h=0;h<2;++h) {
        const auto value=bytes.be16(8+channel*4+h*2);
        result.history[channel][h]=value<32768?value:int(value)-65536;
    }
    return result;
}
} // namespace galaxy::assets
