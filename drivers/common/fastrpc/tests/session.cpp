// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include "../FastRpcSession.h"

struct Tx {
    FrpcWriter writer{
        [](uint8_t *a, uint32_t n) {memset(a, 0, n);},
        [](uint8_t *a, uint32_t v) {frpc_put(a,v,4);},
        [](uint8_t *a, uint64_t v) {frpc_put(a,v,8);}
    };
    FrpcInvoke last{};
    bool accept = true;
    bool send(const uint8_t *p, unsigned n) {return accept && frpc_decode(p,n,&last);}
};

int main() {
    Tx tx;
    uint8_t wire[41]{}, page[4096]{}, ctrl[4096]{}, reply[12]{};
    FrpcInvoke v{1,2,3,4,5,6,7}, parsed{};
    assert(!frpc_encode(wire,39,&v) && frpc_encode(wire+1,40,&v));
    const uint8_t expected[40] = {1,0,0,0,2,0,0,0,3,0,0,0,0,0,0,0,4,0,0,0,5,0,0,0,6,0,0,0,0,0,0,0,7};
    assert(!memcmp(expected,wire+1,40) && !frpc_decode(wire,41,&parsed));
    assert(frpc_decode(wire+1,40,&parsed) && parsed.sc == 5 && parsed.size == 7);
    FrpcArg arg{4094,4};
    assert(!frpc_metadata(page,4096,&tx.writer,3,0xfffff000,8192,&arg,1));
    assert(!frpc_metadata(page,4096,&tx.writer,3,0x2000,4096,&arg,1));
    assert(!frpc_metadata(page,4096,&tx.writer,3,0x2000,8192,&arg,UINT32_MAX));
    assert(frpc_metadata(page,4096,&tx.writer,3,0x2000,8192,&arg,1));
    assert(frpc_get(page,8)==0x2ffe && frpc_get(page+24,8)==0x300002000ull && frpc_get(page+32,8)==8192);

    FastRpcSession<1> session;
    FastRpcLease buf{0x2000,4096,page}, control{0x4000,4096,ctrl};
    auto call = [&] {return session.invoke(tx,buf,4,0,nullptr,0);};
    int32_t result = 99;
    auto done = [&](uint64_t generation, uint64_t ctx, int rc=0) {
        frpc_put(reply,ctx,8);
        frpc_put(reply+8,rc,4);
        return session.complete(generation,reply,12,result);
    };
    assert(!call() && !session.attached(1,7,2,3,false));
    assert(session.attached(1,7,2,3,true));
    tx.accept = false;
    assert(!call() && !buf.busy);
    tx.accept = true;
    assert(call() && !call());
    auto first = tx.last.ctx;
    buf.clientGone = true;
    assert(!buf.reclaimable() && !done(1,first) && buf.reclaimable() && result == 99);
    buf = {0x2000,4096,page};
    assert(call() && !done(1,first) && buf.busy);
    auto fresh = tx.last.ctx;
    assert(!done(2,fresh) && !done(1,fresh & 0xfff) && buf.busy);
    assert(done(1,fresh,-7) && result == -7 && !done(1,fresh));
    assert(call());
    auto outstanding = tx.last.ctx;
    uint8_t malformed[13]{};
    frpc_put(malformed,outstanding,8);
    assert(!session.complete(1,malformed,11,result) && !session.complete(1,malformed,13,result) && buf.busy);
    assert(session.clientDied(tx,control) && !session.clientDied(tx,control) && !call());
    frpc_put(malformed,tx.last.ctx,8);
    assert(!session.complete(1,malformed,13,result) && control.busy && buf.busy);
    assert(tx.last.pid == 0 && tx.last.handle == 1 && tx.last.sc == 0x01010000);
    assert(frpc_get(ctrl+4092,4)==7 && !buf.reclaimable() && !control.reclaimable());
    assert(!done(1,tx.last.ctx) && control.reclaimable() && !session.drained());
    assert(!done(1,outstanding) && buf.reclaimable() && session.drained());
    assert(!session.attached(1,7,2,3,true) && session.attached(2,7,2,3,true));
    buf = {0x2000,4096,page};
    control = {0x4000,4096,ctrl};
    assert(call() && session.clientDied(tx,control));
    session.timeout();
    assert(!done(2,tx.last.ctx) && !session.drained());
    session.remoteStopped(1);
    assert(!buf.reclaimable() && !control.reclaimable());
    session.remoteStopped(2);
    assert(buf.reclaimable() && control.reclaimable() && session.drained());

    uint8_t arena[4097]{};
    buf = {0x2000,4096,arena};
    control = {0x4000,4096,arena+1};
    assert(session.attached(3,7,2,3,true) && call());
    memset(arena,0x5a,sizeof arena);
    assert(!session.clientDied(tx,control) && buf.busy && !control.busy);
    for (auto b : arena) assert(b==0x5a);
    session.remoteStopped(3);
    assert(buf.reclaimable());

    // Scattered IOVA metadata encoding for INIT_CREATE_UNSIGNED (4 args across distinct mappings).
    uint8_t meta[FrpcPage]{};
    const FrpcWriter w = {
        [](uint8_t *p, uint32_t n) { memset(p, 0, n); },
        [](uint8_t *p, uint32_t v) { frpc_put(p, v, 4); },
        [](uint8_t *p, uint64_t v) { frpc_put(p, v, 8); },
    };
    const FrpcScatteredArg sargs[4] = {
        {0x20001400u, 24u},
        {0x20001440u, 10u},
        {0x20010000u, 8192u},
        {0x20001480u, 16u},
    };
    assert(frpc_metadata_scattered(meta, 0x400u, &w, 2u, sargs, 4u) == 1);
    assert(frpc_get(meta + 0, 8) == 0x20001400u && frpc_get(meta + 8, 8) == 24u);
    assert(frpc_get(meta + 32, 8) == 0x20010000u && frpc_get(meta + 40, 8) == 8192u);
    // Pages array starts at 4*16 + 4*8 = 96; arg[2] page entry is at 96 + 2*16 = 128.
    assert(frpc_get(meta + 128, 8) == ((2ull << 32) | 0x20010000u) && frpc_get(meta + 136, 8) == 8192u);
    const FrpcScatteredArg badArg[1] = {{0u, 16u}};
    assert(frpc_metadata_scattered(meta, 0x400u, &w, 2u, badArg, 1u) == 0);
}
