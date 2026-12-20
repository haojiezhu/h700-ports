# Assets and graphics

Format and GX facts that the code in `src/assets/`, `src/game/` and `src/graphics/` relies on. GX decoding and rendering live in Starlet (`third_party/starlet/src/gx`).

## Asset formats

Readers take original big-endian bytes, never cook native pointer images, and throw `AssetError` on malformed input. Views stay valid only while their backing `Bytes` is alive.

- Yaz0: the decoder needs a caller-supplied output limit, accepts overlapping back-references and stops the final run at the advertised size. Unused control bits and trailing padding are allowed. Yay0 is not supported.
- RARC: the 20-byte disk file record holds a runtime cache slot that the host never reads. Lookup folds ASCII case like `CArcName`; bytes of 128 and above are hashed and compared as signed chars. The root `..` entry has no parent.
- BCSV: field names use the signed-char JGadget hash. String offsets are relative to the end of the row data. Signed reads follow JMapInfo: full mask, no shift, LONG/SHORT/BYTE only; LONG_2 is unsigned.
- KCL: the 56-byte disk header differs from the pointer-bearing native header. Octree links are u32 and prism lists u16, and the two overlap in the file, so the native copy keeps separate word and halfword views and retargets leaf links. Prism 0 is unused and can overlap the normals.
- AST: some streams end with a final block up to 32 bytes per channel short; the missing tail reads as zero.
- File loads (`FileRipper`): raw files are padded to 32 bytes with a zeroed tail, and the input limit is the file length, not the aligned transfer size.

## GX bridge

Petari's SDK GX code stays. Patches route its command writes through a typed writer that feeds Starlet's decoder in command order, so the game never hands the decoder a native pointer.

- Every array, texture image, palette and display list is registered as a `NativeSource` before the SDK call that names it. The registration borrows memory, never frees it and must be released before the memory goes away. Registrations are keyed by a 32-byte-aligned token, and ranges must not overlap.
- Texture and palette base tokens must fit BP's 24-bit field after a shift by 5, so tokens at or above `0x20000000` fail. Texture objects are 40 bytes on LP64 and the full-width `userData` pointer survives copies.
- A palette load transfers the whole region (256 entries, 512 bytes, by default), even for a 16-entry object. The source must cover that range.
- Display lists are recorded as canonical bytes. Ending a recording pads to 32 bytes and restores the SDK state cache when context saving is on. A list nested in another list must reference a live canonical registration, and playback fails once it is released.
- Light, texture, palette and region initializers only fill the caller's object, as on the console, so loading threads may call them.
- Position, normal and texture matrices accept any float bits like XF memory; particles can produce NaN and the console clips the result.
- Draw-sync callbacks wait for an EFB snapshot and run at a later completion wait or display copy. Pending callbacks run before a scene is destroyed, because the next scene reuses the same token range.
- The game's render modes set the vertical copy filter to {32,0,32,0,0,0,0}. Rows below the frame take no filter; the game never reads them back.
- The game loads texture objects whose source it has just freed. Real GX reads whatever memory it is given, so player builds call `forgive_bad_sources`: the first such call is reported and skipped instead of ending the game.
