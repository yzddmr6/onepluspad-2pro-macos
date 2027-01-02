// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
#include "ChargeContract.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static uint32_t fixed(unsigned mv, unsigned ma) { return (mv / 50) << 10 | ma / 10; }
static uint32_t pps(unsigned lo, unsigned hi, unsigned ma) { return 3u << 30 | (hi / 100) << 17 | (lo / 100) << 8 | ma / 50; }
static uint32_t fixedRdo(unsigned object, unsigned ma) { return object << 28 | (ma / 10) << 10 | ma / 10; }
static uint32_t ppsRdo(unsigned object, unsigned mv, unsigned ma) { return object << 28 | (mv / 20) << 9 | ma / 50; }
static void decoding() {
    uint32_t list[] = {fixed(5000,3000),fixed(9000,2000),pps(3300,11000,3000)};
    Sm8750ContractDecoded d;
    assert(sm8750_contract_decode(list,3,fixedRdo(2,1600),&d));
    assert(d.object==2 && d.protocol==SM8750_CONTRACT_FIXED && d.mv==9000 && d.ma==1600 && d.source_ma==2000);
    assert(sm8750_contract_decode(list,3,fixedRdo(2,1990),&d) && d.ma==1990);
    assert(!sm8750_contract_decode(list,3,fixedRdo(2,2010),&d));
    assert(!d.protocol && !d.mv && !d.ma);
    assert(!sm8750_contract_decode(list,3,fixedRdo(0,500),&d));
    assert(!sm8750_contract_decode(list,3,fixedRdo(4,500),&d));
    assert(!sm8750_contract_decode(list,8,fixedRdo(1,500),&d));
    assert(!sm8750_contract_decode(list,3,2u<<28 | 160u<<10 | 159u,&d));
    assert(sm8750_contract_decode(list,3,(2u<<28)|(1u<<27)|(160u<<10)|150u,&d));
    assert(!sm8750_contract_decode(list,3,(2u<<28)|(1u<<27)|(160u<<10)|161u,&d));
    assert(sm8750_contract_decode(list,3,ppsRdo(3,9020,1550),&d));
    assert(d.protocol==SM8750_CONTRACT_PPS && d.mv==9020 && d.ma==1550 && d.source_ma==3000);
    assert(sm8750_contract_decode(list,3,ppsRdo(3,3300,50),&d));
    assert(sm8750_contract_decode(list,3,ppsRdo(3,11000,3000),&d));
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,3280,500),&d));
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,11020,500),&d));
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,9000,3050),&d));
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,9000,0),&d));
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,9000,500)|(1u<<8),&d));
    list[2] |= 1u<<28; // EPR APDO is not PPS
    assert(!sm8750_contract_decode(list,3,ppsRdo(3,9000,500),&d));
}

struct Ppm {
    Sm8750ChargeContract c{};
    uint64_t now=10;
    uint64_t control=0;
    uint32_t status=(1u<<19)|(3u<<16);
    uint32_t rdo=fixedRdo(2,1600);
    uint32_t pdos[7]={fixed(5000,3000),fixed(9000,2000),pps(3300,11000,3000),fixed(12000,1500),fixed(15000,1500),0,0};
    unsigned count=5;
    uint16_t version=0x110;
    unsigned stage=0, reads=0, writes=0, acks=0, connectorAcks=0, snapshots=0;
    unsigned uors=0, uorBeforeVerify=0, errorReads=0, lastAckedCmd=0;
    uint64_t lastUor=0;
    int uorAction=0; // 0 accept (DFP->UFP), 1 reject with SM8750 latched CCI_ERROR, 2 CCI_NOT_SUPPORTED
    uint16_t errorStatus=1u<<3; // UCSI_ERROR_INCOMPATIBLE_PARTNER
    bool latchedError=false, firmwarePdoFeed=false;
    bool busy=false, shortStatus=false, changeOnVerify=false;
    bool transportError=false, ucsiError=false, echoControl=false, shortPayload=false, missingPdoFeature=false;
    uint64_t staleControl=0;
    unsigned completionDelay=0, pendingPolls=0;
    unsigned cciConnector=0, connectorCount=1;
    // These focused GET/ACK/error tests start with an initialized PPM. The
    // independent cold wire model in contract_init_host covers initialization.
    Ppm() { sm8750_contract_init(&c); sm8750_contract_link(&c,1); c.initialized=1; }
    int step() {
        if (firmwarePdoFeed && c.stage==Sm8750ContractVerify && !c.wire && !c.in_flight) {
            c.stage_pdos=uint8_t(count);
            for (unsigned i=0; i<count; ++i) c.stage_pdo[i]=pdos[i];
        }
        uint8_t request[SM8750_CONTRACT_REQUEST_MAX];
        auto n=sm8750_contract_next(&c,now,request); ++now;
        if (!n) { now+=200; return 0; }
        assert(sm8750_contract_u32(request)==SM8750_CONTRACT_OWNER && sm8750_contract_u32(request+4)==1);
        unsigned op=sm8750_contract_u32(request+8);
        if(op==SM8750_CONTRACT_WRITE) {
            ++writes;
            assert(n==(version<0x200 ? 64u:544u));
            unsigned prevCmd=control&255;
            control=uint64_t(sm8750_contract_u32(request+20)) | uint64_t(sm8750_contract_u32(request+24))<<32;
            pendingPolls=completionDelay;
            unsigned cmd=control&255;
            assert(cmd==4 || cmd==6 || cmd==9 || cmd==0x10 || cmd==0x12 || cmd==0x13);
            if(cmd==4) {
                ++acks; lastAckedCmd=prevCmd;
                if(control & (uint64_t(1)<<16)) { ++connectorAcks; cciConnector=0; status &= ~0xffffu; }
            } else if(cmd==9) {
                ++uors; lastUor=control;
                if(!c.stage_pdos) ++uorBeforeVerify;
            } else if(cmd==0x12) ++stage;
            else if(cmd==0x13) ++errorReads;
            uint8_t reply[16]={};
            sm8750_contract_put32(reply,SM8750_CONTRACT_OWNER); sm8750_contract_put32(reply+4,1); sm8750_contract_put32(reply+8,op);
            if(transportError) sm8750_contract_put32(reply+12,9);
            return sm8750_contract_receive(&c,now,reply,sizeof(reply));
        }
        assert(op==SM8750_CONTRACT_READ && n==12); ++reads;
        uint8_t response[544]={}; unsigned size=version<0x200 ? 64:544;
        sm8750_contract_put32(response,SM8750_CONTRACT_OWNER); sm8750_contract_put32(response+4,1); sm8750_contract_put32(response+8,op);
        response[12]=uint8_t(version); response[13]=uint8_t(version>>8);
        const auto readControl=echoControl?control:staleControl;
        sm8750_contract_put32(response+20,uint32_t(readControl)); sm8750_contract_put32(response+24,uint32_t(readControl>>32));
        uint8_t *msg=response+28;
        uint32_t cci=0;
        unsigned cmd=control&255;
        if(c.stage!=Sm8750ContractProbe) {
            if(pendingPolls) {
                --pendingPolls; // transport ACK precedes CCI completion; latched CCI_ERROR stays visible
                if(latchedError) cci|=1u<<30;
            } else if(busy) cci=1u<<28;
            else if(cmd==4) {
                // SM8750 charger_pd.elf ppm_proccess_acknowledge_command (0x6014d1dc):
                // CCI_ERROR clears only when acknowledging GET_ERROR_STATUS (0x13).
                if(lastAckedCmd==0x13) { latchedError=false; errorStatus=0; }
                cci=1u<<29 | (latchedError ? 1u<<30 : 0);
            } else {
                cci=1u<<31;
                if(cmd==6) { cci|=16u<<8; msg[0]=4; msg[4]=uint8_t(connectorCount); msg[5]=missingPdoFeature?0:16; }
                else if(cmd==9) {
                    if(uorAction==0) {
                        status=(status & ~(7u<<29)) | (2u<<29) | (1u<<11);
                        cciConnector=c.connector;
                    } else if(uorAction==1) {
                        latchedError=true; cci|=1u<<30;
                    } else {
                        cci|=1u<<25;
                    }
                } else if(cmd==0x12) {
                    cci|=(shortStatus?8u:9u)<<8;
                    sm8750_contract_put32(msg,status);
                    sm8750_contract_put32(msg+4,changeOnVerify&&c.stage==Sm8750ContractVerify ? fixedRdo(1,500) : rdo);
                } else if(cmd==0x10) {
                    unsigned offset=(control>>24)&255;
                    unsigned want=unsigned((control>>32)&3)+1;
                    unsigned available=count>offset ? count-offset:0;
                    if(available>want) available=want;
                    cci|=available*4<<8;
                    for(unsigned i=0;i<available;++i) sm8750_contract_put32(msg+4*i,pdos[offset+i]);
                } else if(cmd==0x13) {
                    cci|=16u<<8 | (latchedError ? 1u<<30 : 0);
                    msg[0]=uint8_t(errorStatus); msg[1]=uint8_t(errorStatus>>8);
                }
            }
        }
        if(ucsiError && c.stage!=Sm8750ContractProbe) cci|=1u<<30;
        if(shortPayload && c.stage!=Sm8750ContractProbe) cci=(cci&~0xff00u)|(17u<<8);
        cci|=cciConnector<<1;
        sm8750_contract_put32(response+16,cci);
        auto result=sm8750_contract_receive(&c,now,response,size);
        if(result==2) ++snapshots;
        return result;
    }
    void complete() {
        unsigned max=100;
        while(max-- && !snapshots && c.last_error!=SM8750_CONTRACT_TIMEOUT) {
            auto result=step(); if(result<0) return;
        }
        assert(max>0);
    }
};
static void protocol() {
    Ppm p; p.complete();
    assert(p.snapshots==1 && p.c.valid && p.c.status_valid && p.c.connected && p.c.sink && p.c.pd);
    assert(p.c.protocol==SM8750_CONTRACT_FIXED && p.c.mv==9000 && p.c.ma==1600 && p.c.pdos==5);
    assert(p.reads==11 && p.writes==10 && p.acks==5); // includes both PDO pages and status recheck
    assert(sm8750_contract_fresh(&p.c,p.now+14999));
    assert(!sm8750_contract_fresh(&p.c,p.now+15001));
    uint8_t request[544]; assert(!sm8750_contract_next(&p.c,p.now,request));
    auto gen=p.c.generation; auto seq=p.c.seq;
    sm8750_contract_refresh(&p.c); p.snapshots=0; p.complete();
    assert(p.c.generation==gen && p.c.seq==seq+1 && p.c.valid);
    p.rdo=ppsRdo(3,9020,1550); sm8750_contract_refresh(&p.c); p.snapshots=0; p.complete();
    assert(p.c.generation==gen+1 && p.c.seq==seq+2 && p.c.protocol==SM8750_CONTRACT_PPS && p.c.mv==9020 && p.c.ma==1550);
    gen=p.c.generation;
    p.status=1u<<19 | 1u<<16; p.rdo=0; sm8750_contract_refresh(&p.c); p.snapshots=0; p.complete();
    assert(p.c.status_valid && !p.c.valid && !p.c.pd && p.c.protocol==0 && p.c.mv==0 && p.c.pdos==0 && p.c.generation==gen+1);
    p.status=0; sm8750_contract_refresh(&p.c); p.snapshots=0; p.complete();
    assert(p.c.status_valid && !p.c.connected && !p.c.valid);
    Ppm v2; v2.version=0x200; v2.complete(); assert(v2.c.valid && v2.c.version==0x200);
    Ppm v21; v21.version=0x210; v21.complete(); assert(v21.c.valid);
}
static void invalidation() {
    Ppm p; p.complete(); auto gen=p.c.generation;
    uint8_t notify[24]={}; sm8750_contract_put32(notify,SM8750_CONTRACT_OWNER); sm8750_contract_put32(notify+4,2); sm8750_contract_put32(notify+8,SM8750_CONTRACT_NOTIFY);
    assert(sm8750_contract_receive(&p.c,p.now,notify,24)==1);
    auto previousSeq=p.c.seq; auto previousUpdated=p.c.updated_ms; auto previousWrites=p.writes;
    assert(p.c.valid && p.c.status_valid && p.c.notify_pending && p.c.generation==gen && p.c.pdos && p.c.ma);
    assert(!sm8750_contract_fresh(&p.c,p.now));
    assert(p.step()==2); // delayed final ACK_COMPLETE notification: CCI only, no new GET/ACK
    assert(p.c.valid && !p.c.notify_pending && p.c.stage==Sm8750ContractIdle);
    assert(p.c.generation==gen && p.c.seq==previousSeq && p.c.updated_ms==previousUpdated && p.writes==previousWrites);
    assert(sm8750_contract_fresh(&p.c,p.now));
    assert(sm8750_contract_receive(&p.c,p.now,notify,24)==1);
    p.cciConnector=1;
    assert(p.step()==2);
    assert(!p.c.valid && !p.c.status_valid && !p.c.notify_pending && p.c.generation==gen+1 && !p.c.pdos && !p.c.ma);
    assert(p.c.stage==Sm8750ContractStatus);
    p.snapshots=0; p.complete(); assert(p.c.valid && p.connectorAcks==1);
    sm8750_contract_link(&p.c,0); assert(!p.c.valid && !p.c.status_valid && !p.c.pdos);
    uint8_t request[544]; assert(!sm8750_contract_next(&p.c,p.now,request));
    Ppm malformed; malformed.shortStatus=true; malformed.complete();
    assert(!malformed.c.valid && !malformed.c.status_valid && malformed.c.last_error==SM8750_CONTRACT_PAYLOAD);
    Ppm changed; changed.changeOnVerify=true; changed.complete();
    assert(!changed.c.valid && !changed.c.status_valid && changed.c.last_error==SM8750_CONTRACT_CHANGED);
    Ppm shortPdo; shortPdo.pdos[4]=0; shortPdo.complete();
    assert(!shortPdo.c.valid && shortPdo.c.last_error==SM8750_CONTRACT_PAYLOAD);
    Ppm badObject; badObject.rdo=fixedRdo(6,500); badObject.complete();
    assert(!badObject.c.valid && badObject.c.status_valid && badObject.c.last_error==SM8750_CONTRACT_RDO);
    Ppm source; source.status|=1u<<20; source.complete();
    assert(source.c.status_valid && !source.c.valid && !source.c.sink && !source.c.last_error); // we provide: no RDO of ours to decode
    Ppm timeout; assert(sm8750_contract_next(&timeout.c,10,request)==12);
    assert(!sm8750_contract_next(&timeout.c,1510,request));
    assert(timeout.c.quarantined && timeout.c.last_error==SM8750_CONTRACT_TIMEOUT);
    auto seq=timeout.c.seq;
    uint8_t late[64]={}; sm8750_contract_put32(late,SM8750_CONTRACT_OWNER); sm8750_contract_put32(late+4,1); sm8750_contract_put32(late+8,SM8750_CONTRACT_READ); late[12]=0x10; late[13]=1;
    assert(sm8750_contract_receive(&timeout.c,1511,late,64)==0 && timeout.c.seq==seq);
    sm8750_contract_refresh(&timeout.c); assert(!sm8750_contract_next(&timeout.c,1600,request));
    sm8750_contract_link(&timeout.c,1); timeout.c.initialized=1; timeout.now=2000; timeout.complete(); assert(timeout.c.valid);
    Ppm truncated; assert(sm8750_contract_next(&truncated.c,10,request)==12);
    assert(sm8750_contract_receive(&truncated.c,11,late,63)==-1);
    assert(!truncated.c.valid && truncated.c.quarantined);
    Ppm wrongVersion; assert(sm8750_contract_next(&wrongVersion.c,10,request)==12); late[12]=0;late[13]=3;
    assert(sm8750_contract_receive(&wrongVersion.c,11,late,64)==-1 && wrongVersion.c.last_error==SM8750_CONTRACT_VERSION);
    Ppm reject; reject.step(); reject.transportError=true; assert(reject.step()==-1);
    assert(reject.c.last_error==SM8750_CONTRACT_RETURN && !reject.c.valid);
    Ppm ppmError; ppmError.step(); ppmError.step(); ppmError.ucsiError=true; assert(ppmError.step()==-1);
    assert(ppmError.c.last_error==SM8750_CONTRACT_CCI);
    Ppm echo; echo.echoControl=true; echo.complete(); assert(echo.c.valid); // echo is permitted, never required
    Ppm payload; payload.step(); payload.step(); payload.shortPayload=true; assert(payload.step()==1);
    payload.shortPayload=false; payload.complete(); // drain the rejected command before stopping
    assert(payload.c.last_error==SM8750_CONTRACT_CAPABILITY && payload.c.quarantined && payload.acks==1);
    Ppm feature; feature.missingPdoFeature=true; feature.complete();
    assert(feature.c.status_valid && feature.c.pd && !feature.c.valid && !feature.c.pdos);
    assert(feature.c.last_error==SM8750_CONTRACT_RDO); // status is useful, PD authority remains withheld
    Ppm count; count.connectorCount=2; count.complete();
    assert(count.c.cap_connectors==2 && count.c.valid && count.c.status_valid);
    Ppm connector; connector.cciConnector=2; assert(connector.step()==-1);
    assert(connector.c.last_error==SM8750_CONTRACT_CCI && !connector.c.valid && !connector.acks);
    Ppm connectorChange; connectorChange.step(); connectorChange.step(); connectorChange.cciConnector=2;
    assert(connectorChange.step()==-1);
    assert(connectorChange.c.last_error==SM8750_CONTRACT_CCI && !connectorChange.c.valid && !connectorChange.acks);
    Ppm notifyCommand; notifyCommand.step(); notifyCommand.step();
    auto initialGeneration=notifyCommand.c.generation;
    assert(sm8750_contract_receive(&notifyCommand.c,notifyCommand.now,notify,24)==1);
    assert(notifyCommand.c.generation==initialGeneration); // command completion notify alone is not a detach
    auto notifyTargetSeq=notifyCommand.c.seq+1;
    for(unsigned i=0; i<100 && notifyCommand.c.seq<notifyTargetSeq; ++i) assert(notifyCommand.step()>=0);
    assert(notifyCommand.c.valid && notifyCommand.c.generation==initialGeneration && notifyCommand.c.seq==notifyTargetSeq);
    Ppm stale; stale.complete(); auto previousGeneration=stale.c.generation;
    sm8750_contract_refresh(&stale.c); stale.snapshots=0; stale.shortStatus=true; stale.complete();
    assert(!stale.c.valid && !stale.c.status_valid && !stale.c.pdos && !stale.c.ma && stale.c.generation==previousGeneration);
    Ppm sourceChange; sourceChange.complete(); previousGeneration=sourceChange.c.generation;
    sourceChange.pdos[1]=fixed(9000,1800); sm8750_contract_refresh(&sourceChange.c); sourceChange.snapshots=0; sourceChange.complete();
    assert(sourceChange.c.valid && sourceChange.c.source_ma==1800 && sourceChange.c.generation==previousGeneration+1);
    Ppm active; active.complete();
    auto activeSeq=active.c.seq, activeGen=active.c.generation; auto activeUpdated=active.c.updated_ms;
    sm8750_contract_refresh(&active.c); assert(active.step()==1); // periodic status GET written, no CCI yet
    auto activeCommand=active.c.command; auto activeWrites=active.writes;
    assert(active.c.stage==Sm8750ContractStatus && active.c.wire==2);
    assert(sm8750_contract_receive(&active.c,active.now,notify,24)==1);
    auto activeNotifyMs=active.c.notify_ms;
    assert(active.c.notify_pending && active.c.stage==Sm8750ContractStatus && active.c.command==activeCommand);
    assert(active.c.valid && !sm8750_contract_fresh(&active.c,active.now));
    assert(active.c.seq==activeSeq && active.c.generation==activeGen && active.c.updated_ms==activeUpdated);
    assert(active.step()==2); // next non-BUSY CCI resolves notification mid-GET
    assert(!active.c.notify_pending && active.c.stage==Sm8750ContractAck && active.c.valid);
    assert(active.writes==activeWrites && active.c.seq==activeSeq && active.c.updated_ms==activeUpdated);
    assert(sm8750_contract_fresh(&active.c,active.now));
    for(unsigned i=0; i<100 && active.c.seq==activeSeq; ++i) assert(active.step()>=0);
    assert(active.c.seq==activeSeq+1 && active.c.generation==activeGen);
    Ppm activeBusy; activeBusy.complete(); sm8750_contract_refresh(&activeBusy.c); assert(activeBusy.step()==1);
    assert(sm8750_contract_receive(&activeBusy.c,activeBusy.now,notify,24)==1);
    activeNotifyMs=activeBusy.c.notify_ms; activeCommand=activeBusy.c.command; activeUpdated=activeBusy.c.updated_ms;
    activeBusy.busy=true; activeBusy.cciConnector=127; activeBusy.shortPayload=true; activeBusy.ucsiError=true;
    assert(activeBusy.step()==1 && activeBusy.c.notify_pending && activeBusy.c.command==activeCommand);
    activeBusy.now+=200;
    assert(sm8750_contract_receive(&activeBusy.c,activeBusy.now,notify,24)==1);
    assert(activeBusy.c.notify_ms==activeNotifyMs && activeBusy.c.updated_ms==activeUpdated);
    assert(activeBusy.step()==1 && activeBusy.c.notify_pending);
    assert(!sm8750_contract_next(&activeBusy.c,activeNotifyMs+5000,request));
    assert(activeBusy.c.quarantined && !activeBusy.c.valid && activeBusy.c.last_error==SM8750_CONTRACT_TIMEOUT);
    Ppm activeConnector; activeConnector.complete(); activeGen=activeConnector.c.generation;
    sm8750_contract_refresh(&activeConnector.c); assert(activeConnector.step()==1);
    assert(sm8750_contract_receive(&activeConnector.c,activeConnector.now,notify,24)==1);
    activeConnector.cciConnector=1; assert(activeConnector.step()==2);
    assert(!activeConnector.c.valid && !activeConnector.c.notify_pending && activeConnector.c.generation==activeGen+1);
    Ppm notifyError; notifyError.complete();
    assert(sm8750_contract_receive(&notifyError.c,notifyError.now,notify,24)==1);
    notifyError.ucsiError=true; assert(notifyError.step()==-1);
    assert(!notifyError.c.valid && !notifyError.c.status_valid && !notifyError.c.notify_pending && notifyError.c.last_error==SM8750_CONTRACT_CCI);
    Ppm notifyTimeout; notifyTimeout.complete(); previousGeneration=notifyTimeout.c.generation;
    assert(sm8750_contract_receive(&notifyTimeout.c,notifyTimeout.now,notify,24)==1);
    auto firstNotify=notifyTimeout.c.notify_ms;
    notifyTimeout.now+=4000;
    assert(sm8750_contract_receive(&notifyTimeout.c,notifyTimeout.now,notify,24)==1);
    assert(notifyTimeout.c.notify_ms==firstNotify); // storms cannot extend unknown-state authorization suspension
    assert(!sm8750_contract_next(&notifyTimeout.c,firstNotify+5000,request));
    assert(!notifyTimeout.c.valid && !notifyTimeout.c.status_valid && notifyTimeout.c.quarantined &&
           !notifyTimeout.c.notify_pending && notifyTimeout.c.last_error==SM8750_CONTRACT_TIMEOUT && notifyTimeout.c.generation==previousGeneration);
    Ppm notifyBusy; notifyBusy.complete(); previousGeneration=notifyBusy.c.generation;
    assert(sm8750_contract_receive(&notifyBusy.c,notifyBusy.now,notify,24)==1);
    notifyBusy.busy=true; notifyBusy.cciConnector=127; notifyBusy.shortPayload=true; notifyBusy.ucsiError=true;
    assert(notifyBusy.step()==1 && notifyBusy.c.notify_pending && notifyBusy.c.generation==previousGeneration);
    assert(!sm8750_contract_fresh(&notifyBusy.c,notifyBusy.now)); // BUSY makes all remaining CCI fields non-authoritative
    assert(!sm8750_contract_next(&notifyBusy.c,notifyBusy.c.notify_ms+5000,request));
    assert(notifyBusy.c.last_error==SM8750_CONTRACT_TIMEOUT && !notifyBusy.c.valid);
    Ppm busy; busy.step(); busy.step(); busy.step(); busy.busy=true; busy.step();
    assert(busy.c.wire==2);
    assert(!sm8750_contract_next(&busy.c,busy.now+6000,request));
    assert(busy.c.quarantined && busy.c.last_error==SM8750_CONTRACT_TIMEOUT);
    // A connector change arriving during the final command-only ACK must defer commit and re-query status.
    Ppm ackEvent; ackEvent.complete();
    auto seqBefore=ackEvent.c.seq, genBefore=ackEvent.c.generation;
    sm8750_contract_refresh(&ackEvent.c);
    for(unsigned i=0; i<100 && (ackEvent.c.stage!=Sm8750ContractAck || ackEvent.c.next_stage!=Sm8750ContractCommit || ackEvent.c.wire!=2); ++i)
        assert(ackEvent.step()>=0);
    assert(ackEvent.c.stage==Sm8750ContractAck && ackEvent.c.next_stage==Sm8750ContractCommit && ackEvent.c.wire==2);
    ackEvent.cciConnector=1;
    assert(ackEvent.step()==2);
    assert(!ackEvent.c.valid && ackEvent.c.connector_event && ackEvent.c.stage==Sm8750ContractStatus);
    assert(ackEvent.c.seq==seqBefore && ackEvent.c.generation==genBefore+1);
    assert(sm8750_contract_next(&ackEvent.c,ackEvent.now,request));
    assert((sm8750_contract_u32(request+20)&255u)==0x12u);
}
static void asynchronousNonPd() {
    const unsigned modes[]={1,2,4,5};
    for(unsigned mode : modes) {
        Ppm p; p.status=1u<<19 | mode<<16; p.rdo=0;
        p.staleControl=0xfeed01000012ull; p.completionDelay=1;
        p.complete();
        assert(p.c.status_valid && p.c.connected && p.c.sink && !p.c.pd && !p.c.valid);
        assert(!p.c.quarantined && !p.c.failures && !p.c.last_error && p.c.seq==1);
        assert(!p.c.rdo && !p.c.pdos && !p.c.mv && !p.c.ma && !p.c.protocol);
        assert(p.c.control_readback==p.staleControl && p.writes==4 && p.acks==2);
        assert(sm8750_contract_status_fresh(&p.c,p.now) && !sm8750_contract_fresh(&p.c,p.now));
        auto seq=p.c.seq, gen=p.c.generation; auto sampled=p.c.updated_ms;
        assert(!sm8750_contract_status_fresh(&p.c,sampled+15001));
        p.now+=5000; sm8750_contract_refresh(&p.c); p.snapshots=0; p.complete();
        assert(p.c.seq==seq+1 && p.c.updated_ms>sampled && p.c.generation==gen);
        uint8_t notify[24]={}; sm8750_contract_put32(notify,SM8750_CONTRACT_OWNER);
        sm8750_contract_put32(notify+8,SM8750_CONTRACT_NOTIFY);
        assert(sm8750_contract_receive(&p.c,p.now,notify,24)==1);
        assert(!sm8750_contract_status_fresh(&p.c,p.now));
        p.cciConnector=1; p.snapshots=0;
        for(unsigned i=0;i<100 && p.c.seq==seq+1;++i) assert(p.step()>=0);
        assert(p.c.seq==seq+2 && p.c.generation==gen+1 && !p.c.pd && p.c.status_valid);
        assert(p.connectorAcks==1 && sm8750_contract_status_fresh(&p.c,p.now));
    }
    Ppm retry; retry.step(); retry.step(); retry.ucsiError=true; assert(retry.step()==-1);
    assert(!retry.c.quarantined && !retry.c.status_valid);
    retry.ucsiError=false; retry.now+=5000; sm8750_contract_refresh(&retry.c); retry.complete();
    assert(retry.c.valid && !retry.c.last_error && retry.c.seq==1);
    // A command that never completes retains its deadline, without new GETs.
    Ppm stuck; stuck.step(); stuck.step(); stuck.completionDelay=100;
    stuck.pendingPolls=100; auto writes=stuck.writes; auto deadline=stuck.c.command_ms+5000;
    assert(stuck.step()==1 && stuck.c.cci==0 && !stuck.c.quarantined);
    uint8_t request[544]; assert(!sm8750_contract_next(&stuck.c,deadline,request));
    assert(stuck.c.quarantined && stuck.c.last_error==SM8750_CONTRACT_TIMEOUT && stuck.writes==writes && !stuck.c.status_valid);
}
static void dataRoleSwap() {
    constexpr uint32_t kPdSinkDfp = (1u<<29) | (1u<<21) | (1u<<19) | (3u<<16);
    constexpr uint32_t kNonPdDfp = (1u<<29) | (1u<<21) | (1u<<19) | (1u<<16);

    // 1. Default / development gadget mode (prefer_dfp off): never requests SET_UOR.
    Ppm off; off.status=kPdSinkDfp; off.complete();
    assert(off.uors==0 && off.c.valid && (off.c.status_raw[3]>>5)==1u);

    // 2. Dual-role PD partner on SM8750 firmware-PDO path (#1344 iPhone 0x2701905a / #1263 PD DP monitor):
    // SET_UOR(DFP) runs before Verify/PDO fetch, commits UFP (partnerType 2) in one snapshot, and survives relink.
    Ppm fw; fw.missingPdoFeature=true; fw.firmwarePdoFeed=true;
    sm8750_contract_allow_firmware_pdos(&fw.c,1);
    sm8750_contract_prefer_dfp(&fw.c,1);
    sm8750_contract_link(&fw.c,1); fw.c.initialized=1;
    fw.status=kPdSinkDfp | (1u<<14);
    fw.pdos[0]=0x2701905au; fw.count=1; fw.rdo=fixedRdo(1,900);
    fw.cciConnector=1;
    fw.complete();
    assert(fw.uors==1 && fw.uorBeforeVerify==1 && fw.lastUor==0x02810009ull);
    assert(fw.snapshots==1 && fw.c.valid && fw.c.sink && fw.c.pd && fw.c.mv==5000 && fw.c.ma==900);
    assert((fw.c.status_raw[3]>>5)==2u && fw.connectorAcks==2 && !fw.c.connector_event);
    sm8750_contract_refresh(&fw.c); fw.snapshots=0; fw.complete();
    assert(fw.uors==1 && fw.c.valid && (fw.c.status_raw[3]>>5)==2u);

    // 3. Dual-role PD partner on UCSI GET_PDOS path (UCSI 1.1 and 2.0).
    const uint16_t versions[] = {0x110, 0x200};
    for (uint16_t ver : versions) {
        Ppm ucsi; ucsi.version=ver; sm8750_contract_prefer_dfp(&ucsi.c,1);
        ucsi.status=kPdSinkDfp; ucsi.complete();
        assert(ucsi.uors==1 && ucsi.uorBeforeVerify==1 && ucsi.c.valid && (ucsi.c.status_raw[3]>>5)==2u);
    }

    // 4. Non-DRD PD charger or computer rejecting DR_Swap: drains latched CCI_ERROR via GET_ERROR_STATUS (0x13)
    // without failing or retrying across refreshes or voltage steps, then resets cleanly on detach.
    Ppm rej; rej.missingPdoFeature=true; rej.firmwarePdoFeed=true; rej.completionDelay=1;
    sm8750_contract_allow_firmware_pdos(&rej.c,1);
    sm8750_contract_prefer_dfp(&rej.c,1);
    rej.uorAction=1; rej.errorStatus=1u<<10; // UCSI_ERROR_PARTNER_REJECTED_SWAP
    rej.status=kPdSinkDfp | (1u<<14); rej.cciConnector=1;
    rej.complete();
    assert(rej.uors==1 && rej.errorReads==1 && !rej.latchedError);
    assert(rej.c.valid && !rej.c.quarantined && !rej.c.failures && rej.c.last_error==SM8750_CONTRACT_OK);
    assert((rej.c.status_raw[3]>>5)==1u);
    // Periodic refresh and RDO step (5V -> 9V) on the same attachment must not re-send SET_UOR.
    sm8750_contract_refresh(&rej.c); rej.snapshots=0; rej.complete();
    assert(rej.uors==1 && rej.errorReads==1 && rej.c.valid);
    rej.rdo=fixedRdo(2,1800); sm8750_contract_refresh(&rej.c); rej.snapshots=0; rej.complete();
    assert(rej.uors==1 && rej.c.valid && rej.c.ma==1800);
    // Detach resets per-attachment latch so the next dual-role PD partner swaps to DFP.
    rej.status=1u<<14; rej.rdo=0; rej.cciConnector=1;
    sm8750_contract_refresh(&rej.c); rej.snapshots=0; rej.complete();
    assert(rej.c.status_valid && !rej.c.connected && rej.uors==1);
    rej.uorAction=0; rej.status=kPdSinkDfp | (1u<<14); rej.rdo=fixedRdo(2,1600); rej.cciConnector=1;
    sm8750_contract_refresh(&rej.c); rej.snapshots=0; rej.complete();
    assert(rej.uors==2 && rej.c.valid && (rej.c.status_raw[3]>>5)==2u);

    // 5. Coalesced fast unplug+replug (CONNECT_CHANGE 1<<14 with connector_event after a committed reject) resets latch.
    Ppm fast; sm8750_contract_prefer_dfp(&fast.c,1);
    fast.uorAction=1; fast.status=kPdSinkDfp | (1u<<14); fast.cciConnector=1;
    fast.complete();
    assert(fast.uors==1 && fast.c.valid && (fast.c.status_raw[3]>>5)==1u);
    fast.uorAction=0; fast.status=kPdSinkDfp | (1u<<14); fast.cciConnector=1;
    uint8_t notify[24]={}; sm8750_contract_put32(notify,SM8750_CONTRACT_OWNER);
    sm8750_contract_put32(notify+4,2); sm8750_contract_put32(notify+8,SM8750_CONTRACT_NOTIFY);
    assert(sm8750_contract_receive(&fast.c,fast.now,notify,24)==1);
    fast.snapshots=0;
    for(unsigned i=0; i<100 && (fast.c.status_raw[3]>>5)!=2u; ++i) assert(fast.step()>=0);
    assert(fast.uors==2 && fast.c.valid && (fast.c.status_raw[3]>>5)==2u);

    // 6. PPM returning CCI_NOT_SUPPORTED falls back cleanly without GET_ERROR_STATUS or retry loop.
    Ppm unsup; sm8750_contract_prefer_dfp(&unsup.c,1);
    unsup.uorAction=2; unsup.status=kPdSinkDfp; unsup.complete();
    assert(unsup.uors==1 && unsup.errorReads==0 && unsup.c.valid && (unsup.c.status_raw[3]>>5)==1u);

    // 7. Non-PD PC connection and OTG power source never request SET_UOR even with prefer_dfp enabled.
    Ppm pc; sm8750_contract_prefer_dfp(&pc.c,1);
    pc.status=kNonPdDfp; pc.rdo=0; pc.complete();
    assert(pc.uors==0 && pc.c.status_valid && !pc.c.pd);
    Ppm otg; sm8750_contract_prefer_dfp(&otg.c,1);
    otg.status=kPdSinkDfp | (1u<<20); otg.rdo=0; otg.complete();
    assert(otg.uors==0 && otg.c.status_valid && !otg.c.sink);
}
int main() { decoding(); protocol(); invalidation(); asynchronousNonPd(); dataRoleSwap(); std::puts("charge contract: fixed/PPS, zero/stale CONTROL, asynchronous CCI/ACK, fresh non-PD refresh/events, UOR swap and timeout quarantine PASS"); }
