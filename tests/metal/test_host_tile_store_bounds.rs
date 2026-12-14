// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercises the exact production tile-store and host-room functions extracted from
// userland/metal/patches/host-in-place-tile-store-bounds.patch.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct BufferLayout {
    offset: u64,
    row_bytes: u64,
    row_pitch: u64,
    rows: u64,
    slices: u64,
    slice_pitch: u64,
}

impl BufferLayout {
    fn shared_bytes(&self) -> u64 {
        if self.rows > 1 {
            self.row_bytes.saturating_sub(self.row_pitch)
        } else {
            0
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum HostPageTexturePolicy {
    InPlace,
    Shadow,
    InPlaceWrites,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct ImageUsageFlags(u32);

impl ImageUsageFlags {
    const TRANSFER_SRC: Self = Self(1 << 0);
    const TRANSFER_DST: Self = Self(1 << 1);
    const SAMPLED: Self = Self(1 << 2);
    const STORAGE: Self = Self(1 << 3);
    const COLOR_ATTACHMENT: Self = Self(1 << 4);
    const DEPTH_STENCIL_ATTACHMENT: Self = Self(1 << 5);

    fn intersects(self, other: Self) -> bool {
        (self.0 & other.0) != 0
    }
}

impl std::ops::BitOr for ImageUsageFlags {
    type Output = Self;
    fn bitor(self, rhs: Self) -> Self {
        Self(self.0 | rhs.0)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Refusal {
    Placement,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Between {
    Nothing,
    Unobserved,
}

include!(env!("HOST_TILE_STORE_BOUNDS"));

fn layout(
    offset: u64,
    row_bytes: u64,
    row_pitch: u64,
    rows: u64,
    slices: u64,
    slice_pitch: u64,
) -> BufferLayout {
    BufferLayout {
        offset,
        row_bytes,
        row_pitch,
        rows,
        slices,
        slice_pitch,
    }
}

#[test]
fn tile_store_fits_enforces_granularity_blocks_and_safe_arithmetic() {
    let adreno = (16, 4);

    // Exact 16x16 BGRA8 fits in 1024 bytes.
    assert!(tile_store_fits(&layout(0, 64, 64, 16, 1, 0), 16, 1024, adreno));
    // WindowServer IOSurface 100x50 BGRA8 (row_pitch=448, page-aligned alloc=24576 >= 52*448=23296).
    assert!(tile_store_fits(
        &layout(0, 400, 448, 50, 1, 0),
        100,
        24576,
        adreno
    ));
    // Fullscreen 2400x3392 BGRA8 IOSurface.
    assert!(tile_store_fits(
        &layout(0, 9600, 9600, 3392, 1, 0),
        2400,
        3392 * 9600,
        adreno
    ));

    // Dynamic granularity: 32x18 fits for (1, 1) granularity, fails for (16, 4) in 2304 bytes,
    // and 16x16 fails for (32, 8) granularity in 1024 bytes.
    assert!(tile_store_fits(
        &layout(0, 128, 128, 18, 1, 0),
        32,
        18 * 128,
        (1, 1)
    ));
    assert!(!tile_store_fits(
        &layout(0, 128, 128, 18, 1, 0),
        32,
        18 * 128,
        adreno
    ));
    assert!(!tile_store_fits(
        &layout(0, 64, 64, 16, 1, 0),
        16,
        1024,
        (32, 8)
    ));
    assert!(!tile_store_fits(&layout(0, 64, 64, 17, 1, 0), 16, 17 * 64, adreno));
    assert!(!tile_store_fits(
        &layout(0, 4096, 4096, 63, 1, 0),
        1024,
        63 * 4096,
        adreno
    ));
    // Same 32x18 fits once buffer_length covers the aligned 20 rows (20*128 = 2560).
    assert!(tile_store_fits(
        &layout(0, 128, 128, 18, 1, 0),
        32,
        20 * 128,
        adreno
    ));

    // Tight last row where align16(24)*4 = 128 overruns 23*128 + 96 = 3040 bytes.
    assert!(!tile_store_fits(&layout(0, 96, 128, 24, 1, 0), 24, 3040, adreno));
    assert!(tile_store_fits(&layout(0, 96, 128, 24, 1, 0), 24, 3072, adreno));

    // Row pitch narrower than align(width, tile.0) * bpp even with ample trailing buffer room.
    assert!(!tile_store_fits(&layout(0, 64, 64, 4, 1, 0), 8, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 192, 192, 4, 1, 0), 24, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 64, 64, 4, 1, 0), 4, 4096, adreno));

    // Non-zero offset inside a buffer: exact fit vs 1 byte short.
    assert!(tile_store_fits(&layout(3072, 128, 128, 7, 1, 0), 32, 4096, adreno));
    assert!(!tile_store_fits(&layout(3072, 128, 128, 7, 1, 0), 32, 4095, adreno));

    // Multi-slice, zero tile/dims, non-divisible row_bytes, and u64 overflow all return false.
    assert!(!tile_store_fits(&layout(0, 64, 64, 16, 2, 1024), 16, 2048, adreno));
    assert!(!tile_store_fits(&layout(0, 64, 64, 0, 1, 0), 16, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 64, 64, 16, 1, 0), 0, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 0, 64, 16, 1, 0), 16, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 65, 64, 16, 1, 0), 16, 4096, adreno));
    assert!(!tile_store_fits(&layout(0, 64, 64, 16, 1, 0), 16, 4096, (0, 4)));
    assert!(!tile_store_fits(&layout(0, 64, 64, 16, 1, 0), 16, 4096, (16, 0)));
    assert!(!tile_store_fits(
        &layout(u64::MAX - 16, 64, 64, 16, 1, 0),
        16,
        u64::MAX,
        adreno
    ));
}

#[test]
fn host_tile_store_refusal_guards_writable_in_place_writes_only() {
    let adreno = (16, 4);
    let policy = HostPageTexturePolicy::InPlaceWrites;
    let color = ImageUsageFlags::COLOR_ATTACHMENT | ImageUsageFlags::SAMPLED;
    let depth = ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
    let storage = ImageUsageFlags::STORAGE | ImageUsageFlags::SAMPLED;
    let sampled =
        ImageUsageFlags::SAMPLED | ImageUsageFlags::TRANSFER_SRC | ImageUsageFlags::TRANSFER_DST;

    // Unpadded 32x18 BGRA8 in 2304-byte xzone_malloc no-copy buffer.
    let icon = layout(0, 128, 128, 18, 1, 0);
    assert!(matches!(
        host_tile_store_refusal(policy, false, color, 32, &icon, 2304, adreno),
        Some((Refusal::Placement, _))
    ));
    assert!(matches!(
        host_tile_store_refusal(policy, false, depth, 32, &icon, 2304, adreno),
        Some((Refusal::Placement, _))
    ));
    assert!(matches!(
        host_tile_store_refusal(policy, false, storage, 32, &icon, 2304, adreno),
        Some((Refusal::Placement, _))
    ));

    // Read-only textures, non-InPlaceWrites policies, and the device's own check thread are unchanged.
    assert!(host_tile_store_refusal(policy, false, sampled, 32, &icon, 2304, adreno).is_none());
    assert!(host_tile_store_refusal(
        HostPageTexturePolicy::InPlace,
        false,
        color,
        32,
        &icon,
        2304,
        adreno
    )
    .is_none());
    assert!(host_tile_store_refusal(
        HostPageTexturePolicy::Shadow,
        false,
        color,
        32,
        &icon,
        2304,
        adreno
    )
    .is_none());
    assert!(host_tile_store_refusal(policy, true, color, 32, &icon, 2304, adreno).is_none());

    // Padded IOSurface stays in-place.
    let surface = layout(0, 400, 448, 50, 1, 0);
    assert!(host_tile_store_refusal(policy, false, color, 100, &surface, 24576, adreno).is_none());
}

#[test]
fn host_in_place_room_prevents_binding_into_imported_page_or_heap_tail() {
    let adreno = (16, 4);
    let policy = HostPageTexturePolicy::InPlaceWrites;
    let color = ImageUsageFlags::COLOR_ATTACHMENT | ImageUsageFlags::SAMPLED;
    let storage = ImageUsageFlags::STORAGE;
    let sampled = ImageUsageFlags::SAMPLED;

    // 16x16 BGRA8 with row_pitch=128 and tight last row: buffer_length = 15*128 + 64 = 1984.
    // tile_store_fits returns true (last block ends at 1984), but Turnip's fd6_layout reports
    // requirements.size = 16*128 = 2048. Capping room to buffer_length refuses binding past the
    // buffer into a 4096-byte imported host page tail or adjacent MTLHeap allocation.
    let tight = layout(0, 64, 128, 16, 1, 0);
    assert!(host_tile_store_refusal(policy, false, color, 16, &tight, 1984, adreno).is_none());
    let capped = host_in_place_room(policy, false, color, &tight, 1984, 4096);
    assert_eq!(capped, 1984);
    assert!(2048 > capped);
    assert_eq!(
        host_in_place_room(policy, false, storage, &tight, 1984, 4096),
        1984
    );
    // Also works for dma-buf upper-bound check passing u64::MAX as memory_room_from_texels.
    assert_eq!(
        host_in_place_room(policy, false, color, &tight, 1984, u64::MAX),
        1984
    );

    // Non-zero offset inside buffer subtracts layout.offset cleanly and never underflows.
    let shifted = layout(1024, 64, 128, 16, 1, 0);
    assert_eq!(
        host_in_place_room(policy, false, color, &shifted, 3008, 3072),
        1984
    );
    assert_eq!(
        host_in_place_room(policy, false, color, &shifted, 512, 3072),
        0
    );

    // Read-only, default InPlace policy, and checking thread preserve memory_room_from_texels.
    assert_eq!(
        host_in_place_room(policy, false, sampled, &tight, 1984, 4096),
        4096
    );
    assert_eq!(
        host_in_place_room(
            HostPageTexturePolicy::InPlace,
            false,
            color,
            &tight,
            1984,
            4096
        ),
        4096
    );
    assert_eq!(
        host_in_place_room(policy, true, color, &tight, 1984, 4096),
        4096
    );
}

#[test]
fn device_holds_for_policy_promotes_only_fitting_padded_rows_and_preserves_packed() {
    let adreno = (16, 4);
    let policy = HostPageTexturePolicy::InPlaceWrites;

    // Packed rows (Ok(Between::Nothing)) stay Ok so alias_unbound enforces tile_store_refusal per
    // candidate plan (including widened STORAGE plans) and reports Refusal::Placement rather than
    // BytesBetweenRows.
    let packed_unfit = layout(0, 128, 128, 18, 1, 0);
    assert_eq!(
        device_holds_for_policy(
            policy,
            false,
            Ok(Between::Nothing),
            true,
            &packed_unfit,
            32,
            2304,
            adreno
        ),
        Ok(Between::Nothing)
    );
    assert!(matches!(
        host_tile_store_refusal(
            policy,
            false,
            ImageUsageFlags::STORAGE,
            32,
            &packed_unfit,
            2304,
            adreno
        ),
        Some((Refusal::Placement, _))
    ));

    // Padded 100x50 BGRA8 with enough buffer bytes promotes Err -> Ok(Between::Unobserved).
    let surface = layout(0, 400, 448, 50, 1, 0);
    assert_eq!(
        device_holds_for_policy(
            policy,
            false,
            Err("rows apart".to_owned()),
            true,
            &surface,
            100,
            24576,
            adreno
        ),
        Ok(Between::Unobserved)
    );
    // Default InPlace policy does not promote Err.
    assert!(device_holds_for_policy(
        HostPageTexturePolicy::InPlace,
        false,
        Err("rows apart".to_owned()),
        true,
        &surface,
        100,
        24576,
        adreno
    )
    .is_err());

    // Padded 32x18 BGRA8 whose tile store overruns 2304 bytes stays Err.
    assert!(device_holds_for_policy(
        policy,
        false,
        Err("rows apart".to_owned()),
        true,
        &packed_unfit,
        32,
        2304,
        adreno
    )
    .is_err());

    // Overlapping rows always stay Err even when read-only.
    let overlap = layout(0, 128, 64, 4, 1, 0);
    assert!(device_holds_for_policy(
        policy,
        false,
        Err("overlap".to_owned()),
        false,
        &overlap,
        32,
        4096,
        adreno
    )
    .is_err());
}

#[test]
fn dma_buf_size_from_texels_subtracts_explicit_plane_offset_only_when_unbound_at_zero() {
    // Explicit plane at page_offset = 512 (bound_at = None): Turnip includes 512 in requirements.size.
    assert_eq!(dma_buf_size_from_texels(2048 + 512, None, 512), 2048);
    // Offset-bound image (bound_at = Some(512), plane at 0): requirements.size already starts at texels.
    assert_eq!(dma_buf_size_from_texels(2048, Some(512), 512), 2048);
    // Page-aligned texture (page_offset = 0).
    assert_eq!(dma_buf_size_from_texels(2048, None, 0), 2048);
    // Defensive guard if a driver ever reported size < page_offset: fail safe rather than returning 0.
    assert_eq!(dma_buf_size_from_texels(256, None, 512), 256);
}
