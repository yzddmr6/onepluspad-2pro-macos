/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host unit tests for boot/stage0/handoff.h and boot/stage0/stage0_fdt.h:
 *   - 4 KiB mailbox layout (+0x00 request record, +0x40 handoff record) sharing
 *     `struct stage0_record` and validation/write primitives via distinct magics;
 *   - Shared request writer (`stage0_request_write`), all 512 single-bit flips
 *     rejected without clearing, semantic invalid records untouched, and Stage 0
 *     clear + read-back;
 *   - Stage 0 decision order (charger/recovery, valid request clear + clear-failure
 *     fallback to default, invalid untouched, volume keys, default) across named
 *     flows and exhaustive input combinations;
 *   - FDT /chosen/bootargs token classification and structural validation.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../../boot/stage0/handoff.h"
#include "../../boot/stage0/stage0_fdt.h"

static int g_checks;
static int g_fails;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		++g_checks;                                                    \
		if (!(cond)) {                                                 \
			++g_fails;                                             \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);   \
			fprintf(stderr, __VA_ARGS__);                          \
			fprintf(stderr, "\n");                                 \
		}                                                              \
	} while (0)

static void test_layout_invariants(void)
{
	CHECK(STAGE0_MAILBOX_BYTES == 4096u, "mailbox 4 KiB");
	CHECK(STAGE0_REQUEST_OFFSET == 0x00u, "request at +0x00");
	CHECK(STAGE0_HANDOFF_OFFSET == 0x40u, "handoff at +0x40");
	CHECK(STAGE0_GUARD_OFFSET == 0x80u, "guard at +0x80");
	CHECK(STAGE0_MAILBOX_USED == 0xC0u, "mailbox primary slots 192 B");
	CHECK(STAGE0_MIRROR_COUNT == 23u, "23 cross-reset mirrors per bank");
	CHECK(STAGE0_REQUEST_MIRROR_OFFSET == 0x100u, "request mirrors at +0x100");
	CHECK(STAGE0_GUARD_MIRROR_OFFSET == 0x700u, "guard mirrors at +0x700");
	CHECK(STAGE0_REQUEST_MIRROR_OFFSET + STAGE0_MIRROR_BYTES <= STAGE0_GUARD_MIRROR_OFFSET,
	      "request and guard mirror banks do not overlap");
	CHECK(STAGE0_MAILBOX_TOTAL_USED <= STAGE0_MAILBOX_BYTES, "mirror banks fit inside 4 KiB page");
	CHECK(STAGE0_REQUEST_MAGIC != STAGE0_HANDOFF_MAGIC &&
	      STAGE0_REQUEST_MAGIC != STAGE0_GUARD_MAGIC &&
	      STAGE0_HANDOFF_MAGIC != STAGE0_GUARD_MAGIC, "distinct magics");

	CHECK(sizeof(struct stage0_record) == 64u, "record size 64");
	CHECK(offsetof(struct stage0_record, magic) == 0u, "magic offset 0");
	CHECK(offsetof(struct stage0_record, version) == 8u, "version offset 8");
	CHECK(offsetof(struct stage0_record, flags) == 12u, "flags offset 12");
	CHECK(offsetof(struct stage0_record, request_target) == 16u, "request_target offset 16");
	CHECK(offsetof(struct stage0_record, target) == 20u, "target offset 20");
	CHECK(offsetof(struct stage0_record, keys) == 24u, "keys offset 24");
	CHECK(offsetof(struct stage0_record, boot_mode) == 28u, "boot_mode offset 28");
	CHECK(offsetof(struct stage0_record, attempts) == 32u, "attempts offset 32");
	CHECK(offsetof(struct stage0_record, reserved) == 48u, "reserved offset 48");
	CHECK(offsetof(struct stage0_record, checksum) == 60u, "checksum offset 60");

	CHECK(sizeof(struct stage0_meta) == 256u, "stage0_meta size 256");
	CHECK(offsetof(struct stage0_meta, stage0_offset) == 16u, "stage0_offset 16");
	CHECK(offsetof(struct stage0_meta, orig_code1) == 24u, "orig_code1 24");
	CHECK(offsetof(struct stage0_meta, uefi_offset) == 32u, "uefi_offset 32");
	CHECK(offsetof(struct stage0_meta, mailbox_base) == 88u, "mailbox_base 88");
}

static void assert_invalid_request_untouched(const struct stage0_record *bad, const char *label)
{
	stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
	struct stage0_in in = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u };
	struct stage0_out out;
	unsigned target = 99u;

	memset(mailbox, 0, sizeof(mailbox));
	memcpy(mailbox + STAGE0_REQUEST_OFFSET, bad, STAGE0_RECORD_BYTES);

	CHECK(stage0_request_read(mailbox, &target) == 0, "%s: read must reject", label);
	CHECK(target == STAGE0_ID_NONE, "%s: target_out must be NONE", label);
	in.request_target = target;
	stage0_decide(&in, &out);
	CHECK(out.clear_request == 0, "%s: invalid request must not set clear_request", label);
	CHECK(memcmp(mailbox + STAGE0_REQUEST_OFFSET, bad, STAGE0_RECORD_BYTES) == 0,
	      "%s: invalid request slot must stay untouched", label);
}

static void test_request_recovery_after_reset(void)
{
	_Alignas(4) stage0_u8 mailbox[STAGE0_MAILBOX_BYTES] = {0};
	stage0_u8 expected[STAGE0_RECORD_BYTES];
	struct stage0_record encodings[STAGE0_ID_MENU];
	unsigned id, other, byte, bit, k;

	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
	      "an empty mailbox cannot be recovered");
	for (id = STAGE0_ID_ANDROID; id <= STAGE0_ID_MENU; ++id) {
		CHECK(stage0_request_write(mailbox, id) == 0, "encode target %u", id);
		memcpy(&encodings[id - 1u], mailbox, STAGE0_RECORD_BYTES);
	}
	for (id = STAGE0_ID_ANDROID; id <= STAGE0_ID_MENU; ++id) {
		for (other = id + 1u; other <= STAGE0_ID_MENU; ++other) {
			const stage0_u8 *a = (const stage0_u8 *)&encodings[id - 1u];
			const stage0_u8 *b = (const stage0_u8 *)&encodings[other - 1u];
			unsigned distance = 0u;

			for (byte = 0; byte < STAGE0_RECORD_BYTES; ++byte)
				for (bit = 0; bit < 8u; ++bit)
					distance += ((a[byte] ^ b[byte]) >> bit) & 1u;
			CHECK(distance >= 15u, "targets %u and %u must be at least 15 bits apart", id, other);
		}

		/* Legacy single-slot (+0x00 only, mirrors zeroed) recovery & rejection bounds. */
		memset(mailbox, 0, sizeof(mailbox));
		memcpy(mailbox, &encodings[id - 1u], STAGE0_RECORD_BYTES);
		memcpy(expected, mailbox, sizeof(expected));
		for (byte = 0; byte < STAGE0_RECORD_BYTES; ++byte) {
			for (bit = 0; bit < 8u; ++bit) {
				mailbox[byte] ^= (stage0_u8)(1u << bit);
				CHECK(stage0_request_read_after_reset(mailbox) == id,
				      "single-slot decode target %u with flip at %u:%u", id, byte, bit);
				mailbox[byte] ^= (stage0_u8)(1u << bit);
			}
		}
		CHECK(memcmp(expected, mailbox, sizeof(expected)) == 0,
		      "recovery must leave the record intact");
		mailbox[0] ^= 0x03u;
		mailbox[1] ^= 0x04u;
		mailbox[6] ^= 0x02u;
		mailbox[7] ^= 0x01u;
		mailbox[0x20] ^= 0x01u;
		mailbox[0x26] ^= 0x02u;
		mailbox[0x3c] ^= 0x04u;
		mailbox[0x3d] ^= 0x10u;
		mailbox[0x3e] ^= 0x80u;
		mailbox[0x3f] ^= 0x20u;
		CHECK(stage0_request_read_after_reset(mailbox) == id,
		      "single-slot target %u recovers 5 magic + 6 body flips", id);
		mailbox[2] ^= 0x01u;
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "single-slot target %u rejects 6 magic flips", id);
		memcpy(mailbox, expected, STAGE0_RECORD_BYTES);
		memset(mailbox, 0, sizeof(stage0_u32));
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "publication with the first magic word missing");
		memcpy(mailbox, expected, STAGE0_RECORD_BYTES);
		memset(mailbox + sizeof(stage0_u32), 0, sizeof(stage0_u32));
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "publication with the second magic word missing");
		memcpy(mailbox, expected, STAGE0_RECORD_BYTES);
		CHECK(stage0_request_clear(mailbox) == 1, "consume recovery target %u", id);
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "a consumed request cannot be recovered");

		/* Full 23-mirror majority vote survives trashed +0x00 and heavy per-mirror flips. */
		memset(mailbox, 0, sizeof(mailbox));
		CHECK(stage0_request_write(mailbox, id) == 0, "write mirrored target %u", id);
		memset(mailbox, 0xFF, STAGE0_RECORD_BYTES);
		for (k = 0u; k < STAGE0_MIRROR_COUNT; ++k) {
			stage0_u8 *m = mailbox + STAGE0_REQUEST_MIRROR_OFFSET + k * STAGE0_RECORD_BYTES;

			for (unsigned e = 0u; e < 10u; ++e) {
				unsigned pos = (k * 13u + e * 7u) % STAGE0_RECORD_BYTES;
				m[pos] ^= (stage0_u8)(1u << ((k + e) & 7u));
			}
		}
		CHECK(stage0_request_read_after_reset(mailbox) == id,
		      "23-mirror majority recovers target %u with trashed +0x00 and 10 flips/mirror", id);
		CHECK(stage0_request_clear(mailbox) == 1, "consume mirrored target %u", id);
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "consumed mirrored target %u cannot be recovered", id);

		/* Partial mirror write (< majority, primary unwritten) must not decode. */
		memset(mailbox, 0, sizeof(mailbox));
		for (k = 0u; k < STAGE0_MIRROR_COUNT / 2u; ++k) {
			memcpy(mailbox + STAGE0_REQUEST_MIRROR_OFFSET + k * STAGE0_RECORD_BYTES,
			       &encodings[id - 1u], STAGE0_RECORD_BYTES);
		}
		CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
		      "partial mirror publication (< majority) rejected for target %u", id);
	}

	/* Hardware capture from OPD2413 (3 flips at +0x20, +0x3d, +0x3f) & PR #35 (4 flips). */
	memset(mailbox, 0, sizeof(mailbox));
	memcpy(mailbox, &encodings[STAGE0_ID_ANDROID - 1u], STAGE0_RECORD_BYTES);
	mailbox[0x20] ^= 0x01u;
	mailbox[0x3d] ^= 0x10u;
	mailbox[0x3f] ^= 0x20u;
	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_ANDROID,
	      "recover 3-flip OPD2413 hardware sample");
	mailbox[0x26] ^= 0x02u;
	mailbox[0x3e] ^= 0x80u;
	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_ANDROID,
	      "recover combined 5-flip OPD2413 hardware sample");
	{
		struct stage0_in in = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u };
		struct stage0_out out;
		stage0_u32 flags;

		in.request_target = stage0_request_read_after_reset(mailbox);
		CHECK(in.request_target == STAGE0_ID_ANDROID, "recovered target decoded");
		stage0_decide(&in, &out);
		CHECK(out.clear_request && out.dest == STAGE0_DEST_ANDROID,
		      "recovered Android request must still be cleared before use");
		flags = stage0_finalize_decision(&in, &out, 0);
		CHECK(out.dest == STAGE0_DEST_UEFI && out.target == STAGE0_ID_NONE &&
		      (flags & STAGE0_HF_REQ_CLEAR_ERR) != 0u &&
		      (flags & STAGE0_HF_HAVE_ANDROID) != 0u,
		      "failed clear of recovered request alerts UEFI with STAGE0_HF_REQ_CLEAR_ERR");
	}
	mailbox[0x30] ^= 0x04u;
	mailbox[0x31] ^= 0x08u; /* 7 body bits total -> outside 6-bit radius */
	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
	      "seven body errors stay outside the single-slot recovery radius");
	memset(mailbox, 0, sizeof(mailbox));
	memcpy(mailbox, &encodings[STAGE0_ID_ANDROID - 1u], STAGE0_RECORD_BYTES);
	mailbox[0x14] ^= 0x03u;
	mailbox[0x3c] ^= 0x88u;
	mailbox[0x3d] ^= 0xb0u;
	mailbox[0x3e] ^= 0x04u;
	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_NONE,
	      "an eight-bit move toward macOS stays outside the bounded correction radius");
}

static void test_request_record(void)
{
	stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
	stage0_u8 zero_slot[STAGE0_RECORD_BYTES];
	struct stage0_record sentinel_ho, ho_out, crafted;
	unsigned got = 99u;

	memset(mailbox, 0, sizeof(mailbox));
	memset(zero_slot, 0, sizeof(zero_slot));

	/* Writer rejects NULL and targets outside 1..4 without touching memory. */
	CHECK(stage0_request_write(NULL, STAGE0_ID_ANDROID) == -1, "NULL mailbox rejected");
	CHECK(stage0_request_write(mailbox, STAGE0_ID_NONE) == -1, "target 0 rejected");
	CHECK(stage0_request_write(mailbox, 5u) == -1, "target 5 rejected");
	CHECK(stage0_request_write(mailbox, 0xC1u) == -1, "legacy SDAM byte 0xC1 rejected");
	CHECK(memcmp(mailbox, zero_slot, STAGE0_RECORD_BYTES) == 0, "rejected writes leave +0x00 zero");
	CHECK(stage0_request_read(NULL, &got) == 0 && got == STAGE0_ID_NONE, "NULL read safe");
	CHECK(stage0_request_read(mailbox, NULL) == 0, "NULL target_out safe");
	CHECK(stage0_request_clear(NULL) == 0, "NULL clear fails");

	/* Place a valid handoff at +0x40 to confirm +0x00 operations never clobber +0x40. */
	memset(&sentinel_ho, 0, sizeof(sentinel_ho));
	sentinel_ho.flags = STAGE0_HF_HAVE_ANDROID;
	sentinel_ho.target = STAGE0_ID_MACOS;
	sentinel_ho.attempts[2] = 2u;
	stage0_handoff_write(mailbox, &sentinel_ho);

	for (unsigned id = STAGE0_ID_ANDROID; id <= STAGE0_ID_MENU; ++id) {
		const struct stage0_record *slot0 =
			(const struct stage0_record *)(mailbox + STAGE0_REQUEST_OFFSET);

		CHECK(stage0_request_write(mailbox, id) == 0, "write target %u", id);
		CHECK(slot0->magic == STAGE0_REQUEST_MAGIC, "request magic set");
		CHECK(slot0->version == STAGE0_RECORD_VERSION, "request version 1");
		CHECK(slot0->target == id, "request target %u", id);
		CHECK(stage0_record_valid(slot0, STAGE0_REQUEST_MAGIC) == 1, "valid as request");
		CHECK(stage0_record_valid(slot0, STAGE0_HANDOFF_MAGIC) == 0, "rejected as handoff");
		CHECK(stage0_request_read(mailbox, &got) == 1 && got == id, "read target %u", id);

		/* Every single-bit flip across all 64 bytes (512 bits) must be rejected and left untouched. */
		for (unsigned byte = 0u; byte < STAGE0_RECORD_BYTES; ++byte) {
			for (unsigned bit = 0u; bit < 8u; ++bit) {
				struct stage0_record bad = *slot0;

				((stage0_u8 *)&bad)[byte] ^= (stage0_u8)(1u << bit);
				assert_invalid_request_untouched(&bad, "request bitflip");
			}
		}

		/* Stage 0 clears magic and verifies read-back; +0x40 remains intact. */
		CHECK(stage0_request_clear(mailbox) == 1, "clear target %u", id);
		CHECK(slot0->magic == 0ULL, "clear zeroed request magic");
		CHECK(slot0->target == id, "clear only zeroes magic");
		CHECK(stage0_request_read(mailbox, &got) == 0 && got == STAGE0_ID_NONE,
		      "cleared request no longer valid");
	}

	CHECK(stage0_handoff_consume(mailbox, &ho_out) == 1 && ho_out.attempts[2] == 2u,
	      "+0x40 handoff survived +0x00 request writes and clears");

	/* Semantically invalid records sealed with a valid CRC-32 must be ignored and never cleared. */
	memset(&crafted, 0, sizeof(crafted));
	crafted.target = STAGE0_ID_ANDROID;
	stage0_record_seal(&crafted, STAGE0_HANDOFF_MAGIC);
	assert_invalid_request_untouched(&crafted, "handoff magic in request slot");

	memset(&crafted, 0, sizeof(crafted));
	crafted.magic = STAGE0_REQUEST_MAGIC;
	crafted.version = 2u;
	crafted.target = STAGE0_ID_ANDROID;
	crafted.checksum = stage0_crc32((const stage0_u8 *)&crafted, STAGE0_RECORD_BODY);
	assert_invalid_request_untouched(&crafted, "unknown version 2");

	memset(&crafted, 0, sizeof(crafted));
	crafted.target = STAGE0_ID_NONE;
	stage0_record_seal(&crafted, STAGE0_REQUEST_MAGIC);
	assert_invalid_request_untouched(&crafted, "target 0 sealed");

	memset(&crafted, 0, sizeof(crafted));
	crafted.target = 5u;
	stage0_record_seal(&crafted, STAGE0_REQUEST_MAGIC);
	assert_invalid_request_untouched(&crafted, "target 5 sealed");

	memset(&crafted, 0, sizeof(crafted));
	crafted.target = STAGE0_ID_LINUX;
	crafted.flags = STAGE0_HF_FORCE_MENU;
	stage0_record_seal(&crafted, STAGE0_REQUEST_MAGIC);
	assert_invalid_request_untouched(&crafted, "non-zero flags in request");

	memset(&crafted, 0, sizeof(crafted));
	crafted.magic = STAGE0_REQUEST_MAGIC;
	crafted.version = STAGE0_RECORD_VERSION;
	crafted.target = STAGE0_ID_MACOS;
	crafted.reserved[1] = 1u;
	crafted.checksum = stage0_crc32((const stage0_u8 *)&crafted, STAGE0_RECORD_BODY);
	assert_invalid_request_untouched(&crafted, "non-zero reserved word");
}

static void test_handoff_record(void)
{
	stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
	struct stage0_record in_ho, out_ho;
	unsigned req_target = 0u;

	memset(mailbox, 0, sizeof(mailbox));
	CHECK(stage0_handoff_consume(mailbox, &out_ho) == 0, "all-zero handoff slot rejected");

	/* Write a pending request at +0x00 to ensure +0x40 operations leave +0x00 untouched. */
	CHECK(stage0_request_write(mailbox, STAGE0_ID_ANDROID) == 0, "seed +0x00 request");

	memset(&in_ho, 0, sizeof(in_ho));
	in_ho.flags = STAGE0_HF_REQ_CLEARED | STAGE0_HF_HAVE_ANDROID;
	in_ho.request_target = STAGE0_ID_LINUX;
	in_ho.target = STAGE0_ID_LINUX;
	in_ho.keys = STAGE0_KEY_VOL_DOWN;
	in_ho.boot_mode = STAGE0_MODE_NORMAL;
	in_ho.attempts[0] = 1u;
	in_ho.attempts[3] = 2u;

	stage0_handoff_write(mailbox, &in_ho);
	const struct stage0_record *slot1 =
		(const struct stage0_record *)(mailbox + STAGE0_HANDOFF_OFFSET);
	CHECK(stage0_record_valid(slot1, STAGE0_HANDOFF_MAGIC) == 1, "written handoff valid");
	CHECK(stage0_record_valid(slot1, STAGE0_REQUEST_MAGIC) == 0, "handoff rejected as request");

	/* Flip every single bit across all 64 bytes of +0x40: each must fail and stay untouched. */
	for (unsigned byte = 0u; byte < STAGE0_RECORD_BYTES; ++byte) {
		for (unsigned bit = 0u; bit < 8u; ++bit) {
			stage0_u8 bad_mb[STAGE0_MAILBOX_BYTES];
			struct stage0_record orig_bad, tmp;

			memcpy(bad_mb, mailbox, sizeof(bad_mb));
			bad_mb[STAGE0_HANDOFF_OFFSET + byte] ^= (stage0_u8)(1u << bit);
			memcpy(&orig_bad, bad_mb + STAGE0_HANDOFF_OFFSET, sizeof(orig_bad));
			CHECK(stage0_handoff_consume(bad_mb, &tmp) == 0,
			      "corrupt handoff byte %u bit %u accepted", byte, bit);
			CHECK(memcmp(bad_mb + STAGE0_HANDOFF_OFFSET, &orig_bad, sizeof(orig_bad)) == 0,
			      "corrupt handoff untouched");
		}
	}

	/* First consume succeeds and clears magic at +0x40; second consume rejects; +0x00 intact. */
	memset(&out_ho, 0, sizeof(out_ho));
	CHECK(stage0_handoff_consume(mailbox, &out_ho) == 1, "valid handoff consumed");
	CHECK(out_ho.request_target == STAGE0_ID_LINUX && out_ho.target == STAGE0_ID_LINUX &&
	      out_ho.keys == STAGE0_KEY_VOL_DOWN && out_ho.attempts[3] == 2u,
	      "consumed handoff fields match");
	CHECK(slot1->magic == 0ULL, "consume cleared magic at +0x40");
	CHECK(stage0_handoff_consume(mailbox, &out_ho) == 0, "second consume rejected");
	CHECK(stage0_request_read(mailbox, &req_target) == 1 && req_target == STAGE0_ID_ANDROID,
	      "+0x00 request untouched by +0x40 consume");
}

static void test_named_decisions_and_mailbox_flows(void)
{
	struct scenario {
		const char      *name;
		struct stage0_in in;
		int              clear_ok;
		enum stage0_dest want_dest;
		unsigned         want_target;
		int              want_clear;
		stage0_u32       want_flags;
	};
	static const struct scenario cases[] = {
		{
			"charger with Android -> Android untouched, pending request not consumed",
			{ 1, 1, 1, STAGE0_MODE_CHARGER, STAGE0_ID_MACOS, STAGE0_KEY_VOL_UP },
			1, STAGE0_DEST_ANDROID, STAGE0_ID_NONE, 0,
			STAGE0_HF_HAVE_ANDROID
		},
		{
			"recovery with Android -> Android untouched",
			{ 1, 1, 1, STAGE0_MODE_RECOVERY, STAGE0_ID_MENU, STAGE0_KEY_VOL_DOWN },
			1, STAGE0_DEST_ANDROID, STAGE0_ID_NONE, 0,
			STAGE0_HF_HAVE_ANDROID
		},
		{
			"charger without Android -> continues to UEFI",
			{ 1, 0, 1, STAGE0_MODE_CHARGER, STAGE0_ID_NONE, 0u },
			1, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 0,
			0u
		},
		{
			"recovery without Android + vol-down -> UEFI forced menu",
			{ 1, 0, 1, STAGE0_MODE_RECOVERY, STAGE0_ID_NONE, STAGE0_KEY_VOL_DOWN },
			1, STAGE0_DEST_UEFI, STAGE0_ID_MENU, 0,
			STAGE0_HF_FORCE_MENU
		},
		{
			"one-shot Android cleared -> Android",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_ANDROID, 0u },
			1, STAGE0_DEST_ANDROID, STAGE0_ID_ANDROID, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEARED
		},
		{
			"one-shot Android clear fails -> default UEFI (no reboot loop)",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_ANDROID, 0u },
			0, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEAR_ERR
		},
		{
			"one-shot Android without Android installed -> cleared, UEFI default",
			{ 1, 0, 1, STAGE0_MODE_NORMAL, STAGE0_ID_ANDROID, 0u },
			1, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 1,
			STAGE0_HF_REQ_CLEARED
		},
		{
			"one-shot macOS cleared -> UEFI target macOS",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_MACOS, 0u },
			1, STAGE0_DEST_UEFI, STAGE0_ID_MACOS, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEARED
		},
		{
			"one-shot Linux cleared -> UEFI target Linux",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_LINUX, 0u },
			1, STAGE0_DEST_UEFI, STAGE0_ID_LINUX, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEARED
		},
		{
			"one-shot Menu cleared -> UEFI forced menu",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_MENU, 0u },
			1, STAGE0_DEST_UEFI, STAGE0_ID_MENU, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEARED | STAGE0_HF_FORCE_MENU
		},
		{
			"one-shot Menu clear fails -> UEFI default (not forced menu)",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_MENU, 0u },
			0, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 1,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEAR_ERR
		},
		{
			"vol-down held, no request -> UEFI forced menu",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, STAGE0_KEY_VOL_DOWN },
			0, STAGE0_DEST_UEFI, STAGE0_ID_MENU, 0,
			STAGE0_HF_HAVE_ANDROID | STAGE0_HF_FORCE_MENU
		},
		{
			"power button alone held -> normal UEFI default",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, STAGE0_KEY_POWER },
			0, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 0,
			STAGE0_HF_HAVE_ANDROID
		},
		{
			"no request, no keys, UEFI installed -> UEFI default",
			{ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u },
			0, STAGE0_DEST_UEFI, STAGE0_ID_NONE, 0,
			STAGE0_HF_HAVE_ANDROID
		},
		{
			"no UEFI installed, Android present -> Android",
			{ 1, 1, 0, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, STAGE0_KEY_VOL_UP },
			0, STAGE0_DEST_ANDROID, STAGE0_ID_NONE, 0,
			STAGE0_HF_HAVE_ANDROID
		},
	};

	for (unsigned i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		struct stage0_out out;
		stage0_u32 flags;

		stage0_decide(&cases[i].in, &out);
		CHECK(out.clear_request == cases[i].want_clear,
		      "%s: clear_request %d != %d", cases[i].name, out.clear_request, cases[i].want_clear);
		flags = stage0_finalize_decision(&cases[i].in, &out, cases[i].clear_ok);
		CHECK(out.dest == cases[i].want_dest,
		      "%s: dest %d != %d", cases[i].name, (int)out.dest, (int)cases[i].want_dest);
		CHECK(out.target == cases[i].want_target,
		      "%s: target %u != %u", cases[i].name, out.target, cases[i].want_target);
		CHECK(flags == cases[i].want_flags,
		      "%s: flags %#x != %#x", cases[i].name, flags, cases[i].want_flags);
	}

	/* End-to-end mailbox flow: valid request cleared -> handoff records request_target & preserves attempts. */
	{
		stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
		struct stage0_record prev_ho, consumed;
		struct stage0_in in = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u };
		struct stage0_out out;
		stage0_u32 flags;
		unsigned pending;

		memset(mailbox, 0, sizeof(mailbox));
		memset(&prev_ho, 0, sizeof(prev_ho));
		prev_ho.attempts[2] = 1u;
		stage0_handoff_write(mailbox, &prev_ho);
		CHECK(stage0_request_write(mailbox, STAGE0_ID_MACOS) == 0, "flow write macOS");

		CHECK(stage0_request_read(mailbox, &in.request_target) == 1, "flow read macOS");
		stage0_decide(&in, &out);
		CHECK(out.clear_request == 1 && stage0_request_clear(mailbox) == 1, "flow clear macOS");
		flags = stage0_finalize_decision(&in, &out, 1);
		stage0_emit_handoff(mailbox, &in, &out, flags);

		CHECK(stage0_request_read(mailbox, &pending) == 0, "flow +0x00 cleared");
		CHECK(stage0_handoff_consume(mailbox, &consumed) == 1, "flow +0x40 consumed");
		CHECK(consumed.request_target == STAGE0_ID_MACOS &&
		      consumed.target == STAGE0_ID_MACOS &&
		      consumed.attempts[2] == 1u &&
		      (consumed.flags & STAGE0_HF_REQ_CLEARED) != 0u,
		      "flow handoff carries request_target, target and preserved attempts");
	}

	/* End-to-end mailbox flow: clear failure on Android request falls back to UEFI and logs request_target. */
	{
		stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
		struct stage0_record consumed;
		struct stage0_in in = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u };
		struct stage0_out out;
		stage0_u32 flags;

		memset(mailbox, 0, sizeof(mailbox));
		CHECK(stage0_request_write(mailbox, STAGE0_ID_ANDROID) == 0, "flow write Android");
		CHECK(stage0_request_read(mailbox, &in.request_target) == 1, "flow read Android");
		stage0_decide(&in, &out);
		CHECK(out.clear_request == 1 && out.dest == STAGE0_DEST_ANDROID, "initially Android");

		flags = stage0_finalize_decision(&in, &out, /*clear_ok=*/0);
		CHECK(out.dest == STAGE0_DEST_UEFI && out.target == STAGE0_ID_NONE,
		      "clear failure redirects Android request to default UEFI");
		stage0_emit_handoff(mailbox, &in, &out, flags);
		CHECK(stage0_handoff_consume(mailbox, &consumed) == 1, "clear-fail handoff consumed");
		CHECK(consumed.request_target == STAGE0_ID_ANDROID &&
		      consumed.target == STAGE0_ID_NONE &&
		      (consumed.flags & STAGE0_HF_REQ_CLEAR_ERR) != 0u,
		      "clear-fail handoff records request_target=ANDROID, target=NONE, REQ_CLEAR_ERR");
	}
}

static void test_exhaustive_decisions(void)
{
	for (unsigned can_run = 0u; can_run < 2u; ++can_run) {
		for (unsigned ha = 0u; ha < 2u; ++ha) {
			for (unsigned hu = 0u; hu < 2u; ++hu) {
				if (!ha && !hu)
					continue;
				for (unsigned mode = 0u; mode <= STAGE0_MODE_INVALID; ++mode) {
					for (unsigned keys = 0u; keys < 8u; ++keys) {
						for (unsigned req = 0u; req < 8u; ++req) {
							struct stage0_in in = {
								(int)can_run, (int)ha, (int)hu,
								mode, req, keys
							};
							struct stage0_out o_ok, o_fail;

							stage0_decide(&in, &o_ok);
							o_fail = o_ok;

							if (o_ok.clear_request) {
								CHECK(can_run &&
								      !(mode != STAGE0_MODE_NORMAL && ha) &&
								      stage0_id_is_request_target(req),
								      "clear on invalid state req=%u", req);
							} else if (can_run && !(mode != STAGE0_MODE_NORMAL && ha)) {
								CHECK(!stage0_id_is_request_target(req),
								      "valid request %u not cleared", req);
							}
							(void)stage0_finalize_decision(&in, &o_ok, 1);
							(void)stage0_finalize_decision(&in, &o_fail, 0);

							if (!ha && hu) {
								CHECK(o_ok.dest == STAGE0_DEST_UEFI &&
								      o_fail.dest == STAGE0_DEST_UEFI,
								      "standalone must always enter UEFI");
							}
							if (ha && !hu) {
								CHECK(o_ok.dest == STAGE0_DEST_ANDROID &&
								      o_fail.dest == STAGE0_DEST_ANDROID,
								      "Android-only must always enter Android");
							}
							if (o_fail.clear_request && hu) {
								CHECK(o_fail.dest == STAGE0_DEST_UEFI &&
								      o_fail.target == STAGE0_ID_NONE,
								      "failed clear must fall back to UEFI default");
							}
						}
					}
				}
			}
		}
	}
}

static void put_be32(stage0_u8 *p, unsigned val)
{
	p[0] = (stage0_u8)(val >> 24);
	p[1] = (stage0_u8)(val >> 16);
	p[2] = (stage0_u8)(val >> 8);
	p[3] = (stage0_u8)val;
}

static unsigned build_fdt(stage0_u8 *fdt, const char *node_name, const char *bootargs)
{
	const unsigned struct_off = 56u;
	unsigned nlen = (unsigned)strlen(node_name);
	unsigned prop_off = struct_off + 12u + ((nlen + 4u) & ~3u);
	unsigned alen = bootargs ? ((unsigned)strlen(bootargs) + 1u) : 0u;
	unsigned end_off = bootargs ? (prop_off + 12u + ((alen + 3u) & ~3u)) : prop_off;
	unsigned strings_off = end_off + 12u;
	unsigned total = strings_off + 9u;

	memset(fdt, 0, total);
	put_be32(fdt + 0u, 0xD00DFEEDu);
	put_be32(fdt + 4u, total);
	put_be32(fdt + 8u, struct_off);
	put_be32(fdt + 12u, strings_off);
	put_be32(fdt + 16u, 40u);
	put_be32(fdt + 20u, 17u);
	put_be32(fdt + 24u, 16u);
	put_be32(fdt + 32u, 9u);
	put_be32(fdt + 36u, strings_off - struct_off);

	put_be32(fdt + struct_off, 1u); /* root BEGIN_NODE */
	put_be32(fdt + struct_off + 8u, 1u); /* child BEGIN_NODE */
	memcpy(fdt + struct_off + 12u, node_name, nlen);
	if (bootargs) {
		put_be32(fdt + prop_off, 3u); /* FDT_PROP */
		put_be32(fdt + prop_off + 4u, alen);
		put_be32(fdt + prop_off + 8u, 0u);
		memcpy(fdt + prop_off + 12u, bootargs, alen);
	}
	put_be32(fdt + end_off, 2u);
	put_be32(fdt + end_off + 4u, 2u);
	put_be32(fdt + end_off + 8u, 9u);
	memcpy(fdt + strings_off, "bootargs", 9u);
	return total;
}

static void test_fdt_bootmode(void)
{
	char charger[STAGE0_BOOTARG_CAP] = "oplusboot.mode=charger androidboot.mode=charger";
	char recovery[STAGE0_BOOTARG_CAP] = "oplusboot.mode=recovery androidboot.mode=recovery";
	stage0_u8 fdt[512];
	unsigned sz;

	sz = build_fdt(fdt, "chosen", "quiet oplusboot.mode=normal loglevel=4");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_NORMAL,
	      "normal bootargs");

	sz = build_fdt(fdt, "chosen", "foo\toplusboot.mode=charger\tbar");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_CHARGER,
	      "oplus charger token");

	sz = build_fdt(fdt, "chosen", "androidboot.mode=charger");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_CHARGER,
	      "androidboot charger token");

	sz = build_fdt(fdt, "chosen", "oplusboot.mode=recovery");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_RECOVERY,
	      "oplus recovery token");

	sz = build_fdt(fdt, "chosen", "x=oplusboot.mode=charger oplusboot.mode=charger2");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_NORMAL,
	      "partial token must not match");

	sz = build_fdt(fdt, "chosen", NULL);
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_NORMAL,
	      "/chosen without bootargs is normal");

	sz = build_fdt(fdt, "other", "oplusboot.mode=recovery");
	CHECK(stage0_fdt_bootmode(fdt, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_NORMAL,
	      "bootargs outside /chosen ignored");

	sz = build_fdt(fdt, "chosen", "oplusboot.mode=charger");
	for (unsigned i = 0u; i < sz; ++i) {
		CHECK(stage0_fdt_bootmode(fdt, i, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_INVALID,
		      "truncated FDT at %u must be INVALID", i);
	}
	CHECK(stage0_fdt_bootmode(NULL, sz, charger, sizeof(charger), recovery, sizeof(recovery)) == STAGE0_MODE_INVALID,
	      "NULL FDT is INVALID");
}

static void test_guard_record_and_attempt_lifecycle(void)
{
	stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
	struct stage0_record g, ho;
	struct stage0_in in_uefi = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0u };
	struct stage0_out out_uefi;
	unsigned pending_req = 0u;

	memset(mailbox, 0, sizeof(mailbox));
	CHECK(stage0_guard_read(mailbox, &g) == 0, "empty +0x80 returns 0");
	CHECK(g.target == 0u && g.attempts[0] == 0u && g.attempts[1] == 0u &&
	      g.attempts[2] == 0u && g.attempts[3] == 0u, "empty guard zeroed");

	/* Launcher increments preserve OS attempts; OS attempt increments reset launcher_attempts. */
	CHECK(stage0_guard_note_launcher(mailbox) == 1u, "launcher attempt 1");
	CHECK(stage0_guard_note_launcher(mailbox) == 2u, "launcher attempt 2");
	CHECK(stage0_guard_read(mailbox, &g) == 1 && g.target == 2u, "launcher count read back");

	CHECK(stage0_guard_note_attempt(mailbox, STAGE0_ID_LINUX) == 1u, "linux attempt 1");
	CHECK(stage0_guard_read(mailbox, &g) == 1 && g.target == 0u && g.attempts[STAGE0_ID_LINUX] == 1u,
	      "OS attempt resets launcher_attempts and increments Linux");
	CHECK(stage0_guard_note_launcher(mailbox) == 1u, "launcher attempt with OS count");
	CHECK(stage0_guard_clear_launcher(mailbox) == 0, "clear launcher only");
	CHECK(stage0_guard_read(mailbox, &g) == 1 && g.target == 0u && g.attempts[STAGE0_ID_LINUX] == 1u,
	      "clear_launcher preserves OS attempts");

	/* Single-slot (mirrors zeroed): every single-bit flip across +0x80 (512 bits) must be rejected. */
	for (unsigned byte = 0u; byte < STAGE0_RECORD_BYTES; ++byte) {
		for (unsigned bit = 0u; bit < 8u; ++bit) {
			stage0_u8 bad_mb[STAGE0_MAILBOX_BYTES];
			struct stage0_record tmp;

			memcpy(bad_mb, mailbox, sizeof(bad_mb));
			memset(bad_mb + STAGE0_GUARD_MIRROR_OFFSET, 0, STAGE0_MIRROR_BYTES);
			bad_mb[STAGE0_GUARD_OFFSET + byte] ^= (stage0_u8)(1u << bit);
			CHECK(stage0_guard_read(bad_mb, &tmp) == 0,
			      "corrupt guard byte %u bit %u accepted", byte, bit);
			CHECK(tmp.target == 0u && tmp.attempts[STAGE0_ID_LINUX] == 0u,
			      "corrupt guard zeroed");
		}
	}

	/* Mirrored guard survives trashed +0x80 and heavy per-mirror bit flips. */
	{
		stage0_u8 decayed_mb[STAGE0_MAILBOX_BYTES];
		struct stage0_record tmp;

		memcpy(decayed_mb, mailbox, sizeof(decayed_mb));
		memset(decayed_mb + STAGE0_GUARD_OFFSET, 0xFF, STAGE0_RECORD_BYTES);
		for (unsigned k = 0u; k < STAGE0_MIRROR_COUNT; ++k) {
			stage0_u8 *m = decayed_mb + STAGE0_GUARD_MIRROR_OFFSET + k * STAGE0_RECORD_BYTES;

			for (unsigned e = 0u; e < 10u; ++e) {
				unsigned pos = (k * 13u + e * 7u) % STAGE0_RECORD_BYTES;
				m[pos] ^= (stage0_u8)(1u << ((k + e) & 7u));
			}
		}
		CHECK(stage0_guard_read(decayed_mb, &tmp) == 1 &&
		      tmp.target == 0u && tmp.attempts[STAGE0_ID_LINUX] == 1u,
		      "23-mirror majority recovers guard with trashed +0x80 and 10 flips/mirror");
		/* Partial guard mirror bank (< majority, primary trashed) must not decode. */
		memset(decayed_mb + STAGE0_GUARD_MIRROR_OFFSET + (STAGE0_MIRROR_COUNT / 2u) * STAGE0_RECORD_BYTES,
		       0, (STAGE0_MIRROR_COUNT - STAGE0_MIRROR_COUNT / 2u) * STAGE0_RECORD_BYTES);
		CHECK(stage0_guard_read(decayed_mb, &tmp) == 0 && tmp.attempts[STAGE0_ID_LINUX] == 0u,
		      "partial guard mirror bank (< majority) rejected");
	}

	/* Cross-reboot persistence: UEFI consumes +0x40 (zeroing +0x40 magic),
	 * OS hangs and resets, next Stage 0 run still emits incremented attempts to UEFI. */
	stage0_decide(&in_uefi, &out_uefi);
	stage0_u32 hf_flags = stage0_finalize_decision(&in_uefi, &out_uefi, 1);
	stage0_emit_handoff(mailbox, &in_uefi, &out_uefi, hf_flags);
	CHECK(stage0_handoff_consume(mailbox, &ho) == 1 && ho.attempts[STAGE0_ID_LINUX] == 1u,
	      "boot 1 UEFI sees Linux attempts=1 and consumes +0x40");
	CHECK(stage0_handoff_consume(mailbox, &ho) == 0, "+0x40 consumed");

	/* UEFI notes second Linux attempt, OS hangs again -> next Stage 0 run sees attempts=2 even if +0x80 decays! */
	CHECK(stage0_guard_note_attempt(mailbox, STAGE0_ID_LINUX) == 2u, "linux attempt 2");
	memset(mailbox + STAGE0_GUARD_OFFSET, 0xFF, STAGE0_RECORD_BYTES);
	stage0_emit_handoff(mailbox, &in_uefi, &out_uefi, hf_flags);
	CHECK(stage0_handoff_consume(mailbox, &ho) == 1 && ho.attempts[STAGE0_ID_LINUX] == 2u,
	      "boot 2 UEFI sees Linux attempts=2 via 23-mirror guard vote when +0x80 decays");

	/* OS reaches login/desktop -> stage0_guard_clear zeroes +0x80 and +0x700..+0xCBF without touching request or its mirrors. */
	CHECK(stage0_request_write(mailbox, STAGE0_ID_MACOS) == 0, "write +0x00 request");
	CHECK(stage0_guard_clear(mailbox) == 0, "clear guard");
	CHECK(stage0_guard_read(mailbox, &g) == 0, "+0x80 and guard mirrors cleared");
	for (unsigned i = 0u; i < STAGE0_MIRROR_BYTES; ++i) {
		if (mailbox[STAGE0_GUARD_MIRROR_OFFSET + i] != 0u) {
			CHECK(0, "guard mirror byte %u not zeroed by stage0_guard_clear", i);
			break;
		}
	}
	CHECK(stage0_request_read(mailbox, &pending_req) == 1 && pending_req == STAGE0_ID_MACOS,
	      "+0x00 request untouched by stage0_guard_clear");
	/* Trash +0x00 to confirm request mirrors at +0x100..+0x6BF also survived stage0_guard_clear. */
	memset(mailbox + STAGE0_REQUEST_OFFSET, 0xFF, STAGE0_RECORD_BYTES);
	CHECK(stage0_request_read_after_reset(mailbox) == STAGE0_ID_MACOS,
	      "+0x100..+0x6BF request mirrors untouched by stage0_guard_clear");
	CHECK(stage0_request_clear(mailbox) == 1, "clear +0x00 and request mirrors");
	CHECK(stage0_guard_note_attempt(mailbox, STAGE0_ID_ANDROID) == 0u &&
	      stage0_guard_read(mailbox, &g) == 0, "Android is never counted in +0x80");
}

int main(void)
{
	test_layout_invariants();
	test_request_record();
	test_request_recovery_after_reset();
	test_handoff_record();
	test_named_decisions_and_mailbox_flows();
	test_exhaustive_decisions();
	test_fdt_bootmode();
	test_guard_record_and_attempt_lifecycle();
	printf("%s: %d checks, %d failures\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
	return g_fails != 0;
}
