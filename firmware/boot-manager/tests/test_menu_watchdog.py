# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The boot manager runs under the Gunyah watchdog (32 s bite), and only MenuWait feeds it.

Every wait for input in the boot manager's code (the post-image of the UniXNU patch and the sources it links in) must
go through MenuWait, which feeds the watchdog before each wait, and no other call may block longer than a second.
Feeding anywhere else is a per-menu decision that one menu can get wrong: only the hand-off to a payload may feed.
A menu, submenu or dialog with its own wait loop, or its own feeding, would let a user who stays in it reset the tablet.
"""
import re
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
PATCH = HERE.parent / "unixnu-boot-manager.patch"
LINKED = [HERE.parent / "ErhaiBootBridge.c", HERE.parent / "ErhaiTouch.c", HERE.parent / "UiPicker.c"]
FUNCTION = re.compile(r"^(?:[A-Za-z_][\w ]*[ *])?(\w+) ?\((?!.*;\s*$)")
MAX_STALL_US = 1000000
FEEDERS = {"MenuWait", "UniXNUBootEntry"}
# What Nt36536Protocol.h waits with, NT36536_SETTLE_MS at the longest. Its only start takes about a second with the transfers.
DELAYS = {"touch_delay_us", "touch_sleep_ms"}
ALLOWED_SLEEP_MS_NAMES = {"NT36536_SETTLE_MS"}


def post_image(patch):
    """Yield (file, line number, enclosing function, text) for each line a patch leaves in its new files."""
    path = number = function = None
    for line in patch.splitlines():
        if line.startswith("+++ "):
            path = line[6:]
        elif line.startswith("@@"):
            hunk = re.match(r"@@ -\S+ \+(\d+)(?:,\d+)? @@ ?(.*)", line)
            number = int(hunk.group(1))
            header = FUNCTION.match(hunk.group(2))
            function = header.group(1) if header else None
        elif number is not None and line[:1] in (" ", "+"):
            current, function = next_enclosing(line[1:], function)
            yield path, number, current, line[1:]
            number += 1


def next_enclosing(text, function):
    if text.startswith("}"):
        return None, None
    match = FUNCTION.match(text)
    if match and not text.startswith("#"):
        name = match.group(1)
        return name, (None if text.rstrip().endswith("}") else name)
    return function, function


def source_lines(path):
    function = None
    for number, text in enumerate(path.read_text().splitlines(), 1):
        current, function = next_enclosing(text, function)
        yield path.name, number, current, text


def boot_manager_lines(patch_text):
    yield from post_image(patch_text)
    for path in LINKED:
        yield from source_lines(path)


def violations(lines):
    lines = list(lines)
    found = []
    wait = [l for l in lines if l[2] == "MenuWait"]
    kick = [i for i, l in enumerate(wait) if l[3] == "  ErhaiMenuWatchdogKick ();"]
    waits = [i for i, l in enumerate(wait) if "WaitForEvent (" in l[3]]
    if not kick or not waits or kick[0] > waits[0]:
        found.append("MenuWait must feed the watchdog unconditionally before it waits")
    for path, number, function, text in lines:
        if re.search(r"\bWaitForEvent ?\(", text) and function != "MenuWait":
            found.append(f"{path}:{number}: {function or '?'} waits without MenuWait: {text.strip()}")
        if re.match(r"\s+ErhaiMenuWatchdogKick ?\(", text) and function not in FEEDERS:
            found.append(f"{path}:{number}: {function or '?'} feeds the watchdog outside MenuWait: {text.strip()}")
        stall = re.search(r"\bStall ?\(\s*([^)]*)\)", text)
        if stall and function not in DELAYS and not (stall.group(1).isdigit() and int(stall.group(1)) <= MAX_STALL_US):
            found.append(f"{path}:{number}: {function or '?'} stalls without feeding the watchdog: {text.strip()}")
        if function not in DELAYS:
            sleep_ms = re.search(r"\btouch_sleep_ms ?\(\s*([^)]*)\)", text)
            if sleep_ms:
                arg = sleep_ms.group(1).strip()
                if arg not in ALLOWED_SLEEP_MS_NAMES and not (arg.isdigit() and int(arg) * 1000 <= MAX_STALL_US):
                    found.append(f"{path}:{number}: {function or '?'} sleeps too long without feeding: {text.strip()}")
            delay_us = re.search(r"\btouch_delay_us ?\(\s*([^)]*)\)", text)
            if delay_us:
                arg = delay_us.group(1).strip()
                if not (arg.isdigit() and int(arg) <= MAX_STALL_US):
                    found.append(f"{path}:{number}: {function or '?'} delays too long without feeding: {text.strip()}")
    return found


class MenuWatchdog(unittest.TestCase):
    def test_every_wait_feeds_the_watchdog(self):
        self.assertEqual(violations(boot_manager_lines(PATCH.read_text())), [])

    def test_rejects_a_menu_with_its_own_wait(self):
        own = PATCH.read_text().replace("MenuWait (EventCount, Events, &Signaled)",
                                        "gBS->WaitForEvent (EventCount, Events, &Signaled)", 1)
        self.assertEqual(len(violations(boot_manager_lines(own))), 1)

    def test_rejects_a_conditional_feed(self):
        gated = PATCH.read_text().replace("+  ErhaiMenuWatchdogKick ();\n+  return gBS->WaitForEvent",
                                          "+  if (Feed) {\n+    ErhaiMenuWatchdogKick ();\n+  }\n"
                                          "+  return gBS->WaitForEvent", 1)
        self.assertEqual(violations(boot_manager_lines(gated)),
                         ["MenuWait must feed the watchdog unconditionally before it waits"])

    def test_rejects_long_touch_sleep(self):
        lines = list(boot_manager_lines(PATCH.read_text()))
        bad = [
            (p, n, f, t.replace("touch_sleep_ms(NT36536_SETTLE_MS)", "touch_sleep_ms(35000)"))
            for p, n, f, t in lines
        ]
        self.assertEqual(len(violations(bad)), 1)

    def test_does_not_leak_single_line_delay_helper(self):
        lines = list(boot_manager_lines(PATCH.read_text()))
        synthetic = []
        fn = None
        for number, text in enumerate(
            [
                "static inline void touch_sleep_ms(unsigned ms) { gBS->Stall((UINTN)ms * 1000U); }",
                "    gBS->Stall(2000000);",
            ],
            1,
        ):
            cur, fn = next_enclosing(text, fn)
            synthetic.append(("Synthetic.c", number, cur, text))
        self.assertEqual(len(violations(lines + synthetic)), 1)


if __name__ == "__main__":
    unittest.main()
