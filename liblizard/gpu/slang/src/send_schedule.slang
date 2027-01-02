// One lane per packet, or one lane per slot across a batch when refresh
// can hold an ID. No packet arrays or history cross the host interface.
// PacketFrame in core/tx/xfer_tx.h is sixteen consecutive 32-bit words.
[[vk::binding(0,0)]] StructuredBuffer<uint> frames;
[[vk::binding(1,0)]] StructuredBuffer<uint> pattern;
[[vk::binding(2,0)]] RWStructuredBuffer<uint2> history;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> result;

uint mix32(uint x) {
    x ^= x >> 16u; x *= 0x85ebca6bu; x ^= x >> 13u;
    x *= 0xc2b2ae35u; return x ^ (x >> 16u);
}
uint2 addSmall(uint2 a, uint x) {
    uint v = a.x + x;
    return uint2(v, a.y + uint(v < a.x));
}
uint packetId(uint seed, uint c, uint2 ordinal) {
    uint base = mix32(seed ^ (c + 1u) * 0x9e3779b1u);
    uint key = mix32(base ^ mix32(ordinal.y * 0x85ebca6bu + 0x27d4eb2fu));
    uint l = ordinal.x >> 16u, r = ordinal.x & 65535u;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint t = r;
        r = l ^ (mix32(key ^ i * 0x9e3779b9u ^ r) & 65535u);
        l = t;
    }
    return (l << 16u) | r;
}
// Exact permutation on [0,n). Each step permutes the covering power of two.
uint bounded(uint x, uint n, uint key) {
    if (n <= 1u) return 0u;
    uint mask = n - 1u;
    mask |= mask >> 1u; mask |= mask >> 2u; mask |= mask >> 4u;
    mask |= mask >> 8u; mask |= mask >> 16u;
    [loop] do {
        x = ((x ^ key) * 0x9e3779b1u) & mask;
        x ^= x >> 4u;
        x = (x * 0x85ebca6bu + (key >> 16u)) & mask;
        x ^= x >> 2u;
        x = (x * 0xc2b2ae35u + (key >> 8u)) & mask;
        x ^= x >> 1u;
    } while (x >= n);
    return x;
}
uint2 fileId(uint p, uint rank, uint advance) {
    uint seed = frames[p+9u], frame = frames[p+10u], fresh = frames[p+11u];
    uint data = frames[p+12u], toi = frames[p+14u];
    uint prior = 0u;
    if (advance != 0u) {
        uint period = frames[p+13u] & 65535u, first = frames[p+13u] >> 16u;
        prior = advance * fresh;
        if (period != 0u) {
            prior -= (advance + period - 1u - first) / period;
            data = fresh - uint((advance + period - first) % period == 0u);
        }
    }
    uint slot = bounded(rank, fresh, mix32((frame + advance + 1u)*0x9e3779b1u ^ seed));
    if (slot >= data) return uint2(0u, (toi & 0xffff0000u) | 65535u);

    uint phase = frames[p+4u], x = frames[p+5u] + prior + slot;
    uint rounds = frames[p+6u], weight = frames[p+7u], full = frames[p+8u];
    uint delta = 0u, tails = 0u;
    uint n = full + uint(phase + weight >= rounds);
    if (weight == rounds) {
        delta = x / n;
        tails = delta;
        x %= n;
    } else if (x >= n) {
        // Skip the first partial round. What remains is under 16384
        // slots, so the inverse uses only portable 32-bit products.
        x -= n;
        tails = n - full;
        phase = phase + weight - tails * rounds;
        uint more = ((x + 1u) * rounds - 1u - phase) / (full * rounds + weight);
        uint scaled = phase + more * weight;
        uint visits = scaled / rounds;
        n = full + uint(scaled % rounds + weight >= rounds);
        x -= more * full + visits;
        tails += visits;
        delta = 1u + more;
    }
    uint2 roundId = addSmall(uint2(frames[p],frames[p+1u]), delta);
    uint c = bounded(x, n, mix32(seed ^ roundId.x ^ 0x5bd1e995u));
    uint2 v = c == full ? addSmall(uint2(frames[p+2u],frames[p+3u]), tails) : roundId;
    return uint2(packetId(seed,c,v), c | (toi << 16u));
}

[numthreads(64,1,1)]
void main(uint3 tid : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID) {
    uint slots = frames[15] & 65535u, count = (frames[15] >> 16u) & 16383u;
    // During native preparation the session header is the only available
    // block. A held slot must still carry it when the first data batch starts.
    if ((frames[15] & 0x40000000u) != 0u) {
        for (uint j = lane.x; j < 94u; j += 64u) result[group.x * 96u + j] = pattern[j];
        if (lane.x == 0u && group.x < slots) history[group.x] = uint2(pattern[0], pattern[1]);
        return;
    }
    bool compact = (frames[15] >> 31u) != 0u;
    uint delays = pattern[0];
    bool held = delays > 1u;
    uint first = held ? 0u : tid.x / slots;
    uint t = held ? tid.x : tid.x % slots;
    if (t >= slots || first >= count) return;
    uint last = held ? count : first + 1u;
    uint base = 1u + t * (delays + 1u);
    uint2 id = uint2(0u);
    [loop] for (uint f = first; f < last; ++f) {
        uint p = compact ? 0u : 16u * f, due = frames[p+13u];
        uint advance = compact ? f : 0u;
        bool test = frames[p+6u] == 0u;
        bool take = true;
        if (held) take = (pattern[base] & due) != 0u;
        if (take) {
            uint rank = t;
            if (held && frames[p+11u] != slots) {
                rank = 0u;
                [loop] for (uint d = 0u; d < delays; ++d)
                    if ((due & (1u << d)) != 0u) rank += pattern[base + 1u + d];
            }
            if (test) id = addSmall(uint2(frames[p], frames[p+1u]), advance * slots + rank);
            else id = fileId(p, rank, advance);
        } else if (f == first) {
            id = history[t];
        }
        uint o = (f * slots + t) * (test ? 3u : 2u);
        result[o] = id.x;
        if (test) {
            result[o+1u] = (id.y & 65535u) | (frames[p+2u] << 16u);
            result[o+2u] = (frames[p+2u] >> 16u) | (frames[p+3u] << 16u);
        } else result[o+1u] = id.y;
    }
    if (last == count) history[t] = id;
}
