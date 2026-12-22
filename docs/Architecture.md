# Inside IkeaHT

A probe in a flat hash table often starts with a small array of control
bytes. One comparison can rule out a group of keys before the processor
fetches the keys themselves. IkeaHT uses the same idea, with a second
job for the control array. **The address and the control bits store part
of the key.** This leaves fewer bytes to fetch when the comparison
succeeds.

## Paying for a key once

Suppose an index holds 32-bit IDs and small counts. A reversible
[permutation](../include/ikea/ht/detail/layout.hpp) spreads each ID
across the table. Given its mixed bits, the table can recover the ID
exactly. In this example the low 12 bits select a bucket. The next 14
form a fingerprint. Just six remain to identify the key.

![With seed 42, the key 0x3199fea5 becomes the mixed code 0x31435459.
Its low 12 bits select bucket 1,113 out of 4,096. The next 14 bits
give the fingerprint 5,173. In the bucket’s 64 bytes of control data,
that fingerprint matches live lane 14. The same lane number selects
slot 14 in a separate block of 96 bytes. The lookup decodes the
slot’s first byte and checks it against 12, the value of the six
remaining key bits. A match confirms the key, so the lookup can
return the two-byte count beside it.](figures/bits.svg)

A bucket has 32 positions. Its 64-byte `ctrl` block holds a fingerprint
and a live bit for each, plus a shared 32-bit overflow summary. Once a
lane matches, the table checks the remaining bits, called the suffix.
A collision can make a lookup more expensive. It cannot change an
answer. A scan combines the three pieces and inverts the permutation.

In this example each front position costs **five bytes** including its
share of `ctrl`. The two-byte count and one-byte suffix sit next to each
other in `slots`. At 26 entries per bucket the 160 bytes work out to
about 6.2 bytes per entry, before overflow and other overhead. Some
tables need no suffix bytes. A set also omits the count.

A larger table can encode more key bits in the address. The suffix
shrinks only when enough bits disappear to [save a whole byte](Performance.md#when-a-key-loses-a-byte).
A half step adds capacity without adding a full address bit. During
growth, up to three address bits can also overlap the fingerprint so
that records can move without repacking them at every step.

A counter that reaches a billion needn't make every count four bytes
wide. Each region has a **back yard** for exceptional values, large
suffixes and crowded buckets. These entries keep full codes and values.
A summary bit in the front bucket often rules out a second search. If
many live entries fall outside the packed range, the table can repack
the front yard. Spare capacity, exceptions and transport all count
toward [actual memory use](Reference.md#budgeting-memory).

The first wave of edits sets both field widths. Row numbers and
timestamps soon leave that range, so if the wave rises or falls steadily
the table allows for the same slope up to its reservation. Any other
wrong guess costs a repack. Early on there is little to move.

## Finding independent work

Compressing the slots helps more of the index fit in cache. Large random
lookups still spend much of their time waiting for memory. Deferring a
lookup makes the addresses of later requests available while the first
one is still in flight.

![Follow four keys from a longer wave. The processor requests control
data for A, B, C and D before the first load returns. A has a matching
fingerprint, so the processor requests its slot. While A waits, the
control check rules out B without a slot read. C and D both have
candidates, so their slot reads can start before A finishes. The
suffix checks confirm all three keys, giving three hits and one miss.
The callbacks can arrive in any order.](figures/wave.svg)

The [executor](../include/ikea/ht/detail/execute.hpp) works on groups of
requests called waves. From the mixed code it can compute the addresses
of both the control block and the first slot directly. It can skip most
slot work on a stream of misses. With many matches, working through a
dense column can cost less than recording which requests survived.

An update uses this same opportunity to fetch ahead. It must still
observe earlier changes to the key at commit. A pair of increments to
one key therefore counts twice. Repeated reads, by contrast, can share
one probe and still produce one indexed result for each request.

Every edit depends on whether its key is present. When present and absent
keys mix at random, a wrong guess by the processor can cost more than the
edit itself. The fingerprints have already predicted the answer for the
whole wave. The owner first commits the run of present keys that leads the
wave, then every key predicted absent, then the rest. Each loop therefore
has one likely outcome. Repeated keys share a prediction, so they keep
their order. The order of different keys does not matter.

## Regions and ownership

One global pair of `ctrl` and `slots` arrays covers the front yard.
Regions divide those arrays into contiguous ranges. Each mutable worker
owns a set of regions, including their back yards. Only the owner touches
the records. Other workers can submit any key. They send groups of
requests in bounded boxes and receive the same boxes back with the
results. A single worker needs no boxes.

![Worker 0 owns region A and worker 1 owns B. Each starts with 1,024
buckets and its own back yard. The first growth step expands both to
1,536 buckets, taking the table from 2,048 to 3,072 buckets. Next,
each region splits in two. The four children each have 1,024 buckets
and a separate back yard. They alternate in memory. Worker 0 owns
the first and third regions, both children of A. Worker 1 owns the
second and fourth, both children of B. The table now has 4,096
buckets and every key still goes to its original worker.](figures/regions.svg)

The intermediate size provides capacity without a full doubling. At
that step, a pair of buckets becomes three. The fingerprint determines
which records go into the middle and allows a scan to recover their
original address bit. Some larger tables also reuse a few address bits
in the fingerprint to keep the packed layout unchanged.

During growth, a bucket frontier separates work already moved from work
still to come. Both generations answer requests. The owner releases old
pages as it goes on platforms that support it. An opened bucket or a
back yard still in transit may require checking both sides. One owner
controls both, even when the next generation has twice as many regions.

The ownership pattern repeats over a power-of-two number of regions.
Children repeat their parents' pattern, so [an upstream exchange](Reference.md#placing-work-upstream)
can keep its routing through growth. A new team can change that pattern.
Reassigning ownership leaves the pages in place.

During a read-only phase, `freeze` gives every reader direct access to
the settled table. Readers share the stored data and keep their own
scratch. The [parallel walkthrough](Using.md) shows where the application
must synchronize before changing between the two arrangements.
