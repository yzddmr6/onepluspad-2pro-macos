// SPDX-License-Identifier: BSD-2-Clause-Patent
//! Host unit tests executing the real NmbArgumentLayout FFI marshalling/guard/read functions
//! from NativeMetalObjects.rs against a mock metal2vulkan layer (real metal2vulkan layout
//! computation is covered by crates/metal2vulkan/src/reflection/tests/encoder.rs).
use std::cell::RefCell;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u64)]
pub enum DataType {
    None = 0,
    Struct = 1,
    Array = 2,
    Float = 3,
    Float4 = 6,
    Texture = 58,
    Sampler = 59,
    Pointer = 60,
    RenderPipeline = 78,
    ComputePipeline = 79,
    IndirectCommandBuffer = 80,
    VisibleFunctionTable = 115,
    IntersectionFunctionTable = 116,
    PrimitiveAccelerationStructure = 117,
    InstanceAccelerationStructure = 118,
    DepthStencilState = 139,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BindingAccess {
    ReadOnly,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ArgumentType {
    Buffer,
    Texture,
    Sampler,
    Constant,
    IndirectCommandBuffer,
    ComputePipelineState,
    RenderPipelineState,
    VisibleFunctionTable,
    IntersectionFunctionTable,
    AccelerationStructure,
    DepthStencilState,
    Struct,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StructType {
    pub members: Vec<StructMember>,
}
impl StructType {
    pub fn new(members: Vec<StructMember>) -> Self {
        Self { members }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum TypeDetail {
    Plain,
    Struct(StructType),
    Array(Box<ArrayType>),
    Pointer(Box<PointerType>),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StructMember {
    pub name: String,
    pub offset: u64,
    pub data_type: DataType,
    pub argument_index: u32,
    pub detail: TypeDetail,
}
impl StructMember {
    pub fn new(name: String, offset: u64, data_type: DataType, argument_index: u32, detail: TypeDetail) -> Self {
        Self { name, offset, data_type, argument_index, detail }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ArrayType {
    pub element_type: DataType,
    pub array_length: u32,
    pub stride: u64,
    pub argument_index_stride: u32,
    pub element: TypeDetail,
}
impl ArrayType {
    pub fn new(element_type: DataType, array_length: u32, stride: u64, argument_index_stride: u32, element: TypeDetail) -> Self {
        Self { element_type, array_length, stride, argument_index_stride, element }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PointerType {
    pub element_type: DataType,
    pub access: BindingAccess,
    pub alignment: u64,
    pub data_size: u64,
    pub element_is_argument_buffer: bool,
    pub element: TypeDetail,
}
impl PointerType {
    pub fn new(
        element_type: DataType,
        access: BindingAccess,
        alignment: u64,
        data_size: u64,
        element_is_argument_buffer: bool,
        element: TypeDetail,
    ) -> Self {
        Self { element_type, access, alignment, data_size, element_is_argument_buffer, element }
    }
}

#[derive(Clone, Debug)]
pub struct ArgumentPlace {
    pub ty: ArgumentType,
    pub offset: u64,
    pub nested: Option<Arc<ArgumentBufferLayout>>,
}

#[derive(Clone, Debug)]
pub struct ArgumentBufferLayout {
    pub encoded_length: u64,
    pub alignment: u64,
    pub struct_type: StructType,
    pub places: Vec<(u32, ArgumentPlace)>,
}

impl ArgumentBufferLayout {
    pub const MAX_NESTING: u64 = 64;

    pub fn from_struct_type(st: &StructType) -> Result<Self, String> {
        let mut places = Vec::new();
        let mut max_end = 0u64;
        let mut max_align = 1u64;
        for m in &st.members {
            let (ty, size, align, nested) = match m.data_type {
                DataType::Pointer => {
                    let nested = match &m.detail {
                        TypeDetail::Pointer(p) if p.element_is_argument_buffer => match &p.element {
                            TypeDetail::Struct(sub) => {
                                let mut sub_layout = Self::from_struct_type(sub)?;
                                if p.alignment > 0 {
                                    sub_layout.alignment = p.alignment;
                                }
                                Some(Arc::new(sub_layout))
                            }
                            _ => None,
                        },
                        _ => None,
                    };
                    (ArgumentType::Buffer, 8, 8, nested)
                }
                DataType::Texture => (ArgumentType::Texture, 8, 8, None),
                DataType::Sampler => (ArgumentType::Sampler, 8, 8, None),
                DataType::RenderPipeline => (ArgumentType::RenderPipelineState, 8, 8, None),
                DataType::ComputePipeline => (ArgumentType::ComputePipelineState, 8, 8, None),
                DataType::IndirectCommandBuffer => (ArgumentType::IndirectCommandBuffer, 8, 8, None),
                DataType::DepthStencilState => (ArgumentType::DepthStencilState, 8, 8, None),
                DataType::VisibleFunctionTable => (ArgumentType::VisibleFunctionTable, 8, 8, None),
                DataType::IntersectionFunctionTable => (ArgumentType::IntersectionFunctionTable, 8, 8, None),
                DataType::PrimitiveAccelerationStructure | DataType::InstanceAccelerationStructure => {
                    (ArgumentType::AccelerationStructure, 8, 8, None)
                }
                DataType::Float => (ArgumentType::Constant, 4, 4, None),
                DataType::Float4 => (ArgumentType::Constant, 16, 16, None),
                DataType::Array => match &m.detail {
                    TypeDetail::Array(a) => {
                        let elem_ty = match a.element_type {
                            DataType::Texture => ArgumentType::Texture,
                            DataType::Float => ArgumentType::Constant,
                            _ => return Err("unsupported test array element".into()),
                        };
                        let elem_size = if elem_ty == ArgumentType::Constant { 4 } else { 8 };
                        let step = a.argument_index_stride.max(1);
                        for k in 0..a.array_length {
                            let off = m.offset + u64::from(k) * a.stride;
                            places.push((m.argument_index + k * step, ArgumentPlace { ty: elem_ty, offset: off, nested: None }));
                            max_end = max_end.max(off + elem_size);
                        }
                        max_align = max_align.max(elem_size);
                        continue;
                    }
                    _ => return Err("missing array detail".into()),
                },
                DataType::Struct => match &m.detail {
                    TypeDetail::Struct(sub) => {
                        let sub_layout = Self::from_struct_type(sub)?;
                        for (id, p) in sub_layout.places {
                            places.push((m.argument_index + id, ArgumentPlace { ty: p.ty, offset: m.offset + p.offset, nested: p.nested }));
                        }
                        max_end = max_end.max(m.offset + sub_layout.encoded_length);
                        max_align = max_align.max(sub_layout.alignment);
                        continue;
                    }
                    _ => return Err("missing struct detail".into()),
                },
                DataType::None => return Err("invalid DataType::None".into()),
            };
            places.push((m.argument_index, ArgumentPlace { ty, offset: m.offset, nested }));
            max_end = max_end.max(m.offset + size);
            max_align = max_align.max(align);
        }
        let encoded_length = (max_end + max_align - 1) & !(max_align - 1);
        Ok(Self { encoded_length, alignment: max_align, struct_type: st.clone(), places })
    }

    pub fn argument(&self, index: u32) -> Option<ArgumentPlace> {
        self.places.iter().rev().find(|(id, _)| *id == index).map(|(_, p)| p.clone())
    }
}

pub struct LiveBuffer {
    bytes: Option<Vec<u8>>,
    read_mapped_calls: AtomicUsize,
}
impl LiveBuffer {
    pub fn read_mapped<const N: usize>(&self, offset: u64) -> Option<[u8; N]> {
        self.read_mapped_calls.fetch_add(1, Ordering::Relaxed);
        let data = self.bytes.as_ref()?;
        let start = usize::try_from(offset).ok()?;
        let end = start.checked_add(N)?;
        let slice = data.get(start..end)?;
        slice.try_into().ok()
    }
}

pub struct MockBufferResource {
    buf: LiveBuffer,
    live_calls: AtomicUsize,
    pin_calls: AtomicUsize,
}
impl MockBufferResource {
    pub fn live(&self) -> Result<&LiveBuffer, String> {
        self.live_calls.fetch_add(1, Ordering::Relaxed);
        Ok(&self.buf)
    }
    #[allow(dead_code)]
    pub fn pin(&self) {
        self.pin_calls.fetch_add(1, Ordering::Relaxed);
    }
}
pub struct NmbBuffer(pub MockBufferResource);

#[derive(Clone)]
pub struct ArgumentEncoder {
    pub layout: Arc<ArgumentBufferLayout>,
}
pub struct NmbArgumentEncoder(pub ArgumentEncoder);

pub struct MockDevice {
    pub layout_encoder_calls: AtomicUsize,
}
impl MockDevice {
    pub fn new_argument_encoder_with_layout(&self, layout: Arc<ArgumentBufferLayout>) -> Result<ArgumentEncoder, String> {
        self.layout_encoder_calls.fetch_add(1, Ordering::Relaxed);
        Ok(ArgumentEncoder { layout })
    }
}
pub struct NmbDevice(pub MockDevice);

thread_local! {
    static LAST_ERR: RefCell<String> = const { RefCell::new(String::new()) };
}

fn guard<T>(fallback: T, f: impl FnOnce() -> Result<T, String>) -> T {
    match f() {
        Ok(v) => v,
        Err(msg) => {
            LAST_ERR.with(|e| *e.borrow_mut() = msg);
            fallback
        }
    }
}
fn e(what: &'static str) -> impl FnOnce(String) -> String {
    move |err| format!("{what}: {err}")
}
fn get<'a, T>(ptr: *const T) -> Result<&'a T, String> {
    unsafe { ptr.as_ref() }.ok_or_else(|| "null handle".to_string())
}
fn boxed<T>(v: T) -> *mut T {
    Box::into_raw(Box::new(v))
}
fn release<T>(ptr: *mut T) {
    if !ptr.is_null() {
        drop(unsafe { Box::from_raw(ptr) });
    }
}
fn raw<T>(_v: u64, what: &str) -> Result<DataType, String> {
    match _v {
        0 => Ok(DataType::None),
        1 => Ok(DataType::Struct),
        2 => Ok(DataType::Array),
        3 => Ok(DataType::Float),
        6 => Ok(DataType::Float4),
        58 => Ok(DataType::Texture),
        59 => Ok(DataType::Sampler),
        60 => Ok(DataType::Pointer),
        78 => Ok(DataType::RenderPipeline),
        79 => Ok(DataType::ComputePipeline),
        80 => Ok(DataType::IndirectCommandBuffer),
        115 => Ok(DataType::VisibleFunctionTable),
        116 => Ok(DataType::IntersectionFunctionTable),
        117 => Ok(DataType::PrimitiveAccelerationStructure),
        118 => Ok(DataType::InstanceAccelerationStructure),
        139 => Ok(DataType::DepthStencilState),
        _ => Err(format!("unknown {what}: {_v}")),
    }
}

include!(env!("LAYOUT_BRIDGE"));

fn member(offset: u64, dt: DataType, id: u32) -> NmbStructMember {
    NmbStructMember {
        offset,
        stride: 0,
        pointer_alignment: 0,
        nested_members: std::ptr::null(),
        nested_count: 0,
        data_type: dt as u32,
        argument_index: id,
        element_type: 0,
        array_length: 0,
        argument_index_stride: 0,
        flags: 0,
    }
}

#[test]
fn layout_read_word_uses_live_without_pinning_and_checks_types_and_bounds() {
    let members = [
        member(0, DataType::Pointer, 0),
        member(8, DataType::Texture, 1),
        member(16, DataType::Sampler, 2),
        member(32, DataType::Float4, 3),
        member(48, DataType::DepthStencilState, 4),
    ];
    let layout = unsafe { nmb_argument_layout_new(members.as_ptr(), members.len()) };
    assert!(!layout.is_null());
    assert_eq!(nmb_argument_layout_encoded_length(layout), 64);
    assert_eq!(nmb_argument_layout_alignment(layout), 16);
    assert_eq!(nmb_argument_layout_constant_offset(layout, 3), 32);
    assert_eq!(nmb_argument_layout_constant_offset(layout, 0), u64::MAX);
    assert_eq!(nmb_argument_layout_constant_offset(layout, 99), u64::MAX);

    let mut data = vec![0u8; 80];
    let base_off = 16usize;
    data[base_off..base_off + 8].copy_from_slice(&0x1122334455667788u64.to_le_bytes());
    data[base_off + 8..base_off + 16].copy_from_slice(&0xCAFEBABE00000001u64.to_le_bytes());
    data[base_off + 48..base_off + 56].copy_from_slice(&0xDEADBEEF00000042u64.to_le_bytes());
    let buf = NmbBuffer(MockBufferResource {
        buf: LiveBuffer { bytes: Some(data), read_mapped_calls: AtomicUsize::new(0) },
        live_calls: AtomicUsize::new(0),
        pin_calls: AtomicUsize::new(0),
    });

    assert_eq!(nmb_argument_layout_read_word(layout, 0, DataType::Pointer as u32, &buf, 16), 0x1122334455667788);
    assert_eq!(nmb_argument_layout_read_word(layout, 1, DataType::Texture as u32, &buf, 16), 0xCAFEBABE00000001);
    assert_eq!(nmb_argument_layout_read_word(layout, 4, DataType::DepthStencilState as u32, &buf, 16), 0xDEADBEEF00000042);
    // Wrong kind must return 0.
    assert_eq!(nmb_argument_layout_read_word(layout, 0, DataType::Texture as u32, &buf, 16), 0);
    // Non-handle DataType must return 0.
    assert_eq!(nmb_argument_layout_read_word(layout, 3, DataType::Float4 as u32, &buf, 16), 0);
    // Out-of-bounds and offset overflow must return 0.
    assert_eq!(nmb_argument_layout_read_word(layout, 4, DataType::DepthStencilState as u32, &buf, 32), 0);
    assert_eq!(nmb_argument_layout_read_word(layout, 0, DataType::Pointer as u32, &buf, u64::MAX - 4), 0);
    // Must use .live() + read_mapped, never .pin().
    assert!(buf.0.live_calls.load(Ordering::Relaxed) >= 3);
    assert!(buf.0.buf.read_mapped_calls.load(Ordering::Relaxed) >= 3);
    assert_eq!(buf.0.pin_calls.load(Ordering::Relaxed), 0);

    // Private or detached no-copy buffer returns None from read_mapped -> 0.
    let priv_buf = NmbBuffer(MockBufferResource {
        buf: LiveBuffer { bytes: None, read_mapped_calls: AtomicUsize::new(0) },
        live_calls: AtomicUsize::new(0),
        pin_calls: AtomicUsize::new(0),
    });
    assert_eq!(nmb_argument_layout_read_word(layout, 0, DataType::Pointer as u32, &priv_buf, 0), 0);
    assert_eq!(priv_buf.0.buf.read_mapped_calls.load(Ordering::Relaxed), 1);

    // Single encoder path calls Device::new_argument_encoder_with_layout.
    let dev = NmbDevice(MockDevice { layout_encoder_calls: AtomicUsize::new(0) });
    let enc = nmb_layout_argument_encoder(&dev, layout);
    assert!(!enc.is_null());
    assert_eq!(dev.0.layout_encoder_calls.load(Ordering::Relaxed), 1);
    assert_eq!(unsafe { (&*enc).0.layout.encoded_length }, 64);
    release(enc);
    nmb_argument_layout_release(layout);
}

#[test]
fn preserves_array_stride_zero_pointer_alignment_nested_and_rejects_invalid() {
    let inner = [member(0, DataType::Texture, 0), member(8, DataType::Float, 1)];
    let mut ptr = member(0, DataType::Pointer, 0);
    ptr.pointer_alignment = 32;
    ptr.nested_members = inner.as_ptr();
    ptr.nested_count = inner.len();
    ptr.flags = NMB_STRUCT_MEMBER_IS_ARG_BUFFER | NMB_STRUCT_MEMBER_HAS_NESTED_STRUCT;

    let mut zero_stride_arr = member(8, DataType::Array, 5);
    zero_stride_arr.element_type = DataType::Texture as u32;
    zero_stride_arr.array_length = 3;
    zero_stride_arr.stride = 0; // pipeline reflection stride 0 must be preserved!
    zero_stride_arr.argument_index_stride = 1;

    let outer = [ptr, zero_stride_arr];
    let layout = unsafe { nmb_argument_layout_new(outer.as_ptr(), outer.len()) };
    assert!(!layout.is_null());
    let st = unsafe { &(&*layout).0.struct_type };
    match &st.members[1].detail {
        TypeDetail::Array(a) => assert_eq!(a.stride, 0),
        other => panic!("expected array detail, got {other:?}"),
    }

    let nested = nmb_argument_layout_nested(layout, 0);
    assert!(!nested.is_null());
    assert_eq!(nmb_argument_layout_alignment(nested), 32);
    assert_eq!(nmb_argument_layout_constant_offset(nested, 1), 8);
    assert!(nmb_argument_layout_nested(layout, 5).is_null());
    nmb_argument_layout_release(nested);
    nmb_argument_layout_release(layout);

    // Reject array of arrays.
    let mut aoa = member(0, DataType::Array, 0);
    aoa.element_type = DataType::Texture as u32;
    aoa.array_length = 2;
    aoa.flags = NMB_STRUCT_MEMBER_ARRAY_OF_ARRAYS;
    assert!(unsafe { nmb_argument_layout_new(&aoa, 1) }.is_null());

    // Reject null pointer with nonzero count.
    assert!(unsafe { nmb_argument_layout_new(std::ptr::null(), 1) }.is_null());

    // Empty struct succeeds cleanly (len=0, align=1).
    let empty = unsafe { nmb_argument_layout_new(std::ptr::null(), 0) };
    assert!(!empty.is_null());
    assert_eq!(nmb_argument_layout_encoded_length(empty), 0);
    assert_eq!(nmb_argument_layout_alignment(empty), 1);
    nmb_argument_layout_release(empty);

    // Nesting limit matches metal2vulkan::budget::LAYOUT_NESTING (64).
    assert_eq!(nmb_argument_layout_max_nesting(), 64);
    let mut boxed_chain: Vec<Box<NmbStructMember>> = Vec::with_capacity(66);
    boxed_chain.push(Box::new(member(0, DataType::Float, 0)));
    for _ in 0..65 {
        let child_ptr: *const NmbStructMember = &*boxed_chain.last().unwrap().as_ref();
        let mut s = member(0, DataType::Struct, 0);
        s.nested_members = child_ptr;
        s.nested_count = 1;
        s.flags = NMB_STRUCT_MEMBER_HAS_NESTED_STRUCT;
        boxed_chain.push(Box::new(s));
    }
    let deep_ptr: *const NmbStructMember = &*boxed_chain.last().unwrap().as_ref();
    assert!(unsafe { nmb_argument_layout_new(deep_ptr, 1) }.is_null());
}
