# Vehicle capture on the Scarlett title

The reader can find a ped's current vehicle and copy the vehicle's three basis vectors and world position. Inputs are a mapped image base, a bounded exact-copy callback, and a live vehicle or ped address supplied by the host. The recorder must arrange a stable local single-player simulation read window covering discovery and sampling. A Present callback alone does not establish that lifetime. Deduplicate occupied vehicles across peds within that window. Store the capture system's generation-aware track ID in the clip. A vehicle address expires after the window.

## Image evidence

Static inspection used game_scarlett_master.exe (120181760 bytes, SHA-256 E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993). Addresses below are RVAs. Bind checks instruction spans and scale data against this image. The fingerprints detect layout drift at those sites. Rebind after a mapping change.

| Question | Title evidence and interpretation |
|---|---|
| Which vehicle is occupied? | Handler 0x04bf5050 resolves the ped and calls 0x009ad460 via a thunk. The current-vehicle path takes the 32-bit ID at ped + 0x9c to 0x04e58980. The optional last-vehicle fallback is outside this reader. |
| How is the seat record found? | 0x04dd7540 accepts IDs with bits 17–21 equal to 3. Global RVA 0x0abbeecc holds the column count, 0x0abbeed8 points to the u16 indices, and 0x0abbeee8 points to the component descriptors. Column 0x47 holds the seat record index for the low 17 bits of the ID. Index 0xffff means absent. Descriptor offsets 0x470/0x478 hold record base and stride. |
| Which pointer is current? | 0x04e589b0 checks the seat record's u32 at +0x10. Bit 0x20 selects the pointer at +0x898, otherwise bit 0x800 selects +0x8e8. Neither bit or a null pointer means absent. The getter subsequently checks the entity category at +0x30 and a component. The reader mirrors the category check. It relies on the host's lifetime guarantee and the occupied-vehicle source for identity. |
| Where is orientation? | The quaternion path at 0x03c2fb2f reads three 16-byte rows at entity +0x40, +0x50 and +0x60. The reader preserves the first three components in title order. |
| Where is translation? | 0x003501d6 loads the fourth row at +0x70. Decoder 0x04dc3790 sign-extends the two i16s at +0x7c/+0x7e, permutes them into X/Y lanes, and uses the vector at 0x06159c90 (32, 32, 0, 0). World XY is local XY plus the signed cell times 32. World Z is local Z. |
| Can damage be read? | Engine-health handler 0x04a865d0 calls 0x01733d60, which subtracts the damage for part 0xc647b0e0 from one. Body-health handler 0x04a86150 calls 0x01a9c9c0 with part 0x7570e9f7 and additional processing. The shared 0x01733d90 resolves a vehicle, component, and a 24-byte part descriptor before calling 0x04f7c510 to gather damage. No independently verified scalar layout yet. |
| What about wheels, doors and lamps? | The documented door-lock setter 0x04a92fe0 operates on a lock policy. It provides no per-door angle. Named wheel, door and lamp transforms are available through the pose cache described below. See below for the bone-matched door scalar and calibrated visual wheel angles. |

The project notes coop-natives-vehicle.md and coop-natives-move.md supplied the initial handler names. The table's matrix, occupied-vehicle chain and damage helper addresses were checked against the PE. A global pool with an independently verified bound, vacancy test and generation has yet to be identified. Sampling occupied vehicles misses parked and other unoccupied vehicles.

## Offline check

Build tests/vehicle_reader_test.cpp with src/entities/vehicle_reader.cpp and the include directory using an x64 C++17 compiler with assertions enabled. Pass the path to the documented PE as its sole argument. The test uses the PE only to verify bind signatures and supplies synthetic dynamic memory for both seat paths, absent seats, world cells, invalid coordinates and a changed image signature. A successful result establishes decoder and binding behavior. Live discovery, coherent sampling and gameplay fidelity still require integration validation.

## Named vehicle parts

`cached_part_pose` returns the XYZW quaternion, XYZ translation and XYZ scale copied from a named part's cache entry. Supported identifiers cover front and rear wheels on both sides, four side doors, both headlamps and both taillamps. Missing names return `absent`. Unmapped names and failed or inconsistent reads return `unavailable`. Only a successful sample changes the caller's output. Cache space and sampling time must be established before treating a transform as a world-space pose for playback.

| Evidence (title RVA) | Reader interpretation |
|---|---|
| 0x415dcb7 through 0x415dd8d, 0x415e1a4 through 0x415e26d | Four wheel and four door identifiers match the lower-case Jenkins hashes of the names in Part. Independent left/right headlight lookups at 0x4544ee9 and 0x45450bf supply their names to the skeleton lookup. Tail lamp hashes appear in the name table initializer at 0x242daba and 0x242dae3. Individual models may omit any of these bones. |
| 0xd35050, 0x24de530, 0x6510ac0 | The vehicle handle resolver tests the CVehicle hash via virtual slot +8. The matching vehicle vtable has 0x4e258a0 at +0xa8. The reader checks the live accessor address before using this layout. |
| 0x4e258a0, 0x4e258f0, 0x4e25990, 0x4e25940 | The accessor selects a visual through the entity's component table or inline pointer. It prefers the instance drawable's cache and then the alternate drawable. A visual without an instance supplies its own cache. If the resolved cache is null the accessor follows vehicle +0xf0, holder +0x10. An unreadable chain fails the sample. |
| 0x6e840, 0x746e0, 0x47dc0 | Each component descriptor contributes its 16-bit bone count to the flat index. Named descriptors use open addressing with 8-byte key/value pairs and linear probing. A compact single-bone descriptor compares the name at record +0x1c. |
| 0x4ec0a93, 0x179bca6 | The signed remap lives at data + 96M + 48 + 2i for M mapped bones. A mapped slot j addresses a 48-byte transform at data + 48(M + 1 + j). Read limits and nonfinite checks protect the output on an inconsistent snapshot. |

## Light state evidence

`lights_record_byte` copies an opaque byte from the per-instance record keyed by the Jenkins hash of “vehiclelights” (0x9a9f9dd0). The call at 0x4ec8d4f uses the entity ID at vehicle +0x9c. The helper at 0x6e7f0 resolves its owning component via 0x4db7b80. The lookup at 0x252c30 checks the name hash at +8 in each instance entry. A second caller at 0xe6d2df checks the byte at entry +0x18 against one. The reader deliberately restricts this query to per-instance data. A lookup requiring the title's shared default returns unavailable. The value's relationship to individual lamps, low/high beam or emissive intensity remains unverified. Replay should keep those properties unknown.

## Side-door opening

`door_open_ratio` matches the named door to its flat skeleton index for the current model. Handler 0x4a86410 calls 0x4aac040, which checks the vehicle subtype at +0xfa (mask 0x707f), resolves column 15 through 0x4f1bf10 and searches the component's +0x30 array of 0xc0-byte records. Native lookup 0x51f88f0 compares the integer script key at record +0x60. A second caller at 0x51f8876 independently reads the same state for keys in a 32-bit mask.

To associate a record with its side door, the reader follows record +8 to the state. Routine 0x165c60 passes the state's +0x30 index to 0x165f20. Through 0x4ec05b0 and the default matrix accessors 0x4ec0640/0x4ec0720 this reaches cache transform lookup 0x4ec0a70. The reader compares this index against the named door's flat bone index, then reads state +8 and clamps to [0,1] as the native does. This establishes a bone-associated normalized scalar. Its interpretation as opening follows from the named bone and the getter. A physical angle in radians requires a hinge calibration. Some models may associate a different bone with the door record. Those lookups can return absent.

## Wheel steering and spin

`cached_part_pose` also accepts the four hub names. The title itself passes their hashes to the cache name lookup at 0x19a29a5, 0x19a29d5, 0x19a2a01 and 0x19a2a2d. A hub or wheel may be missing from an individual model.

`wheel_angles` derives two signed angles from the named wheel's cached rotation. Supply its neutral XYZW rotation and two orthogonal unit vectors in the same cache frame for the steering axis and neutral axle. Each model and side requires a known zero-steer pose, a reference spin phase and axis directions. The reader has no built-in calibration for the title's models. For a rotation consisting of steer followed in local space by wheel roll, applying the relative rotation to the axle isolates steering. Applying its inverse to the steering axis isolates spin. Both outputs are radians in the principal interval [-pi, pi]. Spin is a phase sample. Turn count and angular velocity require additional timing and sampling assumptions. Dynamic camber or a moving cache frame can invalidate a calibration. The reader rejects a tilted axle outside its plane tolerance. The offline fixture verifies simultaneous steer and roll with a nonidentity neutral rotation.

Raw wheel simulation angles remain unidentified. Call sites 0x73c2dd and 0xa61b64 use the hash for “steering” as a keyed channel. The latter supplies a normalized value from 0xa61be0. Neither site establishes a physical wheel angle or per-wheel spin phase.

The offline test exercises the real image signatures, primary and fallback caches, multiple descriptors, a hash collision, named wheel/door/lamp samples, absent and unmapped bones, a nonfinite transform, a mismatched virtual, and a synthetic VehicleLights record. These checks do not establish current-frame freshness or illumination semantics.

The wheel component registration at 0x5b09d70 uses the lowercase Jenkins hash for CVehicleWheelComponent (0x0eb20303). WheelSpeed at 0x17a6f44 receives a positive scalar through 0x54cb650 and a virtual parameter setter. Neither identifies the wheel spin angle field.
