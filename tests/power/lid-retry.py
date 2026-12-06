# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the gated XNU notification handler and its real DC clamshell predicate."""
import os
from pathlib import Path
import subprocess
import tomllib

out = Path(os.environ['OUT'])
xnu = Path(os.environ['BUILD']) / 'builder/out/k27/xnu'
root = 'iokit/Kernel/IOPMrootDomain.cpp'
pm = 'osfmk/arm64/piano_pm.c'
pin = tomllib.loads(Path('pins/kernel.lock.toml').read_text())['xnu']['commit']
(out / root).parent.mkdir(parents=True, exist_ok=True)
(out / root).write_bytes(subprocess.check_output(['git', '-C', xnu, 'show', f'{pin}:{root}']))
subprocess.run(['git', 'init', '-q', out], check=True)
series = Path('kernel/patches/xnu-12377.121.6').resolve()
for item in (series / 'series').read_text().splitlines():
    if item.endswith('.patch'):
        subprocess.run(['git', '-C', out, 'apply', '--include=' + root, '--include=' + pm, series / item], check=True)

source = (out / root).read_text()
kernel = (out / pm).read_text()


def block(text, signature):
    start = text.index('{', text.index(signature))
    depth = 1
    for at in range(start + 1, len(text)):
        depth += (text[at] == '{') - (text[at] == '}')
        if not depth:
            return text[start:at + 1]
    raise ValueError(signature)


def section(begin, end):
    start = source.index(begin)
    return source[start:source.index(end, start)]


code = """
#include <cassert>
#include <cstdint>
#define os_atomic_load(p, order) (*(p))
using boolean_t = bool;
bool piano_cancel_lock_take() { return false; }
void piano_cancel_lock_drop(bool) {}
bool piano_lid_retry_pending, piano_lid_request = true, cancelled;
struct { int window; bool cancelled; } piano_cancel;
struct { uint64_t paused_at; } piano_guest_clock;
constexpr int PIANO_WINDOW_CLOSED=0;
"""
for sig in ['void piano_s2idle_retry_lid()', 'bool piano_s2idle_lid_retry(bool consume)',
            'void piano_s2idle_consume_lid_retry()']:
    code += sig + block(kernel, sig.split()[1].split('(')[0] + '(') + '\n'
code += """
#define DLOG(...) ((void)0)
bool clamshellExists=true, clamshellClosed=true, clamshellDisabled, desktopMode, acAdaptorConnected;
unsigned clamshellSleepDisableMask, sleeps, dark, userActive, claims;
constexpr int kStimulusDarkWakeEvaluate=1;
void evaluatePolicy(int) { ++dark; }
constexpr unsigned kLocalEvalClamshellCommand=1<<15, kIOPMClamshellClosed=1<<4, kIOPMSleepNow=1;
constexpr int kIOPMSleepReasonClamshell=1,kIOPMWakeEventSource=2,kFullWakeReasonLocalUser=3;
void privateSleepSystem(int) { ++sleeps; }
bool shouldSleepOnClamshellClosed()
""" + block(source, 'IOPMrootDomain::shouldSleepOnClamshellClosed(')
code += '''
void dispatch(unsigned msg) {
''' + section('if ((msg & (kLocalEvalClamshellCommand', '#endif') + '''
bool eval_clamshell = msg & kLocalEvalClamshellCommand;
if (eval_clamshell && clamshellClosed)
''' + block(source, 'else if (eval_clamshell && clamshellClosed)') + '\n}\n'
code += '''
bool piano_s2idle_cancelled() { return cancelled; }
struct Root {
 bool wranglerTickled=false;
 unsigned fullWakeReason=0;
 void claimSystemWakeEvent(Root *,int,const char *,void *) { ++claims; }
 void requestUserActive(Root *,const char *) { ++userActive; }
 void wake(const char *piano_name) { if (!piano_s2idle_cancelled())
''' + block(source, 'if (!piano_s2idle_cancelled()) {') + '''
 }
};
int main() {
 const unsigned retry=kLocalEvalClamshellCommand|kIOPMClamshellClosed;
 Root root;
 for (unsigned mask : {0u, 1u}) for (bool disabled : {false,true}) {
  piano_cancel.cancelled=true; piano_cancel.window=1; piano_guest_clock.paused_at=10;
  piano_s2idle_retry_lid(); assert(!piano_s2idle_lid_retry(true));
  piano_cancel.window=0; assert(!piano_s2idle_lid_retry(false));
  piano_guest_clock.paused_at=0; assert(piano_s2idle_lid_retry(false));
  assert(piano_s2idle_lid_retry(false)); // policy sampled again before root consumption
  clamshellDisabled=disabled; clamshellSleepDisableMask=mask; acAdaptorConnected=false;
  unsigned old=sleeps; dispatch(retry); dispatch(retry);
  assert(sleeps==old+(!disabled && !mask) && !piano_lid_retry_pending);
 }
 acAdaptorConnected=true; piano_s2idle_retry_lid(); unsigned old=sleeps;
 dispatch(retry|kIOPMSleepNow); assert(sleeps==old+1);
 piano_s2idle_retry_lid(); dispatch(retry); assert(sleeps==old+1);
 for (const char *wake : {"lid","power-key"}) {
  piano_s2idle_retry_lid(); cancelled=true; root.wake(wake); assert(piano_lid_retry_pending);
  cancelled=false; root.wake(wake); assert(!piano_lid_retry_pending && root.wranglerTickled);
  dispatch(retry|kIOPMSleepNow); assert(sleeps==old+1);
 }
 assert(userActive==2 && claims==2);
}
'''
(out / 'retry.cpp').write_text('#include <initializer_list>\n#include <cstddef>\n' + code)
subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                '-fno-sanitize-recover=all', out / 'retry.cpp', '-o', out / 'retry'], check=True)
subprocess.run([out / 'retry'], check=True)
