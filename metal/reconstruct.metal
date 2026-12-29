// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Site { uint xy, shape, pigment, surface, link, reference; };
struct Args { uint n, start, count, groups, shift, patches, capacity, crcGroups; };
constant constexpr uint head = 0x80000000u;
constant constexpr uint slopes = 0x00ff00ffu;
constant constexpr uint low = 0xffffu;
constant constexpr uint tile = 512;
constant constexpr uint lanes = 32;
constant constexpr uint block = 256;
constant constexpr uint bins = 128;

// Segmented modular prefix. A reset on the right discards the incoming sum.
// Each slope lives in its own 16-bit lane. No cross-lane carry is possible.
inline uint join(uint a, uint b, uint mask) {
    return (b & head) ? b : ((a & head) | ((a+b) & mask));
}
inline uint prefix32(uint value, uint mask, uint lane) {
    for (uint distance=1; distance<32; distance*=2) {
        uint prior=simd_shuffle_up(value,ushort(distance));
        value=lane>=distance ? join(prior,value,mask) : value;
    }
    return value;
}
inline uint segmented(uint value,uint mask,threadgroup uint* sums,uint t) {
    uint s=t/32, lane=t%32;
    value=prefix32(value,mask,lane);
    if(lane==31) sums[s]=value;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if(s==0){
        uint total=prefix32(lane<tile/32?sums[lane]:0,mask,lane);
        if(lane<tile/32)sums[lane]=total;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    return s ? join(sums[s-1],value,mask) : value;
}
inline uint spread(uint v){return ((v>>16)&255)|((v>>8)&0xff0000);}
inline uint gather(uint v){return ((v&255)<<16)|((v&0xff0000)<<8);}
inline int2 xy(uint v){return int2(int(v&low), int(v>>16));}
kernel void slopeRuns(constant Args& u [[buffer(0)]],device const Site* p [[buffer(1)]],
                      device const uint* anchor [[buffer(2)]], device const uint* done [[buffer(3)]],
                      device uint* runs [[buffer(4)]], device uint* partial [[buffer(5)]],
                      uint i [[thread_position_in_grid]],uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint sums[tile/32];
    uint value=0;
    if(i<u.count){
        uint j=u.start+i;
        Site q=p[j];
        uint link=q.link&0xffffff;
        uint add=0;
        if(q.reference) add=head|spread(anchor[q.reference-1]);
        else if(link) add=head|spread(done[link-1]);
        else if(!i&&j) add=head|spread(done[j-1]);
        value=join(add,spread(q.surface),slopes);
    }
    value=segmented(value,slopes,sums,t);
    if(i<u.count)runs[i]=value;
    if(t==tile-1)partial[i/tile]=value;
}
// There are at most 2048 local segments, 4 per thread. Compute the
// exclusive incoming value for each without a serial pass over the sites.
kernel void carries(constant Args& u [[buffer(0)]],device uint* partial [[buffer(1)]],
                    uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint sums[tile/32];
    threadgroup uint scan[tile];
    uint s=4*t, mask=u.shift, a[4], v=0;
    for(uint j=0;j<4;j++){a[j]=v; if(s+j<u.groups)v=join(v,partial[s+j],mask);}
    scan[t]=segmented(v,mask,sums,t);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint carry=t?scan[t-1]:0;
    for(uint j=0;j<4;j++)if(s+j<u.groups)partial[s+j]=join(carry,a[j],mask);
}
inline uint getSlope(uint i, device const uint* runs,device const uint* partial) {
    return join(partial[i/tile],runs[i],slopes)&slopes;
}
kernel void depthRuns(constant Args& u [[buffer(0)]],device const Site* p [[buffer(1)]],
                      device uint* done [[buffer(2)]], device const uint* runs [[buffer(3)]],
                      device const uint* partial [[buffer(4)]], device uint* depth [[buffer(5)]],
                      device uint* zPartial [[buffer(6)]], uint i [[thread_position_in_grid]],
                      uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint sums[tile/32];
    uint value=0;
    if(i<u.count){
        uint j=u.start+i;
        Site q=p[j];
        uint parent=q.link&0xffffff;
        uint before=parent?parent:j;
        uint at=before?p[before-1].xy:0;
        uint dz=q.surface&low;
        uint prior=(parent||!i)&&before?done[before-1]:0;
        uint slope=parent||!i?spread(prior):getSlope(i-1,runs,partial);
        int2 delta=xy(q.xy)-xy(at);
        int2 grad=xy(slope)-128;
        int projected=(delta.x*grad.x+delta.y*grad.y)*3/50;
        uint d=(dz>>1)^(0u-(dz&1));
        value=(uint(projected)+d+prior)&low;
        if(parent)value|=head;
        done[j]=gather(getSlope(i,runs,partial));
    }
    value=segmented(value,low,sums,t);
    if(i<u.count)depth[u.start+i]=value;
    if(t==tile-1)zPartial[i/tile]=value;
}
inline uint sortKey(uint shape,uint z){return ((shape&7)<<16)|((~z)&low);}
kernel void finishDepth(constant Args& u [[buffer(0)]],device const Site* p [[buffer(1)]],
                        device uint* done [[buffer(2)]],device uint* pairs [[buffer(3)]],
                        device const uint* partial [[buffer(4)]],
                        uint i [[thread_position_in_grid]]) {
    if(i>=u.count)return;
    uint j=u.start+i;
    uint z=join(partial[i/tile],pairs[j],low)&low;
    done[j]|=z;
    pairs[j]=sortKey(p[j].shape,z);
}
kernel void hostDepth(constant Args& u [[buffer(0)]],device const Site* p [[buffer(1)]],
                      device uint* done [[buffer(2)]],device uint* pairs [[buffer(3)]],
                      uint i [[thread_position_in_grid]]) {
    if(i>=u.n)return;
    done[i]=p[i].surface;
    pairs[i]=sortKey(p[i].shape,p[i].surface);
}

// Three stable LSD passes on (group, inverted z). Per-SIMD-group bit
// masks give each equal digit its rank in input order, even on a tie.
kernel void rankBins(constant Args& u [[buffer(0)]],device const uint* pairs [[buffer(1)]],
                     device uint* histogram [[buffer(2)]], device uchar* rank [[buffer(3)]],
                     uint i [[thread_position_in_grid]],uint t [[thread_index_in_threadgroup]]) {
    threadgroup atomic_uint masks[(block/32)*bins];
    for(uint k=t;k<(block/32)*bins;k+=block)atomic_store_explicit(masks+k,0u,memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint digit=0, lane=t%32, s=t/32;
    if(i<u.n){
        digit=(pairs[i]>>(u.shift==0 ? 0u : 20u))&(bins-1);
        atomic_fetch_or_explicit(masks+s*bins+digit,1u<<lane,memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if(t<bins){
        uint count=0;
        for(uint j=0;j<block/32;j++)count+=popcount(atomic_load_explicit(masks+j*bins+t,memory_order_relaxed));
        histogram[t*u.groups+i/block]=count;
    }
    if(i<u.n){
        uint r=popcount(atomic_load_explicit(masks+s*bins+digit,memory_order_relaxed)&((1u<<lane)-1));
        for(uint j=0;j<s;j++)r+=popcount(atomic_load_explicit(masks+j*bins+digit,memory_order_relaxed));
        rank[i]=uchar(r);
    }
}
inline uint blockSum(uint value,threadgroup uint* sums,uint t) {
    uint s=t/32,lane=t%32;
    uint v=simd_prefix_exclusive_sum(value);
    if(lane==31)sums[s]=v+value;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if(!s){
        uint add=simd_prefix_exclusive_sum(lane<block/32?sums[lane]:0u);
        if(lane<block/32)sums[lane]=add;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    return v+sums[s];
}
kernel void binStarts(constant Args& u [[buffer(0)]],device uint* histogram [[buffer(1)]],
                      device uint* totals [[buffer(2)]],
                      uint d [[threadgroup_position_in_grid]],uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint sums[block/32];
    uint stride=(u.groups+block-1)/block, start=t*stride;
    uint limit=min(start+stride,u.groups);
    device uint* base=histogram+u.groups*d;
    uint count=0;
    for(uint i=start;i<limit;++i)count+=base[i];
    uint off=blockSum(count,sums,t);
    if(t==block-1)totals[d]=off+count;
    for(uint i=start;i<limit;++i){
        uint n=base[i]; base[i]=off; off+=n;
    }
}
kernel void digitStarts(device uint* totals [[buffer(0)]],uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint sums[block/32];
    uint off=blockSum(t<bins?totals[t]:0,sums,t);
    if(t<bins)totals[t]=off;
}
kernel void distribute(constant Args& u [[buffer(0)]],device const uint* src [[buffer(1)]],
                       device const uint* offsets [[buffer(2)]],device const uint* totals [[buffer(3)]],
                       device const uchar* rank [[buffer(4)]],device uint* dest [[buffer(5)]],
                       uint i [[thread_position_in_grid]]) {
    if(i>=u.n)return;
    uint kv=src[i];
    uint digit=(kv>>(u.shift==0 ? 0u : 20u))&(bins-1);
    uint j=totals[digit]+offsets[digit*u.groups+i/block]+uint(rank[i]);
    // After consuming seven of the nineteen bits, the unprocessed
    // digits and the original 20-bit ordinal fit in one 32-bit word.
    uint rest=u.shift==0 ? ((kv>>7)<<20)|i : ((kv>>27)<<20)|(kv&0xfffff);
    dest[j]=rest;
}
// After the last sort only the 20-bit ordinal remains. Tag a replacement
// with bit 31 and use the highest patch number for last-writer-wins.
kernel void exceptions(constant Args& u [[buffer(0)]],device const uint2* edits [[buffer(1)]],
                       device atomic_uint* ordered [[buffer(2)]],uint i [[thread_position_in_grid]]) {
    if(i<u.patches)atomic_fetch_max_explicit(ordered+edits[i].x,0x80000000u|i,memory_order_relaxed);
}

// All CRC operations are on the final ordered bytes. Four lookup tables
// per shift implement multiplication by a power of x modulo the CRC-32
// polynomial. A virtual zero prefix aligns the first partial group.
inline uint apply4(device const uint* table,uint v){
    return table[v&255]^table[256+((v>>8)&255)]^table[512+((v>>16)&255)]^table[768+(v>>24)];
}
inline uint crcScan(uint v,uint lane,uint level,uint steps,device const uint* table){
    for(uint k=0;k<steps;k++){
        uint left=simd_shuffle_up(v,ushort(1u<<k));
        if(lane>=(1u<<k))v^=apply4(table+4096+1024*(level+k),left);
    }
    return v;
}
inline void reduce(uint v,uint t,uint id,uint level,threadgroup uint* tmp,
                   device const uint* table,device uint* result){
    uint lane=t%32;
    v=crcScan(v,lane,level,5,table);
    if(lane==31)tmp[t/32]=v;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if(t<32){
        uint a=crcScan(lane<8?tmp[lane]:0,lane,level+5,3,table);
        if(lane==7)result[id]=a;
    }
}
inline float4 bytesRGBA(uint v){
    return float4(uint4(v,v>>8,v>>16,v>>24)&255u)*(1.f/255.f);
}
kernel void pack(constant Args& u [[buffer(0)]],device const Site* p [[buffer(1)]],
                 device const uint* done [[buffer(2)]],device const uint* sorted [[buffer(3)]],
                 device const uint2* edits [[buffer(4)]],
                 device const uint* table [[buffer(5)]],device uint* crc [[buffer(6)]],
                 texture2d<float,access::write> page [[texture(0)]],
                 uint i [[thread_position_in_grid]],uint t [[thread_index_in_threadgroup]]) {
    threadgroup uint partial[8];
    uint padding=u.crcGroups*block-u.n;
    uint dst=i<padding?u.capacity-padding+i:i-padding;
    uint4 record=uint4(0);
    uint value=0;
    if(dst<u.n){
        uint order=sorted[dst];
        uint j=(order&head)?edits[order&~head].y:order;
        Site q=p[j];
        uint s=q.shape, c=q.pigment, g=(c>>8)&255;
        record.x=q.xy;
        record.y=done[j];
        record.z=((s>>8)&low)|((c>>8)&0xff0000)|(s&0xff000000);
        record.w=((c+g)&255)|(g<<8)|((((c>>16)+g)&255)<<16)|(q.link&0xff000000);
        value=apply4(table,record.x^(dst?0u:~0u))^apply4(table+1024,record.y)
            ^apply4(table+2048,record.z)^apply4(table+3072,record.w);
    }
    uint2 uv=uint2(4*(dst%512),dst/512);
    page.write(bytesRGBA(record.x),uv);
    page.write(bytesRGBA(record.y),uv+uint2(1,0));
    page.write(bytesRGBA(record.z),uv+uint2(2,0));
    page.write(bytesRGBA(record.w),uv+uint2(3,0));
    if(i/block<u.crcGroups)reduce(value,t,i/block,0,partial,table,crc);
}
kernel void finishCRC(constant Args& u [[buffer(0)]],device const uint* crc [[buffer(1)]],
                      device const uint* table [[buffer(2)]],device uint* result [[buffer(3)]],
                      uint i [[thread_position_in_grid]],uint t [[thread_index_in_threadgroup]]){
    threadgroup uint partial[8];
    uint pad=u.groups*block-u.count;
    uint v=i<pad?0:crc[i-pad];
    reduce(v,t,i/block,u.shift,partial,table,result);
}
