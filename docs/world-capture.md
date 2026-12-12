# World capture on retail 1.0.2.1

The reader returns two independent optional values: the title calendar and a snapshot of the weather scheduler. All seven instruction patterns below were checked offline in both the retail PE and its cached Xiaohu image (b99f876b74d4a77f). The full original-image BLAKE3 expected by the layer is in the reader. Layout meanings come from VIctory's xiaohu-hle/src/weather.rs and xiaohu-game/src/weather.rs. This C++ reader was independently written for replay capture.

| Instruction RVA | RIP-relative target RVA | Data read |
| --- | --- | --- |
| 0x2371038 | 0xab5cdc0 | Eight signed 32-bit fields: weekday, day, zero-based month, year, hour, minute, second, milliseconds |
| 0x2370fa8 | 0xab46548 | Season set index |
| 0x2370fb5 | 0xab4654c | Cycle index within set |
| 0x2370f9b | 0xab461cc | Forced weather type, -1 when absent |
| 0x2370f62 | 0xab461d0 | Frozen byte, nonzero when set |
| 0x2370976 | 0xab461e8 | Script transition origin, -1 when absent |
| 0x2371b69 | 0xab461b0 | Timed transition target, -1 when absent |

Bind once after title initialization. Supply the lowercase BLAKE3 of the original title from the loader and a bounded exact-copy callback backed by XiaohuModApi::read_title. Host ABI v1 currently lacks build identity and local-session state. The integrating caller must obtain those independently or leave capture disabled. Rebind on replacement of the image. Pass true to capture only for a confirmed local single-player session. Timestamp the sample with the recorder frame. Encode each available group explicitly into the clip schema; the C++ objects contain no portable wire layout.

Binding validates opcodes, instruction lengths, immediate operands and RIP-relative destinations. Each sample rereads the small fixed-size groups and omits each group independently on disagreement or failed copy. Two equal observations reduce mixed-frame reads but cannot guarantee an atomic simulation snapshot. The weather type values describe scripting inputs. A clock and an unforced scheduler cannot identify the final rendered weather blend. All-zero weather fields may occur before world initialization, so the caller also needs a loaded gameplay world before accepting the sample.

## Props and sky

The retail package contains data/ttdb/props/ttdb_props_* and lighting/lighting.ttpf. Those assets alone provide neither a live object list nor a way to distinguish a reused slot. Offline inspection did not establish a pool root, occupied-slot predicate, generation, model ID or world-transform accessor for props. Keep this track unavailable. A later reader needs independent evidence for all five and a capture boundary at which objects cannot be recycled during the copy.

The renderer notes (par-xlate.md and n-parity.md) identify CS_AmbientMapSkyClassified16/32 and CS_DensityShadowMapMips as consumers in the sky/cloud pipeline. They establish render passes but supply no verified constants for cloud coverage, wind or sun direction. The Present callback exposes the composed frame. It can preserve sky pixels at the recorded viewpoint; reconstructing sky state from a changed camera requires a verified simulation source or per-pass capture. The reader leaves these sky channels unavailable.

## Offline test

Compile src/world/world_reader.cpp and tests/world_reader_test.cpp together in C++17 mode with include/ on the include path and assertions enabled. The fixture uses the seven retail instruction sequences and synthetic data. It exercises local-session refusal, wrong-build refusal, sentinel decoding, moving data, unreadable clock and a single corrupt weather signature. No title process or external dependency is required.
