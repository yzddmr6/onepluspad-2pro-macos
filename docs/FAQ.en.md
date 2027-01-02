<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

[Before you install](#before-you-install) · [Installing, updating and starting](#installing-updating-and-starting) · [Apps and accounts](#apps-and-accounts) · [Keyboards and stylus](#keyboards-and-stylus) · [Charging, temperature and external displays](#charging-temperature-and-external-displays) · [Limits, settings and logs](#limits-settings-and-logs)

## Before you install

### Which devices are supported

Only three models: the OnePlus Pad 2 Pro (OPD2413), the OPPO Pad 4 Pro (OPD2409) and the OnePlus Pad 3 (OPD2415), with 8 GB, 12 GB or 16 GB of RAM and 256 GB or 512 GB of storage. Tablets flashed with the global OxygenOS work too. The full list of requirements is under [Preparation](INSTALL.en.md#preparation).

The three share one board and use the same `installer.img`, which recognizes the model, the capacity and the memory by itself. On the computer route the build takes `--model opd2409` for the OPD2409 and `--model opd2415` for the OPD2415. Once installed, About This Mac names the OnePlus Pad 2 Pro on all three.

- **Other tablets and phones** cannot be installed, and no port to them is planned, for example to the OnePlus Pad 3 Pro, the OPPO Pad 5 Pro, the OnePlus Pad 2 or the OnePlus Ace 6. Their chip or board differs, and starting, partitions and drivers would all have to be done again; to port it yourself, see [Architecture](ARCHITECTURE.en.md) and [Contributing](../CONTRIBUTING.en.md).
- **Tablets whose memory or storage was enlarged by hand** are outside the supported range. The installer does not refuse a memory size, the memory map is computed at every start from what the bootloader reports, and storage follows the actual partition table; enlarging a tablet in order to install macOS is not recommended.
- **The model shown is not the one you have**: the installer goes by the stock partition table. Some OnePlus Pad 2 Pro tablets carry the OPD2409's and are taken for the OPPO Pad 4 Pro; only the name shown differs. A OnePlus Pad 3 once flashed from a computer with the OPD2413's full package is taken for an OPD2413; its Wi‑Fi then uses the OPD2413's radio file, which can affect the signal. Both can be installed as usual, and nothing is written in the wrong place.

### Will it erase my data, and can I go back to Android

It erases your data, and you can go back. A clean install erases all user data of Android, Linux and macOS; the installer backs up only the partition table and the boot partitions. See [Installation](INSTALL.en.md#installation).

To go back to stock Android, choose "Restore Android" in the installer. It restores the backup on the ESP and erases the Android data once more; see [Restoring Android](INSTALL.en.md#restoring-android). Do this first as well if you want to flash the full stock package from a computer, so that the partition table is the stock one again. The bootloader stays unlocked. A tablet installed from a computer uses the backup in the computer's `--work` with `tools/install restore-android`.

### Can I choose the size of each system, and change it later

Yes. In a clean install, choose a layout and tap "Adjust sizes", then drag the dividers or type numbers: you decide what Android and Ubuntu get, and macOS gets the rest. Without this Android has only 16 GiB; see [Layouts](INSTALL.en.md#layouts).

Later, "More space for macOS" under "Install and update" in the boot menu takes space from Ubuntu or Android and keeps the data of macOS; taking it from Android erases Android's apps and data. See [More space for macOS](INSTALL.en.md#more-space-for-macos). Giving more to Ubuntu or Android takes a clean install.

With partitions of your own on the tablet, updates and "Reinstall macOS" work and leave them alone. A clean install, "More space for macOS" and "Restore Android" change the partition table: back up and delete those partitions first.

### Can I install without a Linux computer

Yes. Installation happens on the tablet: the computer runs `fastboot boot installer.img` once, with Google's platform-tools on Windows, macOS or Linux, and the tablet downloads, assembles and writes by itself; see [Installation](INSTALL.en.md#installation). The tablet needs Wi‑Fi with internet access.

Only the computer route (preset files, building from source) needs x86_64 Linux; see [Building](BUILD.en.md).

### Why is there no system image to download

This project publishes only the source, the installation environment `installer.img` and prebuilt archives without Apple files. The tablet downloads Apple's files from Apple's servers itself during installation and assembles the kernel collection, the system disk and the boot payload in place, so there is no system image to download.

The assembled system (`BOOT.BIN`, the kernel collection and the system disk) cannot be distributed:

- It contains Apple's files. You obtain macOS's system files from Apple on your own computer, under Apple's software license agreements; this repository neither contains nor distributes Apple's files, and confirming that your use complies with Apple's license is up to you.
- It links code under incompatible licenses. A few drivers taken from Linux are GPL-2.0-only; in the kernel collection they are linked with the APSL-2.0 XNU and Apple's own kernel extensions, and such a combination cannot be redistributed. The files are listed in [NOTICE](../NOTICE).

The Release's prebuilt archives contain no Apple files and were never linked with Apple's kernel extensions; the installer on the tablet and the computer route's `--prebuilt auto` both use them. What the prebuilt archives hold and how they are checked is in [Architecture](ARCHITECTURE.en.md#prebuilt-archives).

## Installing, updating and starting

### Fastboot does not open, or flashes up and returns to Android

Unplug the cable first, enter fastboot with the keys as in [Entering fastboot](INSTALL.en.md#entering-fastboot), then connect the computer with a USB 2.0 cable. If that does not help, try another port or another computer.

- **ColorOS 17 and OxygenOS 17**: the stock bootloader offers no bootloader fastboot, and another cable does not help. Go back to ColorOS 16 with the official downgrade package (this erases your data), check that the active slot is A, then install. If the bootloader is still locked, do not upgrade to 17.
- **Only fastbootd opens** (`fastboot getvar is-userspace` says `yes`, also after `fastboot reboot bootloader`): macOS cannot be installed. Do not flash `installer.img` to any partition in fastbootd.
- **Do not flash `abl` or other bootloader partitions one by one**: with a wrong one the tablet may never start again.
- **With macOS already installed**, updates need no fastboot: update on the desktop or from the boot menu, see [Upgrade](INSTALL.en.md#upgrade).

### The installer says that Android is in slot B, or has not finished an update

In both cases nothing has been written yet; put it right, then install:

- **`Android is in slot B`**: the boot partitions of slot A are of an older version, and Android would show a black screen after the installation. Start Android and install the full package of the same version once with its local installation, which moves the system to slot A; a newer version also works, but do not go to 17. `fastboot --set-active=a` is no substitute: it switches the slot and does not update the boot partitions.
- **`Android has not finished a system update`**: part of the update is still on `userdata`, and Android would not start once that is erased. Start Android and wait until the update has finished.

Both concern only a clean install of a layout with Android. A layout with macOS only, updates and "Reinstall macOS" go on, and no such judgement is made of a custom system whose vbmeta does not describe the system partitions or has verification off.

### Android in the boot menu leads to a black screen

Android is in slot B, and the boot menu starts slot A, whose boot partitions are of an older version. This happens when Android was in slot B before the installation, or [took a system update](INSTALL.en.md#do-not-take-android-system-updates) afterwards. macOS is not affected.

- **To use Android now**: [enter fastboot](INSTALL.en.md#entering-fastboot) and run `fastboot --set-active=b` and `fastboot reboot`. To return to the boot menu and macOS, do the same with `a`. The data of both stays as it is. After switching back to `a`, the bootloader starts it only 7 times; the next update lifts that limit. If the tablet stops in fastboot before then, see [below](#the-tablet-stops-in-fastboot-or-starts-android-without-the-boot-menu).
- **To start it from the menu**, install again, which erases the data of both: back up, [restore Android](INSTALL.en.md#restoring-android), install the full package once with Android's local installation, which moves the system to slot A, then do a clean install.

### An update on the tablet fails, or there is no "Check for update"

From 1.3.0 on, when an update on the desktop fails, click "Update…" again first: what has been downloaded is kept. If the tablet returns to the desktop at once, update from the boot menu once; see [Updating on the tablet](INSTALL.en.md#updating-on-the-tablet).

If that does not help, or the version is older, update once with a computer; all data stays. Download `installer.img` of the latest release, [enter fastboot](INSTALL.en.md#entering-fastboot), run `fastboot boot installer.img` and choose "Update to N" on the welcome screen. Do not choose "Clean install" or "Reinstall macOS": they erase macOS. After that the tablet alone is enough.

These cases come from the old installer on the tablet, and trying again does not help:

- It stops at "Check the tablet" with `Wrong board project ID`: the installer of 1.0.0 and earlier.
- macOS works, but the welcome screen says "Not finished last time" and has no "Check for update" button: the installer of 1.2.0 and earlier.
- You made partitions of your own, and it says `Unrecognized partition layout`: the installer of 1.2.0 and earlier.
- The installer's screen stays dark: the installer of 1.2.0 and earlier.

**The menu bar panel shows the version as "Previous"**: the new version failed to start twice in a row, and the tablet went back to the previous one by itself. Your data is not affected; update again. This fallback exists from 1.3.0 on.

**The update finished, but the version is the same**: an update from 1.2.0 or earlier in the boot menu takes "Install and update" twice. The first time replaces only the installer; the second time choose "Update to N". See [Updating on the tablet](INSTALL.en.md#updating-on-the-tablet).

### Login takes five minutes every time after an update

If login takes about five minutes on every boot after a change of macOS version, check this before reinstalling. The project's startup monitor ends a stuck `UserAccountUpdater`, but the media migration tool it started can still be waiting for Wallet to reply. These steps cover one case observed on macOS 27.3.1 (26C91).

Once the desktop appears, run these commands in Terminal in the affected account. Keep the output local.

```sh
sw_vers -buildVersion
ps -axo uid=,pid=,etime=,comm= | awk -v u="$(id -u)" '$1 == u && $NF ~ /\/(AMSDataMigratorTool|accountsd|passd)$/'
log show --last boot --style compact --predicate 'process == "passd" AND eventMessage CONTAINS "asked to respond to account update"'
```

Continue only on `26C91` with one row for each process. The second column is the PID. Check that the number in `passd[number:…]` on a request during this migration matches this user's `passd` PID. Replace `MIGRATOR_PID` with the PID of `AMSDataMigratorTool` and `ACCOUNTSD_PID` with that of `accountsd`. Run both samples twice.

```sh
sample MIGRATOR_PID 1 -file /dev/stdout | awk '/Call graph:/{p=1} /Total number in stack|Binary Images:/{exit} p'
sample ACCOUNTSD_PID 1 -file /dev/stdout | awk '/Call graph:/{p=1} /Total number in stack|Binary Images:/{exit} p'
```

Look for both of these call paths in both rounds. The frames in each path must be on the same branch of one thread.

- In `AMSDataMigratorTool`, `AMSCommerceMigrator` is waiting on `AMSPromise` and has yet to enter `_migrateiTunesInformation`.
- In `accountsd`, `_saveWithError:` calls through `PKPassLibrary noteACAccountChanged:` to `WAITING_FOR_A_SYNCHRONOUS_REPLY`.

**Stop if anything differs, a command fails or Wallet or Apple Pay is in use.** If the samples match, ask this user's Wallet service to exit once. The system starts it again on demand.

```sh
launchctl kill SIGTERM "gui/$(id -u)/com.apple.passd"
```

Check whether migration finished.

```sh
log show --last boot --style compact --predicate 'process == "AMSDataMigratorTool" AND eventMessage CONTAINS "Finished AppleMediaServices data migration"'
defaults read com.apple.AppleMediaServices AMSLastMigratedBuildVersion
sw_vers -buildVersion
```

If the PID in the completion message matches the original `AMSDataMigratorTool` and the last two commands agree, save your work and restart to check login.

If there is no completion message, check the processes, log and samples again. Send `SIGTERM` once more and check the result only if the same migrator has moved on to `saveVerifiedAccount` in `_migrateiTunesInformation`, the new `passd` PID logged a request after the first signal and `accountsd` is stuck in the same call path again. If still unfinished or there is no progress, stop and [report the problem](#how-to-collect-logs). Leave Wallet enabled and the migration version untouched.

### What if the tablet cannot reach GitHub or downloads slowly

For an installation the tablet downloads about 110 MiB from GitHub and about 13 GiB from Apple's servers. When GitHub is slow or out of reach, try in this order:

- on the confirmation screen, leave "Get GitHub's files from" at "Automatic" and tick "Allow third-party mirrors". The installer measures GitHub and a few built-in public mirrors once and uses the fastest; when one fails, the next goes on from what has arrived. Others run the mirrors, so without the tick only GitHub is used; a file from any of them is checked against its SHA-256 and dropped when it differs. Apple's files always come from Apple;
- use a network that reaches GitHub, for example a hotspot shared by a computer or phone that runs a proxy;
- run a proxy app on a computer or phone with LAN connections allowed, and enter its address and port, for example `192.168.1.10:7890`, under "HTTP proxy (optional)" on the installer's Wi‑Fi screen; every download goes through it. Only HTTP proxies are supported; the HTTP or mixed port of most proxy apps works.

For an update on the macOS desktop, the mirrors are the option "Allow third-party mirrors of GitHub" in the confirmation, and the download also uses the HTTPS proxy of System Settings. The checksums always come from GitHub, so when GitHub cannot be reached at all, another network or a proxy is still needed.

In the installer this can also be changed during the download: "Change network or source" on the progress screen, and what has been downloaded is kept. When a check for updates fails, "Change network or proxy" is under the message. When the Wi‑Fi screen says that the network has no DNS server, enter an HTTP proxy by its IP address, which resolves the names.

### The tablet stops in fastboot, or starts Android without the boot menu

On a tablet with macOS installed, [enter fastboot](INSTALL.en.md#entering-fastboot) and run these two commands; data and `boot_a` are not touched:

```sh
fastboot --set-active=a
fastboot reboot
```

The boot menu is in slot A's `boot_a`: when the bootloader does not start slot A, the menu does not appear. `fastboot getvar current-slot` and `fastboot getvar slot-unbootable:a` tell why:

- **The slot is `a` and `slot-unbootable:a` is `yes`**: the tablet stops in fastboot, and `fastboot boot installer.img` fails with `Load Error` too. Writing `boot_a` from a computer, or switching the active slot, clears slot A's "successful" mark, and without that mark the bootloader starts slot A only 7 times.
- **The slot is `b`**: every start goes straight to stock Android. Users have seen the active slot become B after starting Android once from the boot menu.

Slot A then has 7 starts again. After that, [update](INSTALL.en.md#upgrade) once, or start Android once from the boot menu and let it reach its desktop: either sets the "successful" mark again, and starts are no longer counted.

### I flashed installer.img to boot, and the tablet keeps returning to the installer

Write the stock `boot.img` back to `boot_a`; this takes a computer. `installer.img` is only started from memory with `fastboot boot` and never flashed to a partition: in `boot_a` it replaces the stock boot image, which is why the installer says `boot_a holds the RAM installer` and stops.

1. Get the stock `boot.img`, from a backup made before flashing or from a full package. It has to be of exactly the Android version on the tablet; otherwise Android may have no Wi‑Fi or may not start.
2. [Enter fastboot](INSTALL.en.md#entering-fastboot) and run:

   ```sh
   fastboot flash boot_a boot.img
   fastboot reboot
   ```

3. Once Android is up, install with `fastboot boot installer.img`.

### How do I rescue a broken installation

Run `fastboot boot installer.img` again: a stopped installation carries on where it stopped. This project leaves the stock bootloaders unchanged, the installer stops at an error, and it has backed up the partition table and the boot partitions to the ESP before writing.

Find the section for the tablet's current state under [Recovery](INSTALL.en.md#recovery); how to read the error screen is under [When something goes wrong](INSTALL.en.md#when-something-goes-wrong). If you cannot solve it, open an issue with the error screen's reason and `EFI/erhai-installer/install.log`; see [How to collect logs](#how-to-collect-logs).

### What are the default account and password

The installer lets you set your own administrator account; with "Use default account" it is `erhai`, password `yzddmr6`, also an administrator. Setup Assistant is skipped and the tablet logs in to the desktop automatically.

With the default account, change the password after installation by running `passwd` in Terminal. On the computer route you can replace the account settings at build time with `--recipe`; see the [build guide](BUILD.en.md#custom-account-and-files). The build output and the bundle contain account data; keep them on your own computer.

### Can I update macOS, or choose its version

Not in System Settings, and there is no choice of version. Each release of this project goes with one macOS version; the kernel and the drivers are made for it, and another one does not start.

A new macOS comes with a new release of this project, and the update changes macOS too and keeps the data; see [Changing the macOS version](INSTALL.en.md#changing-the-macos-version). So macOS does not announce new versions with a badge or notices; security data such as XProtect's still updates in the background.

## Apps and accounts

### Do AirDrop and Handoff work while signed in to an Apple Account

AirDrop works, without signing out. Handoff, Universal Clipboard, iMessage and text message forwarding do not. While signed in, the Home app shows only its background, without homes or accessories.

- **AirDrop**: set it to Everyone on both devices; tap the other device among those nearby to send, and the other side accepts. macOS 27 recognizes devices by a 6-digit pairing code, and between two devices on the same account it looks them up in the account's device list on Apple's servers instead. Joining that list takes a factory hardware attestation from the Secure Enclave, which this tablet does not have, so this project turns pairing codes off by default.
- **What does not work** accepts only devices in that list, and no setting on the tablet changes that.

To bring pairing codes back, run this in Terminal and restart. Devices on the same account then no longer see each other.

```sh
sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true
```

### Can I use the App Store and iCloud

Yes. The Apple Account, the App Store and core iCloud services (push, Calendar, Find My, iCloud Drive and others) work. The tablet has no Apple security chip, so iCloud Advanced Data Protection and FileVault, which depend on it, are not supported.

If signing in fails with "Verification Failed" and an unknown error, turn off proxies and VPNs for the moment and sign in again.

### What if an app cannot be added to Accessibility

Open System Settings > Privacy & Security > System & App Protection Override, click +, pick the app under Recently Requested or with Choose Apps, and choose Override System Protections. Use + as well when dragging the icon into the list does nothing.

This is a new rule of macOS 27.3 and is the same on a Mac: when an app without Apple's assistive technology entitlement (menu bar managers, window managers, Computer Use and the like) asks for this permission, the system shows no dialog and does not put the app in the Accessibility list. Such an app can see and control everything, so allow only apps you trust.

### Why do iPhone and iPad apps download but not open

Apps marked “Designed for iPhone” or “Designed for iPad” in the App Store carry Apple's encryption, and the key to it exists only in Apple's chips. They download but do not open, and software cannot change that. Use the app's Mac version, or its website in a browser.

### Rosetta cannot be installed; do Intel apps run

No. Apps that exist only for Intel (x86_64) do not open; the system has no Rosetta 2, and support for it is not planned.

Download the version marked Apple silicon (arm64) or Universal from the developer's website; one with only an ad-hoc signature works too. For an app you already have, select it in the Finder and press Command-I: if the Kind line names only Intel, it does not run.

### The website only has an Intel installer, as with Steam

Steam itself has an Apple silicon version; only the launcher in the website's `steam.dmg` is still for Intel, which is why it asks for Rosetta when opened. Valve's own update server has a universal launcher. Delete the one from the website from Applications first, then run in Terminal:

```sh
cd ~/Downloads
valve=https://client-update.steamstatic.com
curl -fo steam.zip "$valve/$(curl -fs $valve/steam_client_osx | grep -o 'appdmg_osx\.zip\.[0-9a-f]*')" &&
  unzip -o steam.zip && tar -xf SteamMacBootstrapper.tar.gz &&
  spctl -a -vv Steam.app && mv Steam.app /Applications/
```

`spctl` checks Apple's notarization and the developer's signature. When they are good it prints `accepted` and `origin=Developer ID Application: Valve Corporation (MXGJJ98X76)`, and only then is Steam moved to Applications; if it prints anything else, do not open it. At its first start Steam updates itself, then shows the login window. Mac games that exist only for Intel and Windows games still do not run.

For another app in the same situation, look for its App Store version, or for a download with `arm64` or `universal` in its name on the developer's release page.

### Do Docker, virtual machines and Android emulators run

Docker and ARM64 Linux virtual machines do. `krunkit`, which runs them, is installed with the system; the steps are in [Virtual machines and Docker](../userland/virt/README.en.md).

Apps that use Apple's virtualization interfaces (Hypervisor, Virtualization) do not, such as MuMu and other Android emulators, and Parallels Desktop.

### Can I run PyTorch and language models on the GPU?

Yes. PyTorch from `pip` (with the device `mps`), MLX and the Metal build of llama.cpp train and run models on this GPU as they are. The desktop and other applications stay smooth while they compute.

A model has to fit in the memory the GPU may use, about 8.2 GiB on a tablet with 16 GB. With very small ones the CPU can be faster: Qwen3 0.6B in 4 bits makes about 75 tokens a second on the GPU with MLX; with llama.cpp it makes about 150 on four CPU threads and about 33 on the GPU.

### Can I back up with Time Machine

Yes, to an SMB share on the local network (a Mac or a NAS) or a disk on the USB-C port. Back up and restore something unimportant once before relying on it.

As on a Mac with Apple silicon, Time Machine does not restore the system itself: reinstall the system with this project's installer, then bring accounts, apps and files back from the backup with Migration Assistant. “Update” keeps the user data of macOS; “Reinstall macOS” and a clean install erase it, so back up first.

### Every start asks for a restart after Migration Assistant or a Time Machine restore

On the "Restart" page, wait a few minutes for the system to move the data into place, then press Command-Q on a keyboard to leave the page and go on to the desktop; if the page has a countdown, press it before the countdown ends.

On the desktop, check your data item by item, and **do not erase the old Mac or the backup before you have**: after leaving the page this way, some found that their data had not arrived. If data is missing, or the page is back at the next start, run this command in Terminal and attach its output to an issue; a line with `Shove failed` means that the data was not moved into place.

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

You can also do without Migration Assistant: set the tablet up as usual, then copy the files from the other Mac or from an external disk.

## Keyboards and stylus

### When does the on-screen keyboard appear, and how do I hide it

Tap with a finger where you can type and the on-screen keyboard rises; it goes when there is nothing to type in any more. The keyboard icon in the menu bar opens or hides it at any time.

- **A tap does not raise it**: it stays down for a click with a mouse, and when an app puts the cursor in a field by itself. Tap that field with a finger.
- **With a keyboard attached**: attach the keyboard cover, or type on an external keyboard, and it goes, and a tap in a text field does not raise it any more. To use it then, click the keyboard icon in the menu bar: taps raise it again until you type on a real keyboard.
- **To keep it from rising by itself**, turn off Auto Keyboard in the ErhaiStatus panel of the menu bar and use the icon alone.
- **On the lock screen and at the login window** it is always there, at the top of the screen, or comes at a touch of the screen when a keyboard is connected. If it does not show or does not respond, briefly press the power key and the volume key beside it together to get the system's own Accessibility Keyboard instead, and once more to go back.
- **In two halves**: in landscape, hold the hide key at the bottom right, and hold it again to join them.
- **As a trackpad**: for buttons too small for a finger, tap the pointer key left of the space bar, and the keyboard turns into a trackpad: one finger moves the pointer and its tap is a click; two fingers scroll and their tap is a right click; the two fields below are the left and the right button, and holding the left one while another finger moves drags. The keyboard icon brings the keys back.

### What if the stylus does not write

Attach the pen to the tablet, then lift it off, so that it connects. A stylus sends nothing to the screen until it gets a command from the tablet over Bluetooth; ErhaiPen, an application that runs once you log in, does this:

1. The first time, attach the pen to the tablet, then lift it off. For a pen that does not attach, keep it beside the tablet and open ErhaiPen once from Applications.
2. From then on the pen writes once you lift it off. While it is attached, the screen does not scan for a stylus.
3. For another pen, repeat step 1.

If it still does not write, run `erhai-pen status` in Terminal, without `sudo`. It lists every step from the Bluetooth connection to the screen receiving the pen; include all of its output when you open an issue. The common cases:

- `bluetooth  off`: turn Bluetooth on in System Settings > Bluetooth.
- `no command service`: the pen may have been paired again in another system. Forget it in System Settings > Bluetooth, then attach it once more and lift it off.
- `firmware none` with `scan type 0`: the pen's model could not be read. Set the type with `erhai-pen on 3`; the number runs from 1 to 6, and if you are not sure, try them in turn. The setting is kept across restarts. `erhai-pen on` goes back to choosing automatically, and `erhai-pen off` turns the stylus off.

### How do I copy and paste on the official keyboard cover

Press **Left Alt+C** to copy and **Left Alt+V** to paste. The cover follows the Mac layout: Command (⌘) sits on either side of the space bar, with Option (⌥) one key farther out. That makes the left `Alt` key Command and the `Win` key Option. Left `Ctrl` is still Control.

### How do I go on using the keyboard cover off the tablet

Log in and attach the cover. A few seconds later macOS shows "Connection Request from: OnePlus Pad 2 Pro Keyboard"; click Connect. From then on the cover types and points over Bluetooth when it is taken off, and returns to its contacts when it is attached.

If the request does not show up, or you clicked Cancel, take the cover off and attach it again. To stop using it this way, forget the device in System Settings › Bluetooth.

### How do I take a screenshot without a keyboard

On the desktop, briefly press the power key and the volume key beside it together for a picture of the whole screen, as ⇧⌘3 does.

## Charging, temperature and external displays

### Why is charging slower than the charger allows, and can the charger power the tablet directly

The power depends on the charger, the battery level and the battery's temperature: it is lower when the battery is fuller, too cold or too warm. To see the maximum, plug in below 30% with a cool tablet.

- **The original SUPERVOOC charger** gives up to 80 W, **USB PD with PPS** up to 10.5 V and 5 A.
- **USB PD without PPS** uses only its 9 V profile, up to 3 A, also when the charger is marked 65 W or 100 W: the tablet's charging circuit cannot take the fixed profiles of 12 V and above. Docks often pass on only fixed profiles.
- **A computer's USB port** gives too little; the battery still drains while connected.

The charger can power the tablet directly: connect the original SUPERVOOC charger and turn on Bypass Power in the menu bar panel. The battery stays at its current level, neither charging nor discharging, and the switch goes off when the charger is unplugged. To stop at a fixed level instead, set the charge limit below 100% in System Settings > Battery: once the level reaches the limit, the charger carries the tablet in the same way. Run `ioreg -rc ErhaiPower -w0 | grep -o '"BypassMode"=[A-Za-z]*'` in Terminal: `Yes` means that it does so now. It says `No` for a while when the level is 1% above the held level or the limit, or the battery is warm.

If charging still looks wrong, collect the log under "Charging is slow or does not start" in [How to collect logs](#how-to-collect-logs).

### Is 100 °C normal for the CPU

Yes. The menu bar shows the hottest spot inside the chip, which is much warmer than the case under full load. The CPU slows down from 118 °C and the GPU from 105 °C, and the tablet shuts down at 125 °C, as under Linux on the same tablet. A peak of a few seconds when the screen turns on or an app opens is normal too. The temperature card of the menu bar panel shows the CPU, the GPU, the body and the battery separately.

If it stays high while you do nothing, open Activity Monitor and sort by CPU to see which program it is. Syncing a cloud drive or indexing a newly connected disk does this, and stops when it is done.

For a cooler tablet, turn on Low Power Mode in System Settings > Battery: under full load the hottest core drops from 104 °C to 56 °C, for about a third less performance.

### A display stays black, or offers no 4K at 120 Hz

For a black display, change the cable first: many charging cables carry no video, so use the one that came with the display or one marked for video. If a direct USB-C connection still shows nothing, connect through the HDMI or DisplayPort of a dock.

- The maximum is 5K at 60 Hz, 4K at 120 Hz and 1440p at 144 Hz; there is no 4K at 240 Hz. 4K at 120 Hz needs a display with Display Stream Compression (DSC), which some displays have to be told to use in their own menu. It starts at 60 Hz when first connected; choose 120 Hz in System Settings > Displays.
- When a dock carries USB 3 data at the same time, the picture has half the bandwidth, and the refresh rate at 4K can be lower.
- Only one display can be connected at a time.

If another cable and connector do not help, collect the log under "An external display shows nothing" in [How to collect logs](#how-to-collect-logs).

## Limits, settings and logs

### What does not work, and what are the limitations

Not available:

- FileVault disk encryption, and iCloud Advanced Data Protection, which depends on Apple's security chip;
- macOS updates in System Settings, see [above](#can-i-update-macos-or-choose-its-version);
- [Intel apps](#rosetta-cannot-be-installed-do-intel-apps-run), [App Store apps designed for iPhone and iPad](#why-do-iphone-and-ipad-apps-download-but-not-open), [Android emulators and Parallels Desktop](#do-docker-virtual-machines-and-android-emulators-run);
- [Handoff, Universal Clipboard, iMessage and Home](#do-airdrop-and-handoff-work-while-signed-in-to-an-apple-account);
- unlocking by fingerprint or face: the tablet has no Touch ID, and the front camera takes flat pictures without depth, so a photo could pass for a face;
- third-party kernel extensions, such as Tuxera NTFS, some virtual network adapters and some security software: a Mac needs its security lowered in recovery mode to install them, and this tablet's way of starting has no such step. Use an alternative without a kernel extension.

Known limitations:

- The system does not update data in the background during sleep (Power Nap on a Mac): the tablet wakes only when you press the power key, open the keyboard cover, press one of its keys or plug in a charger, or at a time scheduled by an app or `pmset`. A double tap does not turn the screen on.
- The tablet has a single USB-C port: a display, peripherals and charging at once take a powered dock.
- When you connect from the tablet to another Mac with Screen Sharing, choose Standard: High Performance uses 4:4:4 video, this chip decodes 4:2:0 only, and the picture stays black.
- MetalFX frame interpolation is not usable yet, so leave it off in games; MetalFX upscaling works.
- Apps cannot create `SecureEnclave` keys that ask for the password or biometrics at every use; creating one fails with an error. Keys without such a condition can be created and are protected by software, see [security](../SECURITY.en.md).

### Which settings differ from native macOS

Only what had to change:

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | The language chosen at installation (Simplified Chinese by default); with Simplified Chinese, Pinyin – Simplified is added (ABC stays selected) | Setup Assistant is skipped, so the language is chosen at installation (on the computer route, by the recipe's `language`; see the [build guide](BUILD.en.md#custom-account-and-files)); other languages get no extra input source. Change both in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login to the account set at installation, an administrator | On | Same as above |
| Wi‑Fi regulatory country | China (CN) | Set from the language and region chosen at installation (on the computer route, from the recipe's `locale`; see the [build guide](BUILD.en.md#custom-account-and-files)); changing the region in System Settings later does not affect it. To use the tablet in another country, choose that region at installation |
| SecureToken for the account | Software-backed | Both the default account and accounts created in Users & Groups get a software SecureToken (no security chip behind it, see [SECURITY](../SECURITY.en.md)), so LocalAuthentication flows such as Find My Mac can verify the local password |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| AirDrop pairing codes | Off | With codes, devices on the same Apple Account do not see each other, see [above](#do-airdrop-and-handoff-work-while-signed-in-to-an-apple-account) |
| Apple Music HLS streaming (`noHLS`) | Off | Music's default HLS streams need Apple's security chip and do not play on the tablet; with HLS off, songs come as Apple's 256 kbps AAC files, and the system still checks the subscription. Lossless and Dolby Atmos exist only as HLS and are not available |
| Bluetooth GATT MTU | 512 (stock 527) | The detached official keyboard's HID report map over Bluetooth is 567 bytes, over ATT's 512-byte attribute limit; at an MTU of 517 the system reads only the first 516 bytes and neither keyboard nor trackpad works. Checked at every boot |
| Background services: watchdogd, mobileactivationd, prngseedd, modelcatalogd and ModelCatalogAgent, which download Apple Intelligence's models, and SoftwareUpdateNotificationManager, which announces macOS updates | Off | The first three do harm when they run on this tablet: they keep restarting, keep the programs that call them waiting, or make the kernel fail when they exit. macOS counts every Mac that is not a virtual machine as supporting Apple Intelligence and would download gigabytes of models for a Neural Engine this tablet does not have, so the models are not downloaded and Apple Intelligence's features show their models as unavailable; Spotlight and Siri work as usual. macOS updates cannot be installed here, so they are not announced. Touch ID, NFC, cellular and the like run as usual and find no hardware, as on a Mac without it. `image/disabled-jobs` lists each with its reason. An upgrade turns them off at boot too, and turns back on at boot a service that a newer version no longer turns off |

A new account's wallpaper is the built-in still picture Mac Blue: the animated wallpaper keeps about 164 MB of memory resident, about 100 MB of it graphics memory. The animated wallpapers are all still there and can be chosen in System Settings. The screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

### How to collect logs

Keep each issue to one problem and give four things:

- the model, its memory and storage, which systems are installed, and the charger, dock or peripherals connected at the time;
- the version of the project, see [How to check the version](#how-to-check-the-version);
- what brings the problem about, whether it happens every time or now and then, and since which version;
- the problem report, and the logs below that go with the problem.

**Problem report**: from 1.3.0 on, click the status icon in the menu bar within an hour of the problem and choose Collect Problem Report in the More menu. In up to two minutes a text file opens, which stays on the desktop: read it, then attach it. It holds the version, how the last session ended, the record of the last charge, what the drivers logged in the last hour, and the last day's crashes of WindowServer, the graphics driver and the project's programs. The user's and the computer's name, the serial number and hardware addresses are struck out, no other program's log is in it, and nothing is sent by itself.

For a problem outside of that, or when the desktop cannot be reached, collect what you need separately:

- **System log**: soon after the problem, run `log show --last 10m --style compact > ~/Desktop/system-log.txt` and attach the file.
- **App crashes**: crash reports are in `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports`.
- **Kernel log**: `sudo dmesg > ~/Desktop/kernel-log.txt`.
- **The tablet restarted or switched off by itself**: soon after it is on again, run `sudo sysctl -n machdep.sm8750_last_reset machdep.sm8750_last_panic > ~/Desktop/last-reset.txt` and `sudo sysctl -n machdep.sm8750_last_console > ~/Desktop/last-console.txt` and attach both files: the first says how the last session ended, which three resets the power chip logged last, and what started the tablet when it had been off; the second is the kernel log from before the restart.
- **Charging is slow or does not start**: after unplugging the charger and before a restart, run `ioreg -r -c ErhaiPower -d 1 | grep LastCharge > ~/Desktop/last-charge.txt`, attach the file and name the charger model. It holds the last charge's path, peak power, duration and the profiles the charger offered. When charging through a dock stops midway, attach `sudo dmesg | grep "ErhaiPower: port" > ~/Desktop/port.txt` too: at each change of the power direction it says what came before it.
- **An external display shows nothing**: with the display connected, run `sudo dmesg | grep -E "Sm8750Dp|ErhaiPower: port" > ~/Desktop/display.txt`, attach the file and name the display, the cable, and whether it is connected directly or through a dock.
- **The desktop suddenly returns to the login window**: WindowServer exited; it is not a restart. Attach the `WindowServer` report from `/Library/Logs/DiagnosticReports` with the matching time and the system log for that period.
- **Installation or upgrade errors**: attach the error screen's "Stopped at" and reason, and `EFI/erhai-installer/install.log` from the ESP (see [Opening an issue](INSTALL.en.md#opening-an-issue)); on the computer route, the complete terminal output of `tools/install`. Do not attach backup files.

Remove personal information such as serial numbers, Wi‑Fi network names and account names before attaching. Do not report security problems in public issues; see [security](../SECURITY.en.md).

### How to check the version

- The version of this project: in Terminal, run `ioreg -p IODeviceTree -n chosen -r -l | grep firmware-version`. `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits. The title bar of the menu bar panel has the version too.
- The version of macOS: run `sw_vers`.
- `VERSION` in `/Library/Application Support/onepluspad-2pro-macos/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components.
