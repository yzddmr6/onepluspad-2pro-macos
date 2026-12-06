# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the two kernel entry points against host stand-ins for IOKit and the radio."""
from pathlib import Path
import re
import sys

source, output = map(Path, sys.argv[1:])
backend = (source / 'PianoWifi.cpp').read_text()
frontend = (source / 'PianoWifiEthernet.cpp').read_text()
apple80211 = (source / 'PianoWifi80211.h').read_text()


def function(text, signature):
    """A driver definition ends at the closing brace at its own indentation."""
    start = text.index(signature)
    indent = re.match(r' *', signature)[0]
    end = text.index('\n' + indent + '}', start)
    return text[start:end + len(indent) + 2]


def section(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


def header(name, *parts):
    (output / name).write_text('\n'.join(parts) + '\n')


header('driver-state.inc', section(backend, 'struct DatapathSample {', 'bool gNetAttached'),
       section(backend, 'struct NetLink {', '// The port ('),
       section(backend, 'struct Level8 {', 'uint8_t gL8Out'))
header('ethernet-members.inc', section(frontend, '  IOBasicOutputQueue *fQueue', '  void counters('),
       function(frontend, '  IOReturn enable(').replace(' override', ''),
       function(frontend, '  IOReturn disable(').replace(' override', ''),
       section(frontend, '  UInt32 outputPacket(', '  IOReturn setPromiscuousMode').replace(' override', ''))
header('driver-functions.inc',
       *(function(backend, sig) for sig in [
           'extern "C" int piano_wifi_public_link_up(', 'bool stationLinkLive()', 'extern "C" int piano_wifi_assoc_snapshot(',
           'uint32_t netQueueAction(', 'int sysctlDatapath(struct sysctl_oid *, void *, int, struct sysctl_req *req)', 'void wakeTx()', 'void netLinkSnapshot(', 'void netTellLink(',
           'extern "C" int piano_wifi_net_attach_queue(', 'extern "C" void piano_wifi_net_set_enabled(',
           'extern "C" void piano_wifi_net_detach(', 'template <class Copy>\nstatic int offerFrame(',
           'extern "C" int piano_wifi_net_send(', 'extern "C" int piano_wifi_net_send_mbuf(',
           'void level8Follow(', 'bool level8Transmit()']),
       *(function(frontend, sig) for sig in [
           'void PianoWifiEthernet::netInput(', 'void PianoWifiEthernet::receive(',
           'void PianoWifiEthernet::syncRunning(', 'void PianoWifiEthernet::netLink(', 'void PianoWifiEthernet::updateQueue(',
           'UInt32 PianoWifiEthernet::sendPacket(', 'uint32_t PianoWifiEthernet::queueAction(']))

header('apple-functions.inc', function(apple80211, 'void PianoWifi80211::linkChanged('),
       function(apple80211, 'void PianoWifi80211::syncAssociation('))
header('start-args.inc', section(backend, 'struct Args {', '// The country every pass'))
header('start-functions.inc', *(function(backend, sig) for sig in [
    'void registerJoinSysctl()', 'void registerPhySysctls()', 'void registerPsSysctl()',
    'int runLink(', 'template <class T>\nT *allocateHalving(', 'void allocateLists()',
    'void portRegister()', 'bool ensureLock(', 'bool prepareControls()', 'bool PianoWifi::start(']))
