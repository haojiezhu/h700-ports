#pragma once
struct ResTIMG;
namespace galaxy::compat {
// Relocated headers borrow monotonic source tokens; their resource owner must remain live.
unsigned char* timg_image(const ResTIMG*);
unsigned char* timg_palette(const ResTIMG*);
void copy_timg_reference(ResTIMG&, const ResTIMG&);
}
