# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply the storage-free diagnostic profile to a staged firmware tree."""
from pathlib import Path
import shutil
import sys

REPO = Path(__file__).resolve().parents[1]
root, diag, secpart = map(Path, sys.argv[1:])
board = root / "Platforms/OnePlus/erhaiPkg"
sil = root / "Silicon/Silicium/SiliciumPkg"
qcom = root / "Silicon/Qualcomm"
def edit(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise ValueError(f"Unexpected source in {path}")
    path.write_text(text.replace(old, new))

def trim(path, marker, end=""):
    text = path.read_text()
    start, rest = text.split(marker, 1)
    path.write_text(start + end)

# Use an explicit component list in the diagnostic DSC and FV.
for path in [sil / "SiliciumPkg.dsc.inc", qcom / "QcomPkg/QcomPkg.dsc.inc",
             qcom / "PakalaPkg/PakalaPkg.dsc.inc"]:
    trim(path, "[Components]")
dsc = board / "erhai.dsc"
trim(dsc, "  UniXNULib|", """[Components]
  SiliciumPkg/Sec/Sec.inf {
    <LibraryClasses>
      NULL|MdeModulePkg/Library/LzmaCustomDecompressLib/LzmaCustomDecompressLib.inf
  }
  MdeModulePkg/Core/Dxe/DxeMain.inf
  erhaiPkg/Diagnostic/Banner.inf
""")
edit(dsc, "  gUniXNUPkgTokenSpaceGuid.PcdUniXNURamDiskHandoff|0xA8000000", "  gQcomPkgTokenSpaceGuid.PcdBuildXblHobs|FALSE")
edit(dsc, "PcdDebugPrintErrorLevel|0x00000000", "PcdDebugPrintErrorLevel|0x80000003")
fdf = board / "erhai.fdf"
text = fdf.read_text()
fdf.write_text(text.split("  !include Include/APRIORI.inc")[0] + """  APRIORI DXE {
    INF erhaiPkg/Diagnostic/Banner.inf
  }
  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF erhaiPkg/Diagnostic/Banner.inf
  !include Include/RAW.inc

[FV.FVMAIN_COMPACT]""" + text.split("[FV.FVMAIN_COMPACT]")[1])
memory = board / "Library/MemoryMapLib/MemoryMapLib.c"
mem_dir = memory.parent
# SEC builds the dynamic memory map from ABL's live FDT before MMU setup; DXE consumers read the base table.
edit(memory, "gMemoryDescriptor[] = {", "mBaseMemoryDescriptor[] = {")
edit(memory, "NS_DEVICE}\n};", 'NS_DEVICE}\n};\n#include "DiagnosticMemory.c.inc"')
edit(
    memory,
    "  *MemoryDescriptor      = gMemoryDescriptor;\n  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);",
    "  *MemoryDescriptor      = mRegionCount ? gMemoryDescriptor : (EFI_MEMORY_REGION_DESCRIPTOR *)mBaseMemoryDescriptor;\n"
    "  *MemoryDescriptorCount = mRegionCount ? mRegionCount : (UINT8)ARRAY_SIZE (mBaseMemoryDescriptor);",
)
edit(mem_dir / "MemoryMapLib.inf", "  MemoryMapLib.c", "  MemoryMapLib.c\n  ErhaiMemoryFdt.c")
shutil.copyfile(diag.parent / "erhai/DiagnosticMemory.c.inc", mem_dir / "DiagnosticMemory.c.inc")
for name in ("ErhaiMemoryFdt.h", "ErhaiMemoryFdt.c"):
    shutil.copyfile(REPO / "boot/darwin" / name, mem_dir / name)

sec = qcom / "PakalaPkg/Library/PlatformSecLib/PlatformSec.c"
inf = sec.with_name("PlatformSecLib.inf")
edit(inf, "  ArmSmmuDetachLib", "  MemoryMapLib")
trim(sec, "#include <Library/ArmSmmuDetachLib.h>", """#include "Checkpoint.h"
#include "Handoff.h"
extern UINT64 gSecEntryArg0;
BOOLEAN BuildDynamicMemoryMap(CONST VOID *Fdt, UINT64 Base, UINT32 Bytes);

VOID
PlatformInitialize (VOID)
{
  // Preserve the scanout and stream configuration installed by the bootloader.
  struct handoff *handoff = (struct handoff *)(UINTN)gSecEntryArg0;
  struct mailbox *box = &handoff->console;
  checkpoint(box, "SEC enter\\n");
  if (!HANDOFF_HAS(handoff, fdt) || handoff->fdt == NULL) {
    checkpoint(box, "SEC FDT missing\\n");
    system_reset();
  }
  if (!BuildDynamicMemoryMap(handoff->fdt, box->base, box->size)) {
    checkpoint(box, "SEC dynamic memory map failed\\n");
    system_reset();
  }
}
""")
shutil.copyfile(diag / "Checkpoint.h", sec.with_name("Checkpoint.h"))
shutil.copyfile(REPO / "boot/darwin/Handoff.h", sec.with_name("Handoff.h"))
target = root / "Binaries/erhai/RawFiles/SecParti.cfg"
target.parent.mkdir(parents=True, exist_ok=True)
shutil.copyfile(secpart, target)
shutil.copytree(diag, board / "Diagnostic")
