/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Stage 0 pre-OS boot selector & retained-memory mailbox contract:
 *   - One 4 KiB mailbox page in retained CVP memory (`[boot.stage0] mailbox_base`):
 *       +0x000..+0x03F: 64-byte primary one-shot request record (STAGE0_REQUEST_MAGIC,
 *                       written by UEFI / macOS kext / Linux reboot-to tool; cleared
 *                       only by Stage 0).
 *       +0x040..+0x07F: 64-byte handoff record (STAGE0_HANDOFF_MAGIC, written by
 *                       Stage 0 when entering UEFI; consumed within the same boot).
 *       +0x080..+0x0BF: 64-byte primary boot-guard record (STAGE0_GUARD_MAGIC,
 *                       cross-reboot attempt counters incremented before starting an
 *                       entry / launcher and cleared once an OS reaches desktop).
 *       +0x100..+0x6BF: 23 redundant 64-byte request mirrors for cross-reset voting.
 *       +0x700..+0xCBF: 23 redundant 64-byte boot-guard mirrors for cross-reset voting.
 *   - Request, handoff and guard records share `struct stage0_record` and the same
 *     CRC-32 sealing, validation and magic-last MMIO write primitives,
 *     distinguished by their 64-bit magic numbers.
 *   - Freestanding C11 / C++17 with zero external header dependencies so Stage 0,
 *     EDK II, XNU kexts, Linux tools and host tests compile the exact same code.
 */
#ifndef BOOT_STAGE0_HANDOFF_H
#define BOOT_STAGE0_HANDOFF_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __UINT8_TYPE__
typedef __UINT8_TYPE__   stage0_u8;
typedef __UINT16_TYPE__  stage0_u16;
typedef __UINT32_TYPE__  stage0_u32;
typedef __UINT64_TYPE__  stage0_u64;
#else
typedef unsigned char      stage0_u8;
typedef unsigned short     stage0_u16;
typedef unsigned int       stage0_u32;
typedef unsigned long long stage0_u64;
#endif

/* ---- Boot target identifiers ---- */

enum stage0_id {
	STAGE0_ID_NONE    = 0u, /* handoff only: no override, UEFI follows ESP menu config */
	STAGE0_ID_ANDROID = 1u, /* boot Android via ABL */
	STAGE0_ID_MACOS   = 2u, /* boot macOS via UEFI */
	STAGE0_ID_LINUX   = 3u, /* boot Linux via UEFI */
	STAGE0_ID_MENU    = 4u  /* show the UEFI boot menu */
};

static inline int stage0_id_is_request_target(unsigned id)
{
	return id >= STAGE0_ID_ANDROID && id <= STAGE0_ID_MENU;
}

/* ---- 4 KiB retained-memory mailbox layout (primary slots + cross-reset mirror banks) ---- */

#define STAGE0_MAILBOX_BYTES          4096u
#define STAGE0_REQUEST_OFFSET         0x00u
#define STAGE0_HANDOFF_OFFSET         0x40u
#define STAGE0_GUARD_OFFSET           0x80u
#define STAGE0_MAILBOX_USED           0xC0u
/*
 * Retained DRAM across reset can briefly lose refresh and suffer asymmetric
 * 1->0 bit decay. Both cross-reset records (+0x00 request and +0x80 guard)
 * are mirrored 23 times inside the same 4 KiB page (+0x100..+0x6BF and
 * +0x700..+0xCBF, each 256-byte aligned and spanning six 256-byte blocks
 * across both interleave parities). Bitwise majority vote reconstructs exact
 * 64-byte records across measured >11% 1->0 bit decay.
 */
#define STAGE0_MIRROR_COUNT           23u
#define STAGE0_MIRROR_BYTES           (STAGE0_MIRROR_COUNT * STAGE0_RECORD_BYTES)
#define STAGE0_REQUEST_MIRROR_OFFSET  0x100u
#define STAGE0_GUARD_MIRROR_OFFSET    0x700u
#define STAGE0_MAILBOX_TOTAL_USED     (STAGE0_GUARD_MIRROR_OFFSET + STAGE0_MIRROR_BYTES)

#define STAGE0_REQUEST_MAGIC    0x5152304547415453ULL /* "STAGE0RQ" little-endian */
#define STAGE0_HANDOFF_MAGIC    0x4F48304547415453ULL /* "STAGE0HO" little-endian */
#define STAGE0_GUARD_MAGIC      0x4447304547415453ULL /* "STAGE0GD" little-endian */
#define STAGE0_RECORD_VERSION   1u
#define STAGE0_RECORD_BYTES     64u
#define STAGE0_RECORD_BODY      60u

/* Attempt counter slots in `attempts[4]` and pause/fallback thresholds. */
#define STAGE0_ATTEMPT_BOOT_BIN 0u
#define STAGE0_MAX_ATTEMPTS     2u
#define STAGE0_ATTEMPT_CAP      0xFFFFu

#define STAGE0_HANDOFF_VERSION  STAGE0_RECORD_VERSION
#define STAGE0_HANDOFF_BYTES    STAGE0_RECORD_BYTES
#define STAGE0_HANDOFF_BODY     STAGE0_RECORD_BODY

/* Debounced hardware key state bits in `keys`. */
#define STAGE0_KEY_VOL_UP       0x01u
#define STAGE0_KEY_VOL_DOWN     0x02u
#define STAGE0_KEY_POWER        0x04u
#define STAGE0_KEY_VOL_MASK     (STAGE0_KEY_VOL_UP | STAGE0_KEY_VOL_DOWN)

/* Boot mode observed in ABL /chosen/bootargs (`boot_mode`). */
#define STAGE0_MODE_NORMAL      0u
#define STAGE0_MODE_CHARGER     1u
#define STAGE0_MODE_RECOVERY    2u
#define STAGE0_MODE_INVALID     3u

/* Handoff status flags in `flags` (0 in request records). */
#define STAGE0_HF_REQ_CLEARED   0x01u /* valid one-shot request cleared & verified 0 */
#define STAGE0_HF_REQ_CLEAR_ERR 0x02u /* clearing one-shot failed; fell back to default */
#define STAGE0_HF_FORCE_MENU    0x04u /* UEFI must display the boot menu */
#define STAGE0_HF_HAVE_ANDROID  0x08u /* boot_a carries an Android kernel */
#define STAGE0_HF_ALL_MASK      0x0Fu

/*
 * Shared 64-byte wire layout for both mailbox slots (16 naturally aligned 32-bit
 * words, safe for MMU-off Device-nGnRnE volatile word accesses):
 *   - Request record (+0x00): `magic = STAGE0_REQUEST_MAGIC`, `version = 1`,
 *     `target` in 1..4, `checksum` over bytes 0..59; all other fields 0.
 *   - Handoff record (+0x40): `magic = STAGE0_HANDOFF_MAGIC`, `version = 1`,
 *     `flags`, `request_target` (valid target read at +0x00, or 0), `target`
 *     (resolved enum stage0_id 0..4), `keys`, `boot_mode`, `attempts[4]`
 *     ([0]=BOOT.BIN, [1]=0, [2]=macOS, [3]=Linux), `checksum`.
 */
struct stage0_record {
	stage0_u64 magic;          /*  0: STAGE0_REQUEST_MAGIC or STAGE0_HANDOFF_MAGIC (written last) */
	stage0_u32 version;        /*  8: STAGE0_RECORD_VERSION */
	stage0_u32 flags;          /* 12: STAGE0_HF_* (0 in request record) */
	stage0_u32 request_target; /* 16: request target read by Stage 0 (0 or 1..4; 0 in request) */
	stage0_u32 target;         /* 20: enum stage0_id (1..4 in request; 0..4 in handoff) */
	stage0_u32 keys;           /* 24: debounced STAGE0_KEY_* bitmask (0 in request) */
	stage0_u32 boot_mode;      /* 28: STAGE0_MODE_* (0 in request) */
	stage0_u32 attempts[4];    /* 32: per-entry attempt counters (0 in request) */
	stage0_u32 reserved[3];    /* 48: must be 0 */
	stage0_u32 checksum;       /* 60: IEEE 802.3 CRC-32 over bytes 0..59 */
};

typedef char stage0_record_size_check[(sizeof(struct stage0_record) == STAGE0_RECORD_BYTES) ? 1 : -1];
typedef char stage0_mirror_layout_check[(STAGE0_REQUEST_MIRROR_OFFSET >= STAGE0_MAILBOX_USED &&
	STAGE0_REQUEST_MIRROR_OFFSET + STAGE0_MIRROR_BYTES <= STAGE0_GUARD_MIRROR_OFFSET &&
	STAGE0_MAILBOX_TOTAL_USED <= STAGE0_MAILBOX_BYTES) ? 1 : -1];

#if defined(__GNUC__) || defined(__clang__)
typedef stage0_u32 stage0_word_a __attribute__((__may_alias__));
#else
typedef stage0_u32 stage0_word_a;
#endif

static inline void stage0_mb(void)
{
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
	__sync_synchronize();
#endif
}

static inline void stage0_record_zero(struct stage0_record *r)
{
	stage0_word_a *words = (stage0_word_a *)r;
	unsigned i;

	for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i) {
		words[i] = 0u;
#if defined(__GNUC__) || defined(__clang__)
		__asm__ volatile("" ::: "memory");
#endif
	}
}

static inline volatile void *stage0_request_slot(volatile void *mailbox_base)
{
	return mailbox_base
		? (volatile void *)((volatile stage0_u8 *)mailbox_base + STAGE0_REQUEST_OFFSET)
		: (volatile void *)0;
}

static inline volatile void *stage0_handoff_slot(volatile void *mailbox_base)
{
	return mailbox_base
		? (volatile void *)((volatile stage0_u8 *)mailbox_base + STAGE0_HANDOFF_OFFSET)
		: (volatile void *)0;
}

static inline volatile void *stage0_guard_slot(volatile void *mailbox_base)
{
	return mailbox_base
		? (volatile void *)((volatile stage0_u8 *)mailbox_base + STAGE0_GUARD_OFFSET)
		: (volatile void *)0;
}

static inline stage0_u32 stage0_sat_inc(stage0_u32 value)
{
	return value < STAGE0_ATTEMPT_CAP ? (value + 1u) : STAGE0_ATTEMPT_CAP;
}

/* Table-free IEEE 802.3 CRC-32 (polynomial 0xEDB88320): emits no .rodata. */
static inline stage0_u32 stage0_crc32(const stage0_u8 *data, unsigned length)
{
	stage0_u32 crc = ~0u;
	unsigned i, bit;

	for (i = 0; i < length; ++i) {
		crc ^= data[i];
		for (bit = 0; bit < 8u; ++bit)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return ~crc;
}

static inline void stage0_record_seal(struct stage0_record *r, stage0_u64 magic)
{
	r->magic = magic;
	r->version = STAGE0_RECORD_VERSION;
	r->reserved[0] = 0u;
	r->reserved[1] = 0u;
	r->reserved[2] = 0u;
	r->checksum = stage0_crc32((const stage0_u8 *)r, STAGE0_RECORD_BODY);
}

static inline int stage0_record_valid(const struct stage0_record *r, stage0_u64 expected_magic)
{
	if (!r)
		return 0;
	if (r->magic != expected_magic || r->version != STAGE0_RECORD_VERSION)
		return 0;
	if (r->reserved[0] || r->reserved[1] || r->reserved[2])
		return 0;
	if (expected_magic == STAGE0_REQUEST_MAGIC) {
		if (!stage0_id_is_request_target(r->target))
			return 0;
		if (r->flags || r->request_target || r->keys || r->boot_mode ||
		    r->attempts[0] || r->attempts[1] || r->attempts[2] || r->attempts[3])
			return 0;
	} else if (expected_magic == STAGE0_HANDOFF_MAGIC) {
		if ((r->flags & ~STAGE0_HF_ALL_MASK) != 0u)
			return 0;
		if (r->request_target > STAGE0_ID_MENU || r->target > STAGE0_ID_MENU)
			return 0;
		if (r->boot_mode > STAGE0_MODE_INVALID)
			return 0;
	} else if (expected_magic == STAGE0_GUARD_MAGIC) {
		unsigned i;

		if (r->flags || r->request_target || r->keys || r->boot_mode ||
		    r->attempts[STAGE0_ID_ANDROID])
			return 0;
		if (r->target > STAGE0_ATTEMPT_CAP)
			return 0;
		for (i = 0u; i < 4u; ++i) {
			if (r->attempts[i] > STAGE0_ATTEMPT_CAP)
				return 0;
		}
	} else {
		return 0;
	}
	return stage0_crc32((const stage0_u8 *)r, STAGE0_RECORD_BODY) == r->checksum;
}

/*
 * Publish `r` to `slot` using 32-bit aligned volatile stores, clearing magic
 * first and writing magic last so an interrupted write is never mistaken for
 * a valid record.
 */
static inline void stage0_record_write_sealed_mmio(
	volatile void *slot,
	const struct stage0_record *r)
{
	volatile stage0_u32 *dst = (volatile stage0_u32 *)slot;
	const stage0_word_a *src = (const stage0_word_a *)r;
	unsigned i;

	dst[0] = 0u;
	dst[1] = 0u;
	stage0_mb();
	for (i = 2u; i < STAGE0_RECORD_BYTES / 4u; ++i)
		dst[i] = src[i];
	stage0_mb();
	dst[0] = src[0];
	dst[1] = src[1];
	stage0_mb();
}

static inline void stage0_record_write_mmio(
	volatile void *slot,
	struct stage0_record *r,
	stage0_u64 magic)
{
	stage0_record_seal(r, magic);
	stage0_record_write_sealed_mmio(slot, r);
}

static inline void stage0_record_snapshot_slot(const volatile void *slot,
					       struct stage0_record *rec)
{
	const volatile stage0_u32 *src = (const volatile stage0_u32 *)slot;
	unsigned i;

	for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i)
		((stage0_word_a *)rec)[i] = src[i];
}

static inline int stage0_record_equal_words(const struct stage0_record *a,
					    const struct stage0_record *b)
{
	const stage0_word_a *wa = (const stage0_word_a *)a;
	const stage0_word_a *wb = (const stage0_word_a *)b;
	unsigned i;

	for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i) {
		if (wa[i] != wb[i])
			return 0;
	}
	return 1;
}

static inline int stage0_mirror_write(volatile void *mailbox_base,
				      unsigned mirror_offset,
				      const struct stage0_record *sealed)
{
	struct stage0_record verify;
	unsigned k;

	for (k = 0u; k < STAGE0_MIRROR_COUNT; ++k) {
		volatile void *mslot = (volatile void *)((volatile stage0_u8 *)mailbox_base +
							 mirror_offset +
							 k * STAGE0_RECORD_BYTES);

		stage0_record_write_sealed_mmio(mslot, sealed);
	}
	for (k = 0u; k < STAGE0_MIRROR_COUNT; ++k) {
		const volatile void *mslot =
			(const volatile void *)((const volatile stage0_u8 *)mailbox_base +
						mirror_offset +
						k * STAGE0_RECORD_BYTES);

		stage0_record_snapshot_slot(mslot, &verify);
		if (!stage0_record_equal_words(&verify, sealed))
			return -1;
	}
	return 0;
}

/*
 * Reconstruct a 64-byte consensus record by bitwise majority vote across a
 * 23-slot mirror bank. Each mirror word is loaded once via a naturally aligned
 * 32-bit volatile read (368 uncached loads total), then voted bit-by-bit.
 */
static inline void stage0_mirror_vote(const volatile void *mailbox_base,
				      unsigned mirror_offset,
				      struct stage0_record *out)
{
	const volatile stage0_u32 *base =
		(const volatile stage0_u32 *)((const volatile stage0_u8 *)mailbox_base +
					      mirror_offset);
	stage0_word_a *dst = (stage0_word_a *)out;
	stage0_u32 col[STAGE0_MIRROR_COUNT];
	unsigned w, k, bit;

	for (w = 0u; w < STAGE0_RECORD_BYTES / 4u; ++w) {
		stage0_u32 word = 0u;

		for (k = 0u; k < STAGE0_MIRROR_COUNT; ++k)
			col[k] = base[k * (STAGE0_RECORD_BYTES / 4u) + w];
		for (bit = 0u; bit < 32u; ++bit) {
			unsigned ones = 0u;

			for (k = 0u; k < STAGE0_MIRROR_COUNT; ++k)
				ones += (col[k] >> bit) & 1u;
			if (ones > STAGE0_MIRROR_COUNT / 2u)
				word |= (1u << bit);
		}
		dst[w] = word;
	}
}

static inline int stage0_mirror_clear(volatile void *mailbox_base, unsigned mirror_offset)
{
	volatile stage0_u32 *base =
		(volatile stage0_u32 *)((volatile stage0_u8 *)mailbox_base + mirror_offset);
	unsigned i;

	for (i = 0u; i < STAGE0_MIRROR_BYTES / 4u; ++i)
		base[i] = 0u;
	stage0_mb();
	for (i = 0u; i < STAGE0_MIRROR_BYTES / 4u; ++i) {
		if (base[i] != 0u)
			return 0;
	}
	return 1;
}

static inline void stage0_request_snapshot(const volatile void *mailbox_base,
					   struct stage0_record *rec)
{
	const volatile void *slot =
		(const volatile void *)((const volatile stage0_u8 *)mailbox_base + STAGE0_REQUEST_OFFSET);

	stage0_record_snapshot_slot(slot, rec);
}

static inline void stage0_request_init(struct stage0_record *req, unsigned target)
{
	stage0_record_zero(req);
	req->target = (stage0_u32)target;
}

/*
 * Shared writer for reboot requestors (UEFI boot menu, macOS kext, Linux tool):
 * writes and verifies the primary one-shot request at `mailbox_base + 0x00`
 * (magic written last), then writes and verifies the 23 mirror copies at
 * `+0x100..+0x6BF`. On mirror failure, clears `+0x00` and mirrors before
 * returning -1 so an aborted request is never left live.
 */
static inline int stage0_request_clear(volatile void *mailbox_base);

static inline int stage0_request_write(volatile void *mailbox_base, unsigned target)
{
	volatile void *slot = stage0_request_slot(mailbox_base);
	struct stage0_record req, verify;

	if (!slot || !stage0_id_is_request_target(target))
		return -1;
	stage0_request_init(&req, target);
	stage0_record_write_mmio(slot, &req, STAGE0_REQUEST_MAGIC);
	stage0_request_snapshot(mailbox_base, &verify);
	if (!stage0_record_valid(&verify, STAGE0_REQUEST_MAGIC) || verify.target != target)
		return -1;
	if (stage0_mirror_write(mailbox_base, STAGE0_REQUEST_MIRROR_OFFSET, &req) != 0) {
		(void)stage0_request_clear(mailbox_base);
		return -1;
	}
	return 0;
}

/*
 * Bounded single-record Hamming fallback for legacy single-slot writers or
 * extreme decay leaving residual bit errors after majority voting.
 *   - Magic (`STAGE0RQ`, 24 one-bits: 13 low, 11 high): <= 5 flips keeps >= 6
 *     bits from any half-written magic (>= 11) and >= 19 from cleared (24).
 *   - Body (bytes 8..63): <= 6 flips stays strictly inside half the 15-bit
 *     minimum pairwise distance between the four canonical targets (>= 9 away).
 */
#define STAGE0_REQUEST_MAGIC_CORRECTABLE_BITS 5u
#define STAGE0_REQUEST_BODY_CORRECTABLE_BITS  6u

static inline unsigned stage0_popcount64(stage0_u64 bits)
{
	unsigned count = 0u;

	while (bits != 0ULL) {
		bits &= bits - 1ULL;
		++count;
	}
	return count;
}

static inline unsigned stage0_request_recover(const struct stage0_record *rec)
{
	struct stage0_record candidate;
	const stage0_u8 *received = (const stage0_u8 *)rec;
	const stage0_u8 *expected = (const stage0_u8 *)&candidate;
	unsigned target, i, body_dist;

	if (!rec)
		return STAGE0_ID_NONE;
	if (stage0_popcount64(rec->magic ^ STAGE0_REQUEST_MAGIC) >
	    STAGE0_REQUEST_MAGIC_CORRECTABLE_BITS)
		return STAGE0_ID_NONE;
	for (target = STAGE0_ID_ANDROID; stage0_id_is_request_target(target); ++target) {
		stage0_request_init(&candidate, target);
		stage0_record_seal(&candidate, STAGE0_REQUEST_MAGIC);
		body_dist = 0u;
		for (i = sizeof(rec->magic); i < STAGE0_RECORD_BYTES &&
		     body_dist <= STAGE0_REQUEST_BODY_CORRECTABLE_BITS; ++i) {
			body_dist += stage0_popcount64((stage0_u64)(received[i] ^ expected[i]));
		}
		if (body_dist <= STAGE0_REQUEST_BODY_CORRECTABLE_BITS)
			return target;
	}
	return STAGE0_ID_NONE;
}

/*
 * Strictly validate a pending one-shot request at `mailbox_base + 0x00` without
 * modifying memory. Sets `*target_out` to 1..4 and returns 1 when valid; sets
 * `*target_out` to STAGE0_ID_NONE and returns 0 when absent or invalid.
 */
static inline int stage0_request_read(const volatile void *mailbox_base, unsigned *target_out)
{
	struct stage0_record rec;

	if (target_out)
		*target_out = STAGE0_ID_NONE;
	if (!mailbox_base || !target_out)
		return 0;
	stage0_request_snapshot(mailbox_base, &rec);
	if (!stage0_record_valid(&rec, STAGE0_REQUEST_MAGIC))
		return 0;
	*target_out = rec.target;
	return 1;
}

/*
 * First-consumer decode after reset: check primary `+0x00`, then majority-vote
 * the 23 mirrors (`+0x100..+0x6BF`), then fall back to bounded recovery.
 */
static inline unsigned stage0_request_read_after_reset(const volatile void *mailbox_base)
{
	struct stage0_record rec, consensus;
	unsigned target;

	if (!mailbox_base)
		return STAGE0_ID_NONE;
	stage0_request_snapshot(mailbox_base, &rec);
	if (stage0_record_valid(&rec, STAGE0_REQUEST_MAGIC))
		return rec.target;

	stage0_mirror_vote(mailbox_base, STAGE0_REQUEST_MIRROR_OFFSET, &consensus);
	if (stage0_record_valid(&consensus, STAGE0_REQUEST_MAGIC))
		return consensus.target;
	target = stage0_request_recover(&consensus);
	if (target != STAGE0_ID_NONE)
		return target;

	return stage0_request_recover(&rec);
}

/*
 * Invalidate a one-shot request: zero and verify all 23 mirrors first, then
 * clear and verify both magic words in `+0x00` so an interrupted clear never
 * leaves live mirrors behind a cleared primary slot.
 */
static inline int stage0_request_clear(volatile void *mailbox_base)
{
	volatile stage0_u32 *dst = (volatile stage0_u32 *)stage0_request_slot(mailbox_base);
	int mirrors_ok;

	if (!dst)
		return 0;
	mirrors_ok = stage0_mirror_clear(mailbox_base, STAGE0_REQUEST_MIRROR_OFFSET);
	dst[0] = 0u;
	dst[1] = 0u;
	stage0_mb();
	return mirrors_ok && dst[0] == 0u && dst[1] == 0u;
}

/*
 * Write a 64-byte Stage 0 -> UEFI handoff record at `mailbox_base + 0x40` with
 * magic written last.
 */
static inline void stage0_handoff_write(volatile void *mailbox_base, struct stage0_record *h)
{
	volatile void *slot = stage0_handoff_slot(mailbox_base);

	if (!slot || !h)
		return;
	stage0_record_write_mmio(slot, h, STAGE0_HANDOFF_MAGIC);
}

/*
 * Read, validate and consume a handoff record at `mailbox_base + 0x40`.
 * Returns 1 and zeroes magic at `+0x40` when valid; returns 0 without writing
 * when absent, stale or corrupt.
 */
static inline int stage0_handoff_consume(volatile void *mailbox_base, struct stage0_record *out)
{
	volatile stage0_u32 *slot = (volatile stage0_u32 *)stage0_handoff_slot(mailbox_base);
	stage0_word_a *dst = (stage0_word_a *)out;
	unsigned i;

	if (!slot || !out)
		return 0;
	stage0_record_zero(out);
	for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i)
		dst[i] = slot[i];
	if (!stage0_record_valid(out, STAGE0_HANDOFF_MAGIC))
		return 0;
	slot[0] = 0u;
	slot[1] = 0u;
	stage0_mb();
	return 1;
}

/*
 * Read and validate the cross-reboot boot-guard record at `mailbox_base + 0x80`,
 * falling back to bitwise majority voting across the 23 guard mirrors at
 * `+0x700..+0xCBF` when the primary slot decays across reset.
 * `out->target` holds `launcher_attempts` (consecutive unconfirmed UniXNULaunchDxe
 * starts); `out->attempts` holds [0]=BOOT.BIN, [2]=macOS, [3]=Linux counts
 * (Android is never counted). Zeroes `*out` and returns 0 when absent or invalid.
 */
static inline int stage0_guard_read(const volatile void *mailbox_base, struct stage0_record *out)
{
	const volatile void *slot;

	if (!out)
		return 0;
	stage0_record_zero(out);
	if (!mailbox_base)
		return 0;
	slot = (const volatile void *)((const volatile stage0_u8 *)mailbox_base + STAGE0_GUARD_OFFSET);
	stage0_record_snapshot_slot(slot, out);
	if (stage0_record_valid(out, STAGE0_GUARD_MAGIC))
		return 1;
	stage0_mirror_vote(mailbox_base, STAGE0_GUARD_MIRROR_OFFSET, out);
	if (stage0_record_valid(out, STAGE0_GUARD_MAGIC))
		return 1;
	stage0_record_zero(out);
	return 0;
}

/*
 * Write and verify the cross-reboot boot-guard record at `mailbox_base + 0x80`
 * (magic written last), then write and verify the 23 guard mirrors at
 * `+0x700..+0xCBF`. Returns 0 on verified write, -1 on failure.
 */
static inline int stage0_guard_write(volatile void *mailbox_base, struct stage0_record *g)
{
	volatile void *slot = stage0_guard_slot(mailbox_base);
	struct stage0_record verify;
	unsigned i;

	if (!slot || !g)
		return -1;
	stage0_record_zero(&verify);
	g->flags = 0u;
	g->request_target = 0u;
	g->keys = 0u;
	g->boot_mode = 0u;
	g->attempts[STAGE0_ID_ANDROID] = 0u;
	if (g->target > STAGE0_ATTEMPT_CAP)
		g->target = STAGE0_ATTEMPT_CAP;
	for (i = 0u; i < 4u; ++i) {
		if (g->attempts[i] > STAGE0_ATTEMPT_CAP)
			g->attempts[i] = STAGE0_ATTEMPT_CAP;
	}
	stage0_record_write_mmio(slot, g, STAGE0_GUARD_MAGIC);
	stage0_record_snapshot_slot(slot, &verify);
	if (!stage0_record_valid(&verify, STAGE0_GUARD_MAGIC) ||
	    !stage0_record_equal_words(&verify, g))
		return -1;
	if (stage0_mirror_write(mailbox_base, STAGE0_GUARD_MIRROR_OFFSET, g) != 0) {
		volatile stage0_u32 *gd = (volatile stage0_u32 *)slot;

		(void)stage0_mirror_clear(mailbox_base, STAGE0_GUARD_MIRROR_OFFSET);
		gd[0] = 0u;
		gd[1] = 0u;
		stage0_mb();
		return -1;
	}
	return 0;
}

/*
 * Increment `attempts[slot_index]` (0=BOOT.BIN, 2=macOS, 3=Linux) before
 * handing off to an OS, resetting `launcher_attempts` (`target`) to 0.
 * Returns the updated counter (>0) on success, or 0 on error.
 */
static inline stage0_u32 stage0_guard_note_attempt(volatile void *mailbox_base, unsigned slot_index)
{
	struct stage0_record g;

	if (!mailbox_base || slot_index >= 4u || slot_index == STAGE0_ID_ANDROID)
		return 0u;
	(void)stage0_guard_read(mailbox_base, &g);
	g.target = 0u;
	g.attempts[slot_index] = stage0_sat_inc(g.attempts[slot_index]);
	if (stage0_guard_write(mailbox_base, &g) != 0)
		return 0u;
	return g.attempts[slot_index];
}

/*
 * Increment `launcher_attempts` (`target`) in `+0x80` before starting UniXNU.efi
 * or entering the launcher failure prompt, preserving OS `attempts[0..3]`.
 * Returns the updated counter (>0) on success, or 0 on error.
 */
static inline stage0_u32 stage0_guard_note_launcher(volatile void *mailbox_base)
{
	struct stage0_record g;

	if (!mailbox_base)
		return 0u;
	(void)stage0_guard_read(mailbox_base, &g);
	g.target = stage0_sat_inc(g.target);
	if (stage0_guard_write(mailbox_base, &g) != 0)
		return 0u;
	return g.target;
}

/*
 * Reset `launcher_attempts` (`target`) to 0 while preserving OS `attempts[0..3]`.
 */
static inline int stage0_guard_clear_launcher(volatile void *mailbox_base)
{
	struct stage0_record g;

	if (!mailbox_base)
		return -1;
	if (!stage0_guard_read(mailbox_base, &g) || g.target == 0u)
		return 0;
	g.target = 0u;
	return stage0_guard_write(mailbox_base, &g);
}

/*
 * Clear all boot-guard mirrors (`+0x700..+0xCBF`) first, then clear primary
 * `+0x80` (and any unconsumed handoff magic at `+0x40`, never touching `+0x00`
 * or `+0x100..+0x6BF` one-shot requests) once an OS reaches its login screen
 * or desktop. Verifies all mirror words and primary magic read back 0.
 * Returns 0 on success, -1 on invalid pointer or read-back failure.
 */
static inline int stage0_guard_clear(volatile void *mailbox_base)
{
	volatile stage0_u32 *gd = (volatile stage0_u32 *)stage0_guard_slot(mailbox_base);
	volatile stage0_u32 *ho = (volatile stage0_u32 *)stage0_handoff_slot(mailbox_base);
	struct stage0_record check_ho;
	int mirrors_ok;
	unsigned i;

	if (!gd || !ho)
		return -1;
	mirrors_ok = stage0_mirror_clear(mailbox_base, STAGE0_GUARD_MIRROR_OFFSET);
	stage0_record_zero(&check_ho);
	gd[0] = 0u;
	gd[1] = 0u;
	stage0_mb();
	for (i = 2u; i < STAGE0_RECORD_BYTES / 4u; ++i)
		gd[i] = 0u;
	stage0_mb();
	stage0_record_snapshot_slot(ho, &check_ho);
	if (stage0_record_valid(&check_ho, STAGE0_HANDOFF_MAGIC)) {
		ho[0] = 0u;
		ho[1] = 0u;
		stage0_mb();
	}
	if (!mirrors_ok)
		return -1;
	for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i) {
		if (gd[i] != 0u)
			return -1;
	}
	return 0;
}

/* ---- Stage 0 pure decision state machine ---- */

enum stage0_dest {
	STAGE0_DEST_ANDROID = 0, /* hand off ABL state to embedded Android kernel */
	STAGE0_DEST_UEFI    = 1  /* jump to BootShim + board UEFI */
};

struct stage0_in {
	int      can_run;        /* 1 when entered at EL1 with MMU off */
	int      have_android;   /* 1 when boot_a carries an Android kernel */
	int      have_uefi;      /* 1 when boot_a carries BootShim + UEFI */
	unsigned boot_mode;      /* STAGE0_MODE_* from /chosen/bootargs */
	unsigned request_target; /* validated target from +0x00 (1..4), or STAGE0_ID_NONE */
	unsigned keys;           /* debounced STAGE0_KEY_* bitmask */
};

struct stage0_out {
	enum stage0_dest dest;
	unsigned         target;
	int              clear_request;
	enum stage0_dest dest_if_clear_fails;
	unsigned         target_if_clear_fails;
};

/*
 * Decision order:
 *   1. Off-mode charging or recovery (or unreadable FDT): hand off to Android
 *      when Android is present; without Android, proceed normally to UEFI.
 *   2. Valid one-shot request record at mailbox +0x00 (target in 1..4): clear
 *      magic and read back before jumping to target; if clear/read-back fails,
 *      go to default (UEFI). Invalid records are ignored and never cleared.
 *   3. Volume key held: enter UEFI and tell it to force-display the menu.
 *   4. Otherwise: enter UEFI if installed, else Android.
 */
static inline void stage0_decide(const struct stage0_in *in, struct stage0_out *out)
{
	enum stage0_dest def = in->have_uefi ? STAGE0_DEST_UEFI : STAGE0_DEST_ANDROID;

	out->dest = def;
	out->target = STAGE0_ID_NONE;
	out->clear_request = 0;
	out->dest_if_clear_fails = def;
	out->target_if_clear_fails = STAGE0_ID_NONE;

	if (!in->can_run) {
		out->dest = in->have_android ? STAGE0_DEST_ANDROID : STAGE0_DEST_UEFI;
		return;
	}

	if (in->boot_mode != STAGE0_MODE_NORMAL && in->have_android) {
		out->dest = STAGE0_DEST_ANDROID;
		return;
	}

	if (stage0_id_is_request_target(in->request_target)) {
		out->clear_request = 1;
		if (in->request_target == STAGE0_ID_ANDROID) {
			if (in->have_android) {
				out->dest = STAGE0_DEST_ANDROID;
				out->target = STAGE0_ID_ANDROID;
			} else {
				out->dest = STAGE0_DEST_UEFI;
				out->target = STAGE0_ID_NONE;
			}
		} else {
			if (in->have_uefi) {
				out->dest = STAGE0_DEST_UEFI;
				out->target = in->request_target;
			} else {
				out->dest = STAGE0_DEST_ANDROID;
				out->target = STAGE0_ID_NONE;
			}
		}
		return;
	}

	if ((in->keys & STAGE0_KEY_VOL_MASK) != 0u) {
		if (in->have_uefi) {
			out->dest = STAGE0_DEST_UEFI;
			out->target = STAGE0_ID_MENU;
		} else {
			out->dest = STAGE0_DEST_ANDROID;
			out->target = STAGE0_ID_NONE;
		}
		return;
	}

	out->dest = def;
	out->target = STAGE0_ID_NONE;
}

static inline stage0_u32 stage0_finalize_decision(
	const struct stage0_in *in,
	struct stage0_out *out,
	int clear_ok)
{
	stage0_u32 flags = 0u;

	if (in->have_android)
		flags |= STAGE0_HF_HAVE_ANDROID;
	if (out->clear_request) {
		if (clear_ok) {
			flags |= STAGE0_HF_REQ_CLEARED;
		} else {
			flags |= STAGE0_HF_REQ_CLEAR_ERR;
			out->dest = out->dest_if_clear_fails;
			out->target = out->target_if_clear_fails;
		}
	}
	if (out->target == STAGE0_ID_MENU)
		flags |= STAGE0_HF_FORCE_MENU;
	return flags;
}

/*
 * Emit the Stage 0 -> UEFI handoff record at `mailbox_base + 0x40`, carrying
 * `attempts` from the persistent guard slot at `+0x80` (or, if `+0x80` is empty,
 * from an unconsumed valid handoff record already at `+0x40`).
 */
static inline void stage0_emit_handoff(
	volatile void *mailbox_base,
	const struct stage0_in *in,
	const struct stage0_out *out,
	stage0_u32 flags)
{
	const volatile stage0_u32 *slot =
		(const volatile stage0_u32 *)stage0_handoff_slot(mailbox_base);
	struct stage0_record prev, h;
	unsigned i;

	if (!slot)
		return;
	stage0_record_zero(&h);
	if (stage0_guard_read(mailbox_base, &prev)) {
		for (i = 0u; i < 4u; ++i)
			h.attempts[i] = prev.attempts[i];
	} else {
		stage0_record_zero(&prev);
		for (i = 0u; i < STAGE0_RECORD_BYTES / 4u; ++i)
			((stage0_word_a *)&prev)[i] = slot[i];
		if (stage0_record_valid(&prev, STAGE0_HANDOFF_MAGIC)) {
			for (i = 0u; i < 4u; ++i)
				h.attempts[i] = prev.attempts[i];
		}
	}
	h.flags = flags;
	h.request_target = stage0_id_is_request_target(in->request_target)
		? (stage0_u32)in->request_target
		: 0u;
	h.target = (stage0_u32)out->target;
	h.keys = (stage0_u32)in->keys;
	h.boot_mode = (stage0_u32)in->boot_mode;
	stage0_handoff_write(mailbox_base, &h);
}

/* ---- Stage 0 binary parameter block populated by tools/boot-hook.py ---- */

#define STAGE0_META_BYTES    256u
#define STAGE0_BOOTARG_CAP   64u
#define STAGE0_STACK_BYTES   8192u

struct stage0_meta {
	char       magic[16];          /*   0: "STAGE0-META-V1\0\0" */
	stage0_u64 stage0_offset;      /*  16: _start byte offset from arm64 Image base */
	stage0_u32 orig_code1;         /*  24: Android kernel code1 branch (0 if standalone) */
	stage0_u32 have_android;       /*  28: 1 if Android kernel present, 0 if standalone */
	stage0_u64 uefi_offset;        /*  32: BootShim byte offset from arm64 Image base */
	stage0_u64 uefi_size;          /*  40: BootShim byte length */
	stage0_u64 orig_image_size;    /*  48: Android kernel original image_size */
	stage0_u64 orig_kernel_size;   /*  56: Android kernel original file size */
	stage0_u64 spmi_core;          /*  64: SPMI arbiter core base */
	stage0_u64 spmi_cnfg;          /*  72: SPMI arbiter config base */
	stage0_u64 spmi_obsv;          /*  80: SPMI observer channels base */
	stage0_u64 mailbox_base;       /*  88: 4 KiB mailbox physical address in CVP */
	stage0_u64 splash_base;        /*  96: ABL cont_splash framebuffer base */
	stage0_u64 splash_size;        /* 104: ABL cont_splash framebuffer size */
	stage0_u16 pon_ppid;           /* 112: PMIC PON PPID */
	stage0_u16 gpio_ppid;          /* 114: PMIC GPIO PPID */
	stage0_u8  pon_power_bit;      /* 116: active-high power bit in PON INT_RT_STS */
	stage0_u8  pon_vol_up_bit;     /* 117: active-high vol-up bit in PON INT_RT_STS */
	stage0_u8  pon_vol_down_bit;   /* 118: active-high vol-down bit in PON INT_RT_STS */
	stage0_u8  gpio_vol_up_bit;    /* 119: active-low vol-up bit in GPIO INT_RT_STS */
	stage0_u8  gpio_vol_down_bit;  /* 120: active-low vol-down bit in GPIO INT_RT_STS */
	stage0_u8  reserved0[7];       /* 121: 0 */
	char       charger_args[STAGE0_BOOTARG_CAP];  /* 128: space-separated charger tokens */
	char       recovery_args[STAGE0_BOOTARG_CAP]; /* 192: space-separated recovery tokens */
};

typedef char stage0_meta_size_check[(sizeof(struct stage0_meta) == STAGE0_META_BYTES) ? 1 : -1];

#ifdef __cplusplus
}
#endif

#endif /* BOOT_STAGE0_HANDOFF_H */
