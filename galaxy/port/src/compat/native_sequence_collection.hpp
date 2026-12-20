#pragma once
#include "assets/byte_view.hpp"
class JAUSeqCollection;
struct JAISeqData;
namespace galaxy::compat {
void initialize_sequence_collection(JAUSeqCollection&, assets::ByteView);
bool collection_sequence(const JAUSeqCollection&, int group, int wave, JAISeqData*);
}
