// Wirehair WHV3K002. Two packets per group. Each packet has two lanes
// generating the initial sampler bits and 24 lanes XORing 384-byte rows.
// chunks holds the first row and the word offset of wh_gpu_plan's table.
[[vk::binding(0,0)]] StructuredBuffer<uint4> sym;
[[vk::binding(1,0)]] StructuredBuffer<uint2> ids;
[[vk::binding(2,0)]] StructuredBuffer<uint> tab;
[[vk::binding(3,0)]] StructuredBuffer<uint2> chunks;
[[vk::binding(4,0)]] RWStructuredBuffer<uint> outw;
[[vk::binding(5,0)]] StructuredBuffer<uint> par;

groupshared uint2 hashPair[2][2];
groupshared uint cols[2][6];
groupshared uint pay[2][96];

// V3 packet sampler's 64-bit operations using baseline Vulkan uint32.
uint2 plus64(uint2 a, uint2 b) {
    uint2 c = a+b;
    c.y += uint(c.x < a.x);
    return c;
}
uint2 rot(uint2 a, uint bits) { return (a << bits) | (a.yx >> (32u-bits)); }
void mixRound(inout uint2 a, inout uint2 b, inout uint2 c, inout uint2 d) {
    a=plus64(a,b); b=rot(b,13u)^a; a=a.yx;
    c=plus64(c,d); d=rot(d,16u)^c;
    a=plus64(a,d); d=rot(d,21u)^a;
    c=plus64(c,b); b=rot(b,17u)^c; c=c.yx;
}
uint2 sampleHash(uint2 m, uint off) {
    uint2 k0=uint2(tab[off],tab[off+1u]), k1=uint2(tab[off+2u],tab[off+3u]);
    uint2 a=uint2(0x70736575u,0x736f6d65u)^k0;
    uint2 b=uint2(0x6e646f6du,0x646f7261u)^k1;
    uint2 c=uint2(0x6e657261u,0x6c796765u)^k0;
    uint2 d=uint2(0x79746573u,0x74656462u)^k1;
    d ^= m;
    mixRound(a,b,c,d); mixRound(a,b,c,d);
    a ^= m; d.y ^= 0x08000000u;
    mixRound(a,b,c,d); mixRound(a,b,c,d);
    a.y ^= 0x08000000u; c.x ^= 255u;
    [unroll] for (uint i=0u;i<4u;++i) mixRound(a,b,c,d);
    return a^b^c^d;
}
// Floyd sampling without replacement. Split the product at bit 12 to keep
// all its high bits on GPUs without 64-bit integer support.
uint draw(uint bits, uint off, uint4 prev, inout bool valid, uint width) {
    uint mask=(1u<<width)-1u, x=bits&mask;
    uint base=tab[off], bound=tab[off+1u];
    valid = valid && ((x*bound & mask) >= tab[off+2u]);
    uint pos=base+(((x>>12u)*bound + (((x&4095u)*bound)>>12u))>>(width-12u));
    return any(prev==pos) ? base+bound-1u : pos;
}
void choose(uint e, uint s, uint2 ch) {
    uint2 lo=hashPair[s][0], hi=hashPair[s][1];
    // Only the draws change on rejection. Keep the original selector.
    uint sel=lo.x&31u;
    uint off=ch.y+8u+(sel<tab[ch.y+5u] ? 0u : sel<tab[ch.y+6u] ? 18u : 36u);
    [loop] for (uint r=0u;r<16u;++r) {
        if (r!=0u) {
            lo=sampleHash(uint2(e,r*2u),ch.y);
            hi=sampleHash(uint2(e,r*2u+1u),ch.y);
        }
        bool good=true;
        uint4 prev=uint4(0xffffffffu);
        uint fifth, sixth=0u;
        if (tab[ch.y+7u]==20u) {
            prev.x=draw(lo.x>>5u,off,prev,good,20u);
            prev.y=draw((lo.x>>25u)|(lo.y<<7u),off+3u,prev,good,20u);
            prev.z=draw((lo.y>>13u)|(hi.x<<19u),off+6u,prev,good,20u);
            prev.w=draw(hi.x>>1u,off+9u,prev,good,20u);
            fifth=draw((hi.x>>21u)|(hi.y<<11u),off+12u,prev,good,20u);
            sixth=draw(hi.y>>9u,off+15u,prev,good,20u);
            if (sixth==fifth) {
                sixth=tab[off+15u]+tab[off+16u]-1u;
            }
        } else {
            prev.x=draw(lo.x>>5u,off,prev,good,24u);
            prev.y=draw((lo.x>>29u)|(lo.y<<3u),off+3u,prev,good,24u);
            prev.z=draw((lo.y>>21u)|(hi.x<<11u),off+6u,prev,good,24u);
            prev.w=draw((hi.x>>13u)|(hi.y<<19u),off+9u,prev,good,24u);
            fifth=draw(hi.y>>5u,off+12u,prev,good,24u);
        }
        if (good) {
            cols[s][0]=ch.x+prev.x; cols[s][1]=ch.x+prev.y;
            cols[s][2]=ch.x+prev.z; cols[s][3]=ch.x+prev.w;
            cols[s][4]=ch.x+fifth; cols[s][5]=ch.x+sixth;
            return;
        }
    }
    // An unencodable ID must never be sent as valid data.
    cols[s][0]=0xffffffffu;
}
[numthreads(64,1,1)]
void main(uint3 wg:SV_GroupID, uint3 lid:SV_GroupThreadID) {
    uint s=lid.x>>5u, w=lid.x&31u, b=wg.x*2u+s;
    bool live=b<par[0];
    uint2 id=live ? ids[b] : uint2(0u);
    uint c=id.y&0xffffu, e=id.x;
    bool data=live && c<par[2];
    uint2 ch=uint2(0u);
    uint degree=0u;
    if (data) {
        ch=chunks[c];
        degree=tab[ch.y+4u];
        if (degree!=0u && w<2u) hashPair[s][w]=sampleHash(uint2(e,w),ch.y);
    }
    GroupMemoryBarrierWithGroupSync();
    if (degree!=0u && w==0u) choose(e,s,ch);
    GroupMemoryBarrierWithGroupSync();
    if (degree!=0u && cols[s][0]==0xffffffffu) {
        id=uint2(0u);
        data=false;
        live=false;
    }
    if (w<24u) {
        uint4 a=uint4(0u);
        if (data) {
            if (degree==0u) a=sym[ch.x*24u+w];
            else {
                [unroll] for (uint j=0u;j<5u;++j) a ^= sym[cols[s][j]*24u+w];
                if (degree==6u) a ^= sym[cols[s][5]*24u+w];
            }
        } else if (c==0xffffu && e<par[3]) a=sym[(par[1]+e)*24u+w];
        pay[s][4u*w]=a.x; pay[s][4u*w+1u]=a.y; pay[s][4u*w+2u]=a.z; pay[s][4u*w+3u]=a.w;
    }
    GroupMemoryBarrierWithGroupSync();
    if (b>=par[0]) return;
    for (uint j=w;j<94u;j+=32u) {
        uint v;
        if (j==0u) v=id.x;
        else if (j==1u) v=id.y;
        else if (j==2u) v=live ? (c==0xffffu ? par[5] : par[4]) : 0u;
        else v=pay[s][j-3u];
        outw[b*96u+j]=v;
    }
}
