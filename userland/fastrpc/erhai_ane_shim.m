/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room userspace bridge shim (liberhai_ane_shim.dylib) that transparently
 * routes unmodified CoreML MLModel (MLComputeUnits.cpuAndNeuralEngine / .all)
 * through _ANEVirtualClient -> AppleVirtIONeuralEngineDevice -> erhai-npud ->
 * SM8750 Hexagon v79 CDSP (6x128B HVX), with zero SIP disable and zero Apple
 * binary modification.
 */

#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#import <sys/mman.h>
#import <sys/sysctl.h>
#import <sys/socket.h>
#import <sys/un.h>
#import <dlfcn.h>
#import <fcntl.h>
#import <pthread.h>
#import <stdint.h>
#import <stdlib.h>
#import <string.h>
#import <unistd.h>

#include "erhai_npud_proto.h"

extern CFDataRef IOCFSerialize(CFTypeRef object, CFOptionFlags options);
extern CFTypeRef IOCFUnserialize(const char *buffer, CFAllocatorRef allocator,
                                 CFOptionFlags options, CFStringRef *errorString);

#define DYLD_INTERPOSE(_replacement, _replacee) \
    __attribute__((used)) static struct { const void *replacement; const void *replacee; } \
    _interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = { \
        (const void *)(unsigned long)&_replacement, (const void *)(unsigned long)&_replacee \
    };

typedef struct {
    uint32_t cnn_id;
    int      fd;
    uint32_t size;
    uint32_t in_off;
    uint32_t out_off;
    uint32_t in_bytes;
    uint32_t out_elems;
    void    *base;
} ane_shm_slot_t;

#define ANE_MAX_SHM_SLOTS 8

static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static io_connect_t    gAneConn = 0;
static int             gNpudFd = -1;
static uint32_t        gReqId = 1u;
static uint64_t        gEvalCount = 0;
static uint64_t        gTotalDspTicks = 0;
static uint64_t        gTotalHmxTiles = 0;
static uint32_t        gLastThreadsUsed = 0;
static uint32_t        gLastUsedHvx = 0;
static uint32_t        gLastUsedHmx = 0;
static uint32_t        gUsedShm = 0;
static ane_shm_slot_t  gShmSlots[ANE_MAX_SHM_SLOTS];
static NSMutableDictionary<NSNumber *, NSDictionary *> *gModelAttrsMap = nil;
static NSMutableDictionary<NSNumber *, NSNumber *>     *gModelOutStrideMap = nil;

static ane_shm_slot_t *findShmSlotLocked(uint32_t cnnId) {
    if (cnnId == 0u) return NULL;
    for (int i = 0; i < ANE_MAX_SHM_SLOTS; ++i) {
        if (gShmSlots[i].cnn_id == cnnId && gShmSlots[i].base) return &gShmSlots[i];
    }
    return NULL;
}

static void detachShmSlotLocked(uint32_t cnnId) {
    for (int i = 0; i < ANE_MAX_SHM_SLOTS; ++i) {
        if (gShmSlots[i].cnn_id == cnnId) {
            if (gShmSlots[i].base && gShmSlots[i].base != MAP_FAILED) {
                munmap(gShmSlots[i].base, gShmSlots[i].size);
            }
            if (gShmSlots[i].fd >= 0) close(gShmSlots[i].fd);
            memset(&gShmSlots[i], 0, sizeof(gShmSlots[i]));
            gShmSlots[i].fd = -1;
        }
    }
}

static void detachAllShmSlotsLocked(void) {
    for (int i = 0; i < ANE_MAX_SHM_SLOTS; ++i) {
        if (gShmSlots[i].cnn_id != 0u) detachShmSlotLocked(gShmSlots[i].cnn_id);
    }
}

static int attachShmSlotLocked(uint32_t cnnId, const erhai_npud_cnn_load_resp_t *lresp,
                               uint32_t inBytes, uint32_t outElems) {
    if (!(lresp->shm_flags & ERHAI_NPUD_CNN_FLAG_USE_SHM) ||
        lresp->shm_name[0] == '\0' || lresp->shm_size == 0u) {
        return 0;
    }
    detachShmSlotLocked(cnnId);
    ane_shm_slot_t *slot = NULL;
    for (int i = 0; i < ANE_MAX_SHM_SLOTS; ++i) {
        if (gShmSlots[i].cnn_id == 0u) { slot = &gShmSlots[i]; break; }
    }
    if (!slot) return 0;
    int fd = shm_open(lresp->shm_name, O_RDWR, 0);
    if (fd < 0) return 0;
    void *base = mmap(NULL, lresp->shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        close(fd);
        return 0;
    }
    slot->cnn_id = cnnId;
    slot->fd = fd;
    slot->size = lresp->shm_size;
    slot->in_off = lresp->shm_in_off;
    slot->out_off = lresp->shm_out_off;
    slot->in_bytes = inBytes;
    slot->out_elems = outElems;
    slot->base = base;
    gUsedShm = 1u;
    return 1;
}

static inline uint16_t f32_to_fp16(float f) {
    union { float f; uint32_t u; } cvt;
    cvt.f = f;
    uint32_t u = cvt.u;
    uint32_t sign = (u >> 16) & 0x8000u;
    int32_t exp = (int32_t)((u >> 23) & 0xffu) - 127 + 15;
    uint32_t mant = u & 0x007fffffu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x00800000u) >> (uint32_t)(1 - exp);
        return (uint16_t)(sign | ((mant + 0x00001000u) >> 13));
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7c00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | ((mant + 0x00001000u) >> 13));
}

static int ensureNpudConnectedLocked(void) {
    if (gNpudFd >= 0) return 0;
    const char *sockPath = getenv("ERHAI_NPUD_SOCK");
    if (!sockPath || !sockPath[0]) sockPath = ERHAI_NPUD_DEFAULT_SOCK;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sockPath);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    gNpudFd = fd;
    return 0;
}

static int npudRpcLocked(uint32_t opcode, const void *reqPay, uint32_t reqLen,
                         void *respPay, uint32_t respCap, uint32_t *respLenOut) {
    if (ensureNpudConnectedLocked() != 0) return -1;
    uint32_t rid = gReqId++;
    if (erhai_npud_send_req(gNpudFd, opcode, rid, reqPay, reqLen) != 0) {
        close(gNpudFd); gNpudFd = -1;
        return -1;
    }
    erhai_npud_resp_hdr_t rhdr;
    if (erhai_npud_read_full(gNpudFd, &rhdr, sizeof(rhdr)) != 0) {
        close(gNpudFd); gNpudFd = -1;
        return -1;
    }
    if (rhdr.magic != ERHAI_NPUD_MAGIC || rhdr.req_id != rid) {
        close(gNpudFd); gNpudFd = -1;
        return -1;
    }
    if (rhdr.payload_len > 0u) {
        if (respPay && rhdr.payload_len <= respCap) {
            if (erhai_npud_read_full(gNpudFd, respPay, rhdr.payload_len) != 0) {
                close(gNpudFd); gNpudFd = -1;
                return -1;
            }
        } else {
            uint8_t *tmp = (uint8_t *)malloc(rhdr.payload_len);
            if (!tmp || erhai_npud_read_full(gNpudFd, tmp, rhdr.payload_len) != 0) {
                free(tmp); close(gNpudFd); gNpudFd = -1;
                return -1;
            }
            free(tmp);
        }
    }
    if (respLenOut) *respLenOut = rhdr.payload_len;
    return rhdr.status;
}

static NSString *symStr(void *h, const char *name) {
    NSString * __unsafe_unretained *p = (NSString * __unsafe_unretained *)dlsym(h, name);
    return p ? *p : nil;
}

static NSData *readSurfaceBytes(uint32_t sid, size_t len) {
    IOSurfaceRef s = IOSurfaceLookup(sid);
    if (!s) return nil;
    IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
    size_t alloc = IOSurfaceGetAllocSize(s);
    size_t n = (len > 0 && len <= alloc) ? len : alloc;
    NSData *d = [NSData dataWithBytes:IOSurfaceGetBaseAddress(s) length:n];
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    CFRelease(s);
    return d;
}

static NSDictionary *buildModelAttributes(NSString *inName, uint32_t H, uint32_t W, uint32_t Cin,
                                          NSString *outName, uint32_t Cout) {
    void *h = dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    NSString *kDesc    = symStr(h, "kANEFModelDescriptionKey") ?: @"ANEFModelDescription";
    NSString *kProcs   = symStr(h, "kANEFModelProceduresArrayKey") ?: @"ANEFModelProcedures";
    NSString *kInSyms  = symStr(h, "kANEFModelInputSymbolsArrayKey") ?: @"kANEFModelInputSymbolsArrayKey";
    NSString *kOutSyms = symStr(h, "kANEFModelOutputSymbolsArrayKey") ?: @"kANEFModelOutputSymbolsArrayKey";
    NSString *kInIdx   = symStr(h, "kANEFModelInputSymbolIndexArrayKey") ?: @"ANEFModelInputSymbolIndexArray";
    NSString *kOutIdx  = symStr(h, "kANEFModelOutputSymbolIndexArrayKey") ?: @"ANEFModelOutputSymbolIndexArray";
    NSString *kProcMap = symStr(h, "kANEFModelProcedureNameToIDMapKey") ?: @"kANEFModelProcedureNameToIDMapKey";

    NSDictionary *proc0 = @{
        kInSyms: @[inName],
        kOutSyms: @[outName],
        kInIdx: @[@(0)],
        kOutIdx: @[@(0)],
        @"ANEFModelProcedureName": @"main",
        @"ANEFModelProcedureID": @(0),
    };
    NSDictionary *desc = @{
        kInSyms: @[inName],
        kOutSyms: @[outName],
        kInIdx: @[@(0)],
        kOutIdx: @[@(0)],
        kProcs: @[proc0],
        kProcMap: @{@"main": @(0)},
    };
    return @{
        kDesc: desc,
        @"NetworkStatusList": @[@{
            @"LiveInputList": @[@{
                @"Name": inName,
                @"BatchSize": @(1),
                @"Channels": @(Cin),
                @"Height": @(H),
                @"Width": @(W),
                @"PlaneStride": @(H * W * 2u),
                @"RowStride": @(W * 2u),
                @"Symbol": inName,
                @"Type": @"Float16",
            }],
            @"LiveOutputList": @[@{
                @"Name": outName,
                @"BatchSize": @(1),
                @"Channels": @(Cout),
                @"Height": @(1),
                @"Width": @(1),
                @"PlaneStride": @(64),
                @"RowStride": @(64),
                @"Symbol": outName,
                @"Type": @"Float16",
            }],
        }],
    };
}

static int parseAndLoadEspressoCNNLocked(NSDictionary *req, uint32_t *outCnnId,
                                         NSDictionary **outAttrs) {
    uint32_t numFiles = [req[@"numModelFiles"] unsignedIntValue];
    NSData *netData = nil;
    NSData *wtsData = nil;
    for (uint32_t i = 0; i < numFiles; ++i) {
        NSString *fn = req[[NSString stringWithFormat:@"fileName%u", i]];
        uint32_t sid = [req[[NSString stringWithFormat:@"fileIOSID%u", i]] unsignedIntValue];
        size_t flen  = [req[[NSString stringWithFormat:@"fileLength%u", i]] unsignedLongValue];
        if ([fn isEqualToString:@"model.espresso.net"]) {
            netData = readSurfaceBytes(sid, flen);
        } else if ([fn isEqualToString:@"model.espresso.weights"]) {
            wtsData = readSurfaceBytes(sid, flen);
        }
    }
    if (!netData || !wtsData) return -1;

    /* Parse ioSIDKey for input/output tensor names and spatial dims */
    NSString *inName = @"image";
    NSString *outName = @"classLabelProbs";
    uint32_t H = 224u, W = 224u, Cin0 = 3u, CoutLast = 10u;
    uint32_t keySid = [req[@"ioSIDKey"] unsignedIntValue];
    size_t keyLen   = [req[@"keyLength"] unsignedLongValue];
    if (keySid && keyLen > 0) {
        NSData *kd = readSurfaceBytes(keySid, keyLen);
        if (kd) {
            NSKeyedUnarchiver *u = [[NSKeyedUnarchiver alloc] initForReadingFromData:kd error:nil];
            u.requiresSecureCoding = NO;
            id kobj = [u decodeObjectForKey:NSKeyedArchiveRootObjectKey];
            if ([kobj isKindOfClass:[NSString class]]) {
                NSDictionary *kj = [NSJSONSerialization JSONObjectWithData:[(NSString *)kobj dataUsingEncoding:NSUTF8StringEncoding] options:0 error:nil];
                NSDictionary *ins = kj[@"inputs"];
                if (ins.count > 0) {
                    inName = ins.allKeys.firstObject;
                    NSArray *sh = ins[inName][@"shape"];
                    if (sh.count >= 4) {
                        W = [sh[0] unsignedIntValue];
                        H = [sh[1] unsignedIntValue];
                        Cin0 = [sh[3] unsignedIntValue];
                    }
                }
                NSDictionary *outs = kj[@"outputs"];
                if (outs.count > 0) {
                    outName = outs.allKeys.firstObject;
                    NSArray *sh = outs[outName][@"shape"];
                    if (sh.count >= 4) {
                        CoutLast = [sh[3] unsignedIntValue];
                    }
                }
            }
        }
    }

    NSDictionary *net = [NSJSONSerialization JSONObjectWithData:netData options:0 error:nil];
    NSArray *layers = net[@"layers"];
    if (![layers isKindOfClass:[NSArray class]] || layers.count == 0 || layers.count > ERHAI_ML_CNN_MAX_LAYERS) {
        return -1;
    }

    /* Index model.espresso.weights blobs */
    const uint8_t *wb = (const uint8_t *)wtsData.bytes;
    size_t wlen = wtsData.length;
    if (wlen < 8) return -1;
    uint32_t numBlobs = 0;
    memcpy(&numBlobs, wb, 4);
    if (8u + (size_t)numBlobs * 16u > wlen) return -1;

    NSMutableDictionary<NSNumber *, NSValue *> *blobMap = [NSMutableDictionary dictionary];
    size_t dataOff = 8u + (size_t)numBlobs * 16u;
    for (uint32_t i = 0; i < numBlobs; ++i) {
        uint64_t bid = 0, bsz = 0;
        memcpy(&bid, wb + 8u + i * 16u, 8);
        memcpy(&bsz, wb + 16u + i * 16u, 8);
        if (dataOff + bsz > wlen) return -1;
        blobMap[@(bid)] = [NSValue valueWithRange:NSMakeRange(dataOff, (NSUInteger)bsz)];
        dataOff += (size_t)bsz;
    }

    erhai_ml_cnn_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.H = H;
    plan.W = W;
    plan.W_pad = (W + 2u + 63u) & ~63u;
    plan.max_C = Cin0;
    const char *thrEnv = getenv("ERHAI_ANE_THREADS");
    plan.num_threads = thrEnv ? (uint32_t)atoi(thrEnv) : ERHAI_ML_MAX_THREADS;
    if (plan.num_threads < 1u) plan.num_threads = 1u;
    if (plan.num_threads > ERHAI_ML_MAX_THREADS) plan.num_threads = ERHAI_ML_MAX_THREADS;
    const char *noHmxEnv = getenv("ERHAI_ANE_DISABLE_HMX");
    if (noHmxEnv && atoi(noHmxEnv) != 0) plan.flags |= ERHAI_ML_FLAG_DISABLE_HMX;

    NSMutableData *packedWts = [NSMutableData dataWithCapacity:wlen];
    uint32_t curC = Cin0;

    for (NSDictionary *L in layers) {
        NSString *ltype = L[@"type"];
        erhai_ml_cnn_layer_t *dstL = &plan.layers[plan.num_layers];
        if ([ltype isEqualToString:@"convolution"]) {
            uint32_t nx = [L[@"Nx"] unsignedIntValue];
            uint32_t ny = [L[@"Ny"] unsignedIntValue];
            uint32_t ng = L[@"n_groups"] ? [L[@"n_groups"] unsignedIntValue] : 1u;
            uint32_t K  = [L[@"K"] unsignedIntValue];
            uint32_t C  = [L[@"C"] unsignedIntValue];
            if (nx != 3u || ny != 3u || ng != 1u || K == 0u || C == 0u) return -1;
            uint64_t bwId = [L[@"blob_weights"] unsignedLongLongValue];
            NSValue *rv = blobMap[@(bwId)];
            if (!rv) return -1;
            NSRange r = rv.rangeValue;
            size_t nElems = (size_t)C * K * 9u;
            if (r.length < nElems * 4u) return -1;

            /* Align weights offset to 4 bytes */
            while (packedWts.length & 3u) { uint8_t z = 0; [packedWts appendBytes:&z length:1]; }
            dstL->op = ERHAI_ML_CNN_OP_CONV3X3_F16;
            dstL->Cin = K;
            dstL->Cout = C;
            dstL->fused_relu = [L[@"fused_relu"] unsignedIntValue] ? 1u : 0u;
            dstL->has_bias = 0u;
            dstL->w_off = (uint32_t)packedWts.length;

            const float *srcF = (const float *)(wb + r.location);
            uint16_t *fp16Buf = (uint16_t *)malloc(nElems * 2u);
            if (!fp16Buf) return -1;
            for (size_t i = 0; i < nElems; ++i) fp16Buf[i] = f32_to_fp16(srcF[i]);
            [packedWts appendBytes:fp16Buf length:nElems * 2u];
            free(fp16Buf);

            if ([L[@"has_biases"] unsignedIntValue]) {
                uint64_t bbId = [L[@"blob_biases"] unsignedLongLongValue];
                NSValue *bv = blobMap[@(bbId)];
                if (bv && bv.rangeValue.length >= (size_t)C * 4u) {
                    while (packedWts.length & 3u) { uint8_t z = 0; [packedWts appendBytes:&z length:1]; }
                    dstL->has_bias = 1u;
                    dstL->b_off = (uint32_t)packedWts.length;
                    const float *srcB = (const float *)(wb + bv.rangeValue.location);
                    uint16_t *bBuf = (uint16_t *)malloc((size_t)C * 2u);
                    if (!bBuf) return -1;
                    for (uint32_t i = 0; i < C; ++i) bBuf[i] = f32_to_fp16(srcB[i]);
                    [packedWts appendBytes:bBuf length:(size_t)C * 2u];
                    free(bBuf);
                }
            }

            if (K > plan.max_C) plan.max_C = K;
            if (C > plan.max_C) plan.max_C = C;
            curC = C;
            plan.num_layers++;
        } else if ([ltype isEqualToString:@"pool"]) {
            if (![L[@"is_global"] unsignedIntValue]) return -1;
            dstL->op = ERHAI_ML_CNN_OP_GAP_F16;
            dstL->Cin = curC;
            dstL->Cout = curC;
            plan.num_layers++;
        } else if ([ltype isEqualToString:@"inner_product"]) {
            uint32_t nB = [L[@"nB"] unsignedIntValue];
            uint32_t nC = [L[@"nC"] unsignedIntValue];
            uint64_t bwId = [L[@"blob_weights"] unsignedLongLongValue];
            NSValue *rv = blobMap[@(bwId)];
            if (!rv || rv.rangeValue.length < (size_t)nB * nC * 4u) return -1;

            while (packedWts.length & 3u) { uint8_t z = 0; [packedWts appendBytes:&z length:1]; }
            dstL->op = ERHAI_ML_CNN_OP_FC_F32;
            dstL->Cin = nB;
            dstL->Cout = nC;
            dstL->fused_relu = [L[@"fused_relu"] unsignedIntValue] ? 1u : 0u;
            dstL->w_off = (uint32_t)packedWts.length;
            [packedWts appendBytes:(wb + rv.rangeValue.location) length:(size_t)nB * nC * 4u];

            if ([L[@"has_biases"] unsignedIntValue]) {
                uint64_t bbId = [L[@"blob_biases"] unsignedLongLongValue];
                NSValue *bv = blobMap[@(bbId)];
                if (bv && bv.rangeValue.length >= (size_t)nC * 4u) {
                    dstL->has_bias = 1u;
                    dstL->b_off = (uint32_t)packedWts.length;
                    [packedWts appendBytes:(wb + bv.rangeValue.location) length:(size_t)nC * 4u];
                }
            }
            curC = nC;
            plan.num_layers++;
        } else if ([ltype isEqualToString:@"elementwise"] || [ltype isEqualToString:@"softmax"]) {
            dstL->op = ERHAI_ML_CNN_OP_SOFTMAX_F32;
            dstL->Cin = curC;
            dstL->Cout = curC;
            plan.num_layers++;
        } else {
            return -1;
        }
    }

    plan.out_elems = CoutLast ? CoutLast : curC;

    size_t reqTotal = sizeof(erhai_npud_cnn_load_req_t) + packedWts.length;
    uint8_t *reqBuf = (uint8_t *)malloc(reqTotal);
    if (!reqBuf) return -1;
    erhai_npud_cnn_load_req_t lreq;
    memset(&lreq, 0, sizeof(lreq));
    lreq.plan = plan;
    lreq.weights_len = (uint32_t)packedWts.length;
    memcpy(reqBuf, &lreq, sizeof(lreq));
    memcpy(reqBuf + sizeof(lreq), packedWts.bytes, packedWts.length);

    erhai_npud_cnn_load_resp_t lresp;
    memset(&lresp, 0, sizeof(lresp));
    uint32_t rlen = 0;
    int rc = npudRpcLocked(ERHAI_NPUD_OP_CNN_LOAD, reqBuf, (uint32_t)reqTotal,
                           &lresp, (uint32_t)sizeof(lresp), &rlen);
    free(reqBuf);
    if (rc != 0 || rlen < sizeof(lresp) || lresp.cnn_id == 0u) return -1;

    uint32_t inBytes = Cin0 * H * W * 2u;
    int shmAttached = attachShmSlotLocked(lresp.cnn_id, &lresp, inBytes, plan.out_elems);
    *outCnnId = lresp.cnn_id;
    *outAttrs = buildModelAttributes(inName, H, W, Cin0, outName, plan.out_elems);
    if (getenv("ERHAI_ANE_VERBOSE")) {
        fprintf(stderr, "[erhai-ane-shim] LOAD cnn_id=%u layers=%u %ux%ux%u->%u threads=%u shm=%d mapped=%llu B\n",
                lresp.cnn_id, plan.num_layers, H, W, Cin0, plan.out_elems,
                plan.num_threads, shmAttached, (unsigned long long)lresp.mapped_bytes);
    }
    return 0;
}

/* Swizzle _ANEModel updateModelAttributes so Espresso binds real IOSurface tensors */
static void (*orig_updateModelAttrs)(id, SEL, id, NSUInteger, uint64_t, uint64_t, int8_t, uint32_t, uint32_t);
static void my_updateModelAttrs(id self, SEL _cmd, id attrs, NSUInteger st,
                                uint64_t ph, uint64_t ibh, int8_t qd,
                                uint32_t ni, uint32_t no) {
    if (!attrs && ph != 0) {
        pthread_mutex_lock(&gLock);
        NSDictionary *cached = gModelAttrsMap ? gModelAttrsMap[@(ph)] : nil;
        pthread_mutex_unlock(&gLock);
        if (cached) {
            attrs = cached;
            if (ni == 0) ni = 1;
            if (no == 0) no = 1;
        }
    }
    orig_updateModelAttrs(self, _cmd, attrs, st, ph, ibh, qd, ni, no);
}

static void installObjcHooksOnce(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Class cls = objc_getClass("_ANEModel");
        if (cls) {
            Method m = class_getInstanceMethod(cls,
                sel_registerName("updateModelAttributes:state:programHandle:intermediateBufferHandle:queueDepth:numInputs:numOutputs:"));
            if (m) {
                orig_updateModelAttrs = (void *)method_getImplementation(m);
                method_setImplementation(m, (IMP)my_updateModelAttrs);
            }
        }
    });
}

static int shouldAdvertiseVirtualAne(void) {
    const char *forceEnv = getenv("ERHAI_ANE_FORCE_VIRTUAL");
    int forceVirtual = (forceEnv && atoi(forceEnv) != 0);
    int visionLoaded = (objc_getClass("VNRequest") != nil);
    if (visionLoaded && !forceVirtual) return 0;
    pthread_mutex_lock(&gLock);
    int npudOk = (ensureNpudConnectedLocked() == 0);
    pthread_mutex_unlock(&gLock);
    return npudOk;
}

static int my_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen) {
    if (name && strcmp(name, "kern.hv_vmm_present") == 0) {
        Dl_info info = {0};
        dladdr(__builtin_return_address(0), &info);
        const char *fname = info.dli_fname ? info.dli_fname : "";
        int isAne = (strstr(fname, "AppleNeuralEngine") != NULL);
        if (isAne && oldp && oldlenp && *oldlenp >= sizeof(int)) {
            if (shouldAdvertiseVirtualAne()) {
                installObjcHooksOnce();
                *(int *)oldp = 1;
                *oldlenp = sizeof(int);
                return 0;
            }
            if (getenv("ERHAI_ANE_VERBOSE")) {
                fprintf(stderr, "[erhai-ane-shim] sysctl hv_vmm_present -> passthrough (fail-closed fallback)\n");
            }
        }
    }
    return sysctlbyname(name, oldp, oldlenp, newp, newlen);
}

static kern_return_t my_IOServiceOpen(io_service_t service, task_port_t owningTask,
                                      uint32_t type, io_connect_t *connect) {
    io_name_t cls = {0};
    IOObjectGetClass(service, cls);
    kern_return_t kr = IOServiceOpen(service, owningTask, type, connect);
    if (strcmp(cls, "AppleVirtIONeuralEngineDevice") == 0 && kr == KERN_SUCCESS && connect &&
        shouldAdvertiseVirtualAne()) {
        pthread_mutex_lock(&gLock);
        gAneConn = *connect;
        if (!gModelAttrsMap) gModelAttrsMap = [NSMutableDictionary dictionary];
        if (!gModelOutStrideMap) gModelOutStrideMap = [NSMutableDictionary dictionary];
        pthread_mutex_unlock(&gLock);
    }
    return kr;
}

static kern_return_t my_IOConnectCallScalarMethod(mach_port_t conn, uint32_t sel,
                                                  const uint64_t *in, uint32_t inCnt,
                                                  uint64_t *out, uint32_t *outCnt) {
    if (conn == gAneConn && gAneConn != 0) {
        if (sel == 0 && out && outCnt && *outCnt >= 1) {
            out[0] = 1;
            *outCnt = 1;
            return KERN_SUCCESS;
        }
    }
    return IOConnectCallScalarMethod(conn, sel, in, inCnt, out, outCnt);
}

static kern_return_t my_IOConnectCallMethod(mach_port_t conn, uint32_t sel,
    const uint64_t *in, uint32_t inCnt, const void *inS, size_t inSz,
    uint64_t *out, uint32_t *outCnt, void *outS, size_t *outSz) {
    if (conn == gAneConn && gAneConn != 0) {
        if (sel == 15 && outS && outSz && *outSz == 192) {
            memset(outS, 0, 192);
            uint32_t *u = (uint32_t *)outS;
            uint64_t *q = (uint64_t *)outS;
            u[0] = 0;
            u[1] = 3;
            q[1] = 0xffffffffffffffffULL;
            return KERN_SUCCESS;
        }
        if (sel == 18 && outS && outSz && *outSz == 88) {
            memset(outS, 0, 88);
            uint8_t *b = (uint8_t *)outS;
            uint32_t *u = (uint32_t *)outS;
            uint64_t *q = (uint64_t *)outS;
            /*
             * Fail-closed capability advertisement:
             * 1) Require live erhai-npud connection so stopping the daemon
             *    cleanly disables virtual ANE across Espresso & E5RT clients.
             * 2) Vision.framework (VNRecognizeTextRequest / TextRecognition)
             *    uses Apple's closed-source E5RT compiler (sel=17) which
             *    aborts detector init (Code 11) instead of falling back if
             *    hasANE=YES is advertised without an Apple ANE HWX compiler.
             *    Decline virtual ANE when Vision is loaded unless explicitly
             *    overridden via ERHAI_ANE_FORCE_VIRTUAL=1.
             */
            const char *forceEnv = getenv("ERHAI_ANE_FORCE_VIRTUAL");
            int forceVirtual = (forceEnv && atoi(forceEnv) != 0);
            int visionLoaded = (objc_getClass("VNRequest") != nil);
            pthread_mutex_lock(&gLock);
            int npudOk = (ensureNpudConnectedLocked() == 0);
            pthread_mutex_unlock(&gLock);
            if (!npudOk || (visionLoaded && !forceVirtual)) {
                if (getenv("ERHAI_ANE_VERBOSE")) {
                    fprintf(stderr, "[erhai-ane-shim] SEL18 -> hasANE=NO (npudOk=%d visionLoaded=%d)\n",
                            npudOk, visionLoaded);
                }
                return KERN_SUCCESS;
            }
            q[2] = 0xd0; /* h16 */
            b[24] = 1;   /* hasANE = YES */
            u[9] = 1;    /* numANEs = 1 */
            u[10] = 16;  /* numANECores = 16 */
            strcpy((char *)(b + 44), "h16");
            return KERN_SUCCESS;
        }
        if (sel == 16 && inS && inSz > 0) {
            CFStringRef errStr = NULL;
            NSDictionary *req = (__bridge_transfer NSDictionary *)IOCFUnserialize(
                (const char *)inS, kCFAllocatorDefault, 0, &errStr);
            if (!req) return kIOReturnBadArgument;

            uint32_t cmd = [req[@"command"] unsignedIntValue];
            if (getenv("ERHAI_ANE_VERBOSE")) {
                uint32_t nf = [req[@"numModelFiles"] unsignedIntValue];
                NSString *murl = req[@"modelURL"] ?: req[@"cacheURLIdentifier"] ?: @"";
                fprintf(stderr, "[erhai-ane-shim] SEL16 cmd=%u numModelFiles=%u url=%s\n",
                        cmd, nf, [murl UTF8String]);
                for (uint32_t fi = 0; fi < nf && fi < 16u; ++fi) {
                    NSString *fn = req[[NSString stringWithFormat:@"fileName%u", fi]] ?: @"?";
                    uint32_t sid = [req[[NSString stringWithFormat:@"fileIOSID%u", fi]] unsignedIntValue];
                    size_t flen  = [req[[NSString stringWithFormat:@"fileLength%u", fi]] unsignedLongValue];
                    fprintf(stderr, "  file[%u]: name=%s len=%zu sid=%u\n", fi, [fn UTF8String], flen, sid);
                    if (cmd == 2 && ([fn hasSuffix:@".espresso.net"] || [fn isEqualToString:@"model.espresso.net"]) && sid && flen > 0 && flen < 8u * 1024u * 1024u) {
                        NSData *nd = readSurfaceBytes(sid, flen);
                        if (nd) {
                            NSDictionary *nj = [NSJSONSerialization JSONObjectWithData:nd options:0 error:nil];
                            NSArray *ls = nj[@"layers"];
                            if ([ls isKindOfClass:[NSArray class]]) {
                                NSMutableDictionary<NSString *, NSNumber *> *cnts = [NSMutableDictionary dictionary];
                                for (NSDictionary *ll in ls) {
                                    NSString *lt = ll[@"type"] ?: @"unknown";
                                    cnts[lt] = @([cnts[lt] unsignedIntValue] + 1u);
                                }
                                NSMutableString *summary = [NSMutableString string];
                                for (NSString *k in [[cnts allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
                                    [summary appendFormat:@"%@=%@ ", k, cnts[k]];
                                }
                                fprintf(stderr, "  espresso.net layers=%lu ops: %s\n",
                                        (unsigned long)ls.count, [summary UTF8String]);
                            }
                        }
                    }
                }
            }
            NSMutableDictionary *resp = [req mutableCopy];
            if (cmd == 2) {
                /* LOAD */
                uint32_t cnnId = 0;
                NSDictionary *attrs = nil;
                pthread_mutex_lock(&gLock);
                int rc = parseAndLoadEspressoCNNLocked(req, &cnnId, &attrs);
                if (rc == 0 && cnnId != 0 && attrs) {
                    gModelAttrsMap[@(cnnId)] = attrs;
                    gModelOutStrideMap[@(cnnId)] = @(64u);
                }
                pthread_mutex_unlock(&gLock);
                if (rc == 0 && cnnId != 0) {
                    resp[@"programHandle"] = @((uint64_t)cnnId);
                    resp[@"intermediateBufferHandle"] = @(2ULL);
                    resp[@"queueDepth"] = @(16);
                    resp[@"success"] = @(YES);
                    resp[@"state"] = @(3);
                    resp[@"errorCode"] = @(0);
                    resp[@"errorLength"] = @(0);
                } else {
                    if (getenv("ERHAI_ANE_VERBOSE")) {
                        fprintf(stderr, "[erhai-ane-shim] LOAD unsupported/fallback (rc=%d)\n", rc);
                    }
                    resp[@"success"] = @(NO);
                    resp[@"state"] = @(0);
                }
            } else if (cmd == 3) {
                /* UNLOAD */
                uint32_t cnnId = [req[@"programHandle"] unsignedIntValue];
                pthread_mutex_lock(&gLock);
                if (cnnId != 0) {
                    detachShmSlotLocked(cnnId);
                    erhai_npud_cnn_unload_req_t ureq = { cnnId, 0u };
                    (void)npudRpcLocked(ERHAI_NPUD_OP_CNN_UNLOAD, &ureq, sizeof(ureq), NULL, 0u, NULL);
                    [gModelAttrsMap removeObjectForKey:@(cnnId)];
                    [gModelOutStrideMap removeObjectForKey:@(cnnId)];
                }
                pthread_mutex_unlock(&gLock);
                resp[@"success"] = @(YES);
                resp[@"state"] = @(0);
                resp[@"errorCode"] = @(0);
                resp[@"errorLength"] = @(0);
            } else {
                resp[@"success"] = @(YES);
                resp[@"errorCode"] = @(0);
            }

            CFDataRef ser = IOCFSerialize((__bridge CFTypeRef)resp, 1);
            if (ser && outS && outSz) {
                size_t len = (size_t)CFDataGetLength(ser);
                if (8 + len <= *outSz) {
                    memset(outS, 0, *outSz);
                    *(uint64_t *)outS = (uint64_t)len;
                    memcpy((uint8_t *)outS + 8, CFDataGetBytePtr(ser), len);
                    *outSz = 8 + len;
                    CFRelease(ser);
                    return KERN_SUCCESS;
                }
            }
            if (ser) CFRelease(ser);
            return kIOReturnNoSpace;
        }
        if (sel == 19 && inS && inSz >= 16) {
            uint64_t ptr = ((const uint64_t *)inS)[0];
            const uint32_t *buf = (const uint32_t *)(uintptr_t)ptr;
            uint32_t cnnId  = buf[0];
            uint32_t inSid  = buf[96 / 4];
            uint32_t outSid = buf[608 / 4];

            IOSurfaceRef inSurf = IOSurfaceLookup(inSid);
            IOSurfaceRef outSurf = IOSurfaceLookup(outSid);
            if (!inSurf || !outSurf) {
                if (inSurf) CFRelease(inSurf);
                if (outSurf) CFRelease(outSurf);
                return kIOReturnError;
            }

            IOSurfaceLock(inSurf, kIOSurfaceLockReadOnly, NULL);
            size_t inBytes = IOSurfaceGetAllocSize(inSurf);
            const void *inBase = IOSurfaceGetBaseAddress(inSurf);

            static uint8_t *sReqBuf = NULL;
            static size_t   sReqCap = 0;
            uint8_t respBuf[sizeof(erhai_npud_cnn_eval_resp_t) + 4096u];
            uint16_t shmOutCopy[2048];
            size_t outElems = 0;
            const uint16_t *srcOut = NULL;
            uint32_t rlen = 0;
            int rc = -1;

            pthread_mutex_lock(&gLock);
            ane_shm_slot_t *shm = findShmSlotLocked(cnnId);
            if (shm && shm->base && shm->in_off + shm->in_bytes <= shm->size) {
                size_t copyIn = (shm->in_bytes <= inBytes) ? shm->in_bytes : inBytes;
                memcpy((uint8_t *)shm->base + shm->in_off, inBase, copyIn);
                IOSurfaceUnlock(inSurf, kIOSurfaceLockReadOnly, NULL);

                erhai_npud_cnn_eval_req_t ereq;
                memset(&ereq, 0, sizeof(ereq));
                ereq.cnn_id = cnnId;
                ereq.out_stride_bytes = 64u;
                ereq.flags = ERHAI_NPUD_CNN_FLAG_USE_SHM;

                rc = npudRpcLocked(ERHAI_NPUD_OP_CNN_EVAL, &ereq, (uint32_t)sizeof(ereq),
                                   respBuf, (uint32_t)sizeof(respBuf), &rlen);
                if (rc == 0 && rlen >= sizeof(erhai_npud_cnn_eval_resp_t)) {
                    erhai_npud_cnn_eval_resp_t eresp;
                    memcpy(&eresp, respBuf, sizeof(eresp));
                    gEvalCount++;
                    gTotalDspTicks += eresp.stats.dsp_hw_ticks;
                    gTotalHmxTiles += eresp.stats.hmx_tiles;
                    gLastThreadsUsed = eresp.stats.threads_used;
                    gLastUsedHvx = eresp.stats.used_hvx;
                    gLastUsedHmx = eresp.stats.used_hmx;
                    outElems = shm->out_elems;
                    if (outElems > 2048u) outElems = 2048u;
                    memcpy(shmOutCopy, (const uint8_t *)shm->base + shm->out_off, outElems * 2u);
                    srcOut = shmOutCopy;
                }
            } else {
                size_t reqTotal = sizeof(erhai_npud_cnn_eval_req_t) + inBytes;
                if (reqTotal > sReqCap) {
                    uint8_t *nb = (uint8_t *)realloc(sReqBuf, reqTotal);
                    if (nb) { sReqBuf = nb; sReqCap = reqTotal; }
                }
                if (sReqBuf && sReqCap >= reqTotal) {
                    erhai_npud_cnn_eval_req_t ereq;
                    memset(&ereq, 0, sizeof(ereq));
                    ereq.cnn_id = cnnId;
                    ereq.out_stride_bytes = 64u;
                    memcpy(sReqBuf, &ereq, sizeof(ereq));
                    memcpy(sReqBuf + sizeof(ereq), inBase, inBytes);
                    IOSurfaceUnlock(inSurf, kIOSurfaceLockReadOnly, NULL);

                    rc = npudRpcLocked(ERHAI_NPUD_OP_CNN_EVAL, sReqBuf, (uint32_t)reqTotal,
                                       respBuf, (uint32_t)sizeof(respBuf), &rlen);
                    if (rc == 0 && rlen >= sizeof(erhai_npud_cnn_eval_resp_t)) {
                        erhai_npud_cnn_eval_resp_t eresp;
                        memcpy(&eresp, respBuf, sizeof(eresp));
                        gEvalCount++;
                        gTotalDspTicks += eresp.stats.dsp_hw_ticks;
                        gTotalHmxTiles += eresp.stats.hmx_tiles;
                        gLastThreadsUsed = eresp.stats.threads_used;
                        gLastUsedHvx = eresp.stats.used_hvx;
                        gLastUsedHmx = eresp.stats.used_hmx;
                        if (rlen > sizeof(erhai_npud_cnn_eval_resp_t)) {
                            outElems = (rlen - sizeof(erhai_npud_cnn_eval_resp_t)) / 2u;
                            srcOut = (const uint16_t *)(respBuf + sizeof(erhai_npud_cnn_eval_resp_t));
                        }
                    }
                } else {
                    IOSurfaceUnlock(inSurf, kIOSurfaceLockReadOnly, NULL);
                }
            }
            pthread_mutex_unlock(&gLock);
            CFRelease(inSurf);

            if (rc == 0 && srcOut && outElems > 0) {
                IOSurfaceLock(outSurf, 0, NULL);
                uint8_t *op = (uint8_t *)IOSurfaceGetBaseAddress(outSurf);
                size_t osz = IOSurfaceGetAllocSize(outSurf);
                size_t stride = IOSurfaceGetBytesPerRow(outSurf);
                if (stride < 2u) stride = 64u;
                for (size_t i = 0; i < outElems; ++i) {
                    size_t off = i * stride;
                    if (off + 2u <= osz) {
                        memcpy(op + off, &srcOut[i], 2u);
                    }
                }
                IOSurfaceUnlock(outSurf, 0, NULL);
            }
            CFRelease(outSurf);

            if (rc != 0 && getenv("ERHAI_ANE_VERBOSE")) {
                fprintf(stderr, "[erhai-ane-shim] EVAL failed rc=%d rlen=%u cnnId=%u\n", rc, rlen, cnnId);
            }
            if (outS && outSz && *outSz >= 48) {
                memset(outS, 0, *outSz);
                ((uint8_t *)outS)[0] = (rc == 0) ? 1u : 0u;
            }
            return (rc == 0) ? KERN_SUCCESS : kIOReturnError;
        }
        if (sel == 17) {
            if (getenv("ERHAI_ANE_VERBOSE")) {
                fprintf(stderr, "[erhai-ane-shim] SEL17 (E5 validate) -> decline (out[0]=0)\n");
            }
            if (out && outCnt && *outCnt >= 1) {
                out[0] = 0;
                *outCnt = 1;
            }
            return kIOReturnNotReady;
        }
        if (getenv("ERHAI_ANE_VERBOSE")) {
            fprintf(stderr, "[erhai-ane-shim] UNHANDLED sel=%u inCnt=%u inSz=%zu outCnt=%u outSz=%zu\n",
                    sel, inCnt, inSz, outCnt ? *outCnt : 0u, outSz ? *outSz : 0u);
        }
    }
    return IOConnectCallMethod(conn, sel, in, inCnt, inS, inSz, out, outCnt, outS, outSz);
}

__attribute__((constructor)) static void ane_shim_init(void) {
    /*
     * Do not leak DYLD_INSERT_LIBRARIES into child helper processes (e.g.
     * E5RT / Metal compiler services) that enforce Library Validation.
     */
    const char *ins = getenv("DYLD_INSERT_LIBRARIES");
    if (ins && strstr(ins, "liberhai_ane_shim") != NULL) {
        unsetenv("DYLD_INSERT_LIBRARIES");
    }
}

__attribute__((destructor)) static void ane_shim_fini(void) {
    if (getenv("ERHAI_ANE_VERBOSE") && gEvalCount > 0) {
        double avgDspMs = ((double)gTotalDspTicks / (double)gEvalCount) / 19200.0;
        fprintf(stderr, "[erhai-ane-shim] SUMMARY: evals=%llu avg_dsp=%.3f ms used_hvx=%u used_hmx=%u hmx_tiles=%llu shm=%u threads=%u\n",
                (unsigned long long)gEvalCount, avgDspMs, gLastUsedHvx, gLastUsedHmx,
                (unsigned long long)gTotalHmxTiles, gUsedShm, gLastThreadsUsed);
    }
    detachAllShmSlotsLocked();
    if (gNpudFd >= 0) { close(gNpudFd); gNpudFd = -1; }
}

DYLD_INTERPOSE(my_sysctlbyname, sysctlbyname)
DYLD_INTERPOSE(my_IOServiceOpen, IOServiceOpen)
DYLD_INTERPOSE(my_IOConnectCallScalarMethod, IOConnectCallScalarMethod)
DYLD_INTERPOSE(my_IOConnectCallMethod, IOConnectCallMethod)
