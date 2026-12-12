# Clone handle lifetime in replay

## What failed

The historical polling code submitted an asynchronous clone, saw the promise complete and then read two words as a script handle. The completed state predicted neither a valid handle nor absence of a clone. These are observations from archived logs under <local>\post/runs, inspected offline.

| Run and log line | Frame | Second word | Existence check |
| --- | ---: | --- | --- |
| coop-ghost-r1, 220046-62704.log line 277 | 1714 | 0x00007ffb7f6c4750 | false |
| coop-ghost-r2, 232803-42644.log lines 248–249 | 1111 | 0x0002007d6b174144 | true |
| coop-ghost-proof, 000331-69280.log lines 248–249 | 1096 | 0x00007ffb7f6c4750 | false |

All three completions took six frames. In r2 and proof the logged class metadata is identical. In proof the first result word also matches the player's first handle word in the same log. That word alone cannot identify the clone. The second word and the word following it resemble the adjacent managed object header described in the coop-ghost report. This explains the rejected pair. The log captures only the later read, so it cannot distinguish a subsequent overwrite from a result that never occupied that entire range. Rooting the promise still produced the bad pair in proof. The separate GC crash in r1 followed a fallback spawn and supplies no evidence of ped-pool exhaustion.

## Three lifetimes

* The managed promise represents a queued operation. Its root follows relocation until released. It does not own the resulting actor. The coop-ghost static analysis associates creation and deletion with the active script handler.
* The script entity reference consists of two 64-bit words validated together by the title. A positive existence check alone establishes neither type nor replay ownership. The archived runs do not establish a conversion between this pair and the pool slot.
* The ped-pool analysis in ./docs/ped-capture.md identifies the pool by both its initializer and its CPed destructor. The initializer sets the slot stride and capacity. A flag entry tracks each slot. The resolver checks occupancy and generation before computing the slot address. Release increments a ten-bit generation and returns the slot to the free list. A slot address can recur immediately and its generation can eventually wrap. The checked archived dumps omit the pool root. None identifies the failed clones' slots.

## Clone and dispose contract

1. Before accepting a request, the host must have a verified offline isolated scene, an owning script handler and a way to retire all actors allocated in that scene even when result delivery fails. Until available, select timestamped picture playback before allocating.
2. Register the request under its scene and session generation before submitting it once on the owning script thread in the runtime's managed allocation scope. Keep the creation ticket and managed root alive through terminal completion or acknowledged cancellation.
3. Obtain the entire typed result while the producer guarantees its lifetime. Validate type, existence, request provenance and scene ownership in the same protected phase. Publish an opaque session token only after validation. Keep title references out of clip files. An invalid pair or timeout closes the scene to further poses and initiates retirement. Retrying the spawn can leave two clones.
4. On close or seek, invalidate tokens first. Route late results to the original owner. Deduplicate terminal events by ticket and revalidate the owned actor in the protected phase before deletion. The reported title delete operation takes a mutable handle and checks the current script handler. Dropping the promise root cannot substitute for deleting the actor.
5. Retain retirement state until the owner confirms all pending requests settled and scene resources were reclaimed. Repeated close must have no additional effect. If disposal cannot be confirmed, report unresolved cleanup and keep new 3D sessions disabled. Never recover a missing actor by matching a nearby ped or reusing a slot address.

Offline acceptance criteria for a future host are zero writes to a replacement after slot reuse, one disposal after duplicate completion, and zero retained actors after close during an unresolved spawn. These are proposed tests. The archived runs contain no disposal acknowledgment or producer-side result trace.
