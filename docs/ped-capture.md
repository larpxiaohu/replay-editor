# Reading characters from a title snapshot

The C++17 reader in `include/replay/ped_reader.hpp` reads one cached x64 title build, `xiaohu-image-b99f876b74d4a77f.dll` (SHA-256 `baa00534db1a9af4383de53d038dee3986809e3a72c7e2642b565dd57502129b`). All addresses below are RVAs from its loaded image base. The reader was written from static PE inspection. The title-hot and lighting notes identify the image used for profiling. Their sampled instruction pointers provide no character layout information.

## Binding and capturing

Bind once per image mapping with the actual image base and an exact-length checked VA copy callback. Keep the game in a known local single-player session. Call capture and any optional bone queries inside one coherent read window that covers the title heap. An immutable snapshot satisfies this contract. A Present callback or a successful page read alone gives no such lifetime guarantee. Invalidate the binding on title unload. The version-one host header inspected during research exposes image-relative reads. Heap reads and capture synchronization still need a host adapter.

A successful capture returns one record for each occupied slot, with a generation-bearing handle, three basis vectors and world XYZ. Preserve the handle within the current pool lifetime. Generation bits can wrap. Discard frame-local addresses before serialization. The recorder should omit the track on capture failure. An empty successful frame describes an initialized empty pool.

## Title evidence

| Field | Observed title operation |
|---|---|
| Pool identity | At `0x1d811ae` the initializer uses the lowercase Jenkins hash of “Peds” (`0x8da12117`). It passes a 0x100-byte stride to the pool constructor and stores the result at `0xabb6918`. Independently, the vtable at `0x62f7170` pairs the deleting destructor at `0x282e230` with a type check for the hash of “CPed” (`0x94821659`). Its release path uses the same global. |
| Capacity and occupancy | `0x16cbec1` stores storage, stride and capacity at +0, +8 and +0xc. `0x16cbef0` stores the per-slot 32-bit flag table at +0x28 and initializes +0x30 to 0x1ffff. The destructor decrements +0x10, increments generation in bits 17–26 and links the freed slot. The handle resolver at `0x14cb` tests the active mask, compares generation and computes storage + slot × stride. |
| Character transform | `0x4e7d40f` through `0x4e7d456` takes a local point into world coordinates with three basis vectors at +0x40, +0x50, +0x60 and packed translation at +0x70. `0x555f515` independently passes the translation to `0x4dc3790`. Signed 16-bit sectors at +0x7c/+0x7e add 32-unit offsets to X/Y. The scale vector at `0x6159c90` is (32,32,0,0). |
| Skeleton definitions | The character virtual at `0x282e350` follows [+0xd8] → [+0x80] → [+0x40]. The resulting object contains a component count at +0x14 and descriptor pointers starting at +0x18. See `0x4e2abe4` and the descriptor-count loop at `0x47acad6`. Each descriptor has a 16-bit bone count at +0x6c, a record array at +0x28 and 0x50-byte records. The name lookup at `0x55ae0` also uses this stride and falls back to “BONE_NOT_FOUND”. The blend at `0x4e2af63` uses default rotation and translation at record +0 and +0x10 for missing animated lanes. |
| Cached bone matrices | The character virtual falls back via `0x282e3c8` to the pose accessors. One fallback at `0x4e258d0` / `0x4e25a00` follows [+0xf0] → [+0x10]. This cache has a data pointer at +0, total bone index count at +0x1d4 and mapped count M at +0x1d8. `0x179bca6` checks the bound. `0x4ec0a93` reads a signed 16-bit remap at data + 96M + 48 + 2i. A mapped j selects a 48-byte quaternion, translation and scale at data + 48(M+1+j). The reader returns the same four affine rows in cache space. Unmapped bones require another evaluation path and return unavailable. |
| Appearance | The 0x70-byte record with vtable `0x6203840` serializes the nonzero 32-bit field at +0x6c under “PedClothes” at `0x2630144`. Its destructor supplies the record size at `0x26330c4`. Provide this record independently to read that ID. Separately, `0xfb6620` formats “DYNAMIC_OUTFIT_%02d”. `0xfb664c` hashes the names and stores them in a catalogue starting at `0xab56a30`, immediately after its count. The loop ends at 192 entries (`0xfb6991`). |

The fallback pose cache can coexist with another active animation source. Its matrices have no verified world-space or current-frame guarantee. The primary animation path at `0x53fe5d0` walks a component remap and parent chain. Sampling it requires an authoritative frame phase.

## Equipped clothing

Call `equipped_clothing_id(ped, id)` with a character from the current coherent snapshot. This gives the effective nonzero 32-bit ID serialized under PedClothes. Individual garment slots, dyes, materials and visibility remain unresolved.

At RVA 0x2632fb6 the producer builds a serializer record at stack +0x30. It loads the character key from +0x9c at 0x2633007. The CPed virtual at 0x282e35c also uses this key. The resolver at 0x4e59150 checks type bits 17-21 for 3, uses the low 17 bits as a row and selects column 0x12 of the 16-bit component index table. The row width, table pointer and descriptor pointer are at RVAs 0xabbeecc, 0xabbeed8 and 0xabbeee8. Index 0xffff denotes an absent component. Descriptor offsets +0x120 and +0x128 give component storage and stride.

At 0x2633052 the producer passes the component's default ID at +0x40 and override pointer at +0x50 to 0xb4aec0. The helper selects the nonzero override at pointed record +0xc when present, otherwise the default. The producer stores the result at stack +0x9c, exactly serializer record +0x6c. The serializer names that field at 0x2630148. A failed lookup leaves the output untouched. The offline fixture exercises the default and override paths and malformed snapshots. Live appearance changes still require observation.


## Offline verification

Build `tests/ped_reader_test.cpp` with `src/entities/ped_reader.cpp` and the `include` directory using a C++17 compiler with assertions enabled. Pass the local cached DLL path as the sole argument. The test reads code and constants directly from PE sections, binds at a synthetic load address and supplies synthetic heap objects. It exercises free and occupied slots, generation, signed sectors, pose remapping, missing bones, descriptor bounds, appearance fields, empty pools, inconsistent counts and a modified signature. It never loads the DLL. Live capture, animation timing and recorded clip integration remain unverified.

## Recorded memory coverage

The test includes four 12-byte Windows x64 runtime function entries from the loaded title module in archive dump `326c18f1-2a42-49ca-8a13-c4425fb62f7f.dmp` (dump SHA-256 `091230f9908e725341109ae3d9179888cdd5756c36b13146b840846c92d7c124`). Each entry contains three 32-bit RVAs. The test compares those bytes with the cached PE, binds with the recorded bytes, and corrupts each entry individually to check that a failed rebind disables capture.

| Recorded entry RVA | Function range (end exclusive) | Use |
|---|---|---|
| 0xabd0ecc | 0x47dc0–0x47e61 | Bone key lookup |
| 0xabd1748 | 0x55ae0–0x55b22 | Bone name lookup |
| 0xacfbee8 | 0x262fe50–0x263016c | Clothing serializer |
| 0xae7cf8c | 0x4ec0a70–0x4ec0bf2 | Cached bone transform |

At 0x55b02–0x55b18 the name lookup returns the pointer at descriptor record +0x30. After resolving a component-local index, `bone_name` copies up to 255 bytes plus the terminator from that pointer. The label can help inspect a component rig. Mapping that index to the active pose still requires a verified remap. The outfit initializer publishes its count at 0xfb6660 before writing the corresponding hash at 0xfb666d. An entry with a zero hash is unavailable.

The checked archived minidump memory lists omit the ped-pool root and the outfit catalogue. Positive tests for transforms, bone names and appearance still use synthetic heap bytes. Verifying these fields on a recorded character requires a coherent snapshot containing its pool, rig, pose and appearance record.
