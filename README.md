<div align="center">

<img src="res/icon.png" alt="NvDriverKit icon" width="96">

# NvDriverKit
**One-click verified NVIDIA clean installs. Reinstalls the old-school Control Panel and restores all your settings.**

[![CI](https://github.com/elysiummachines/NvDriverKit/actions/workflows/ci.yml/badge.svg)](https://github.com/elysiummachines/NvDriverKit/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/elysiummachines/NvDriverKit?style=flat-square&color=blue&label=release)](https://github.com/elysiummachines/NvDriverKit/releases)
[![Downloads](https://img.shields.io/github/downloads/elysiummachines/NvDriverKit/total?style=flat-square&color=ff0000)](https://github.com/elysiummachines/NvDriverKit/releases)
[![C](https://img.shields.io/badge/C-C11-blue?style=flat-square)](https://en.cppreference.com/w/c/11)
[![Windows](https://img.shields.io/badge/Windows-10%20%7C%2011-0078D6?style=flat-square)](https://www.microsoft.com/windows)
[![Size](https://img.shields.io/badge/Binary-~144%20KB-brightgreen?style=flat-square)](#verification)
[![License](https://img.shields.io/badge/License-MIT-grey.svg?style=flat-square)](LICENSE)
[![Stars](https://img.shields.io/github/stars/elysiummachines/NvDriverKit?style=social)](https://github.com/elysiummachines/NvDriverKit/stargazers)

[Features](#features) • [Getting Started](#getting-started) • [Security Model](#security-model) • [Technical Notes](#technical-notes)

</div>

![NvDriverKit demo](demo.gif)

![NvDriverKit demo2](demo2.gif)

## Overview

NvDriverKit is a plain Win32 C application that automates a full NVIDIA driver
clean install. Click one button and it checks for a newer driver, drives
[NVCleanstall](https://www.techpowerup.com/nvcleanstall/) through a verified
clean-install build, installs it, reinstalls the NVIDIA Control Panel, and puts
every one of your driver settings back.

Modern DCH driver packages no longer ship the Control Panel applet, and a clean
install erases your profiles and DSR factors. NvDriverKit handles both, so a
clean install costs you nothing.

No frameworks, no runtime dependencies, ~144 KB.

## Features

- **One click to install.** Version check, wizard, build, install, post-install and reboot prompt in a single run.
- **Reinstalls the Control Panel** from the Microsoft Store, which DCH driver packages leave out.
- **Restores your settings:** profiles from `MySettings.nip`, plus DSR Factors and Smoothness.
- **Fetch Settings.** A second button saves what the driver is set to now, so the first run has something to restore. No PowerShell prompt needed.
- **Shareable package.** The built installer lands on your Desktop so you can keep or pass it on.
- **Verified, not assumed.** Every checkbox is read back, every hash re-checked, the installed version re-read.
- **Signature and hash pinned.** Authenticode, signer thumbprint and SHA-256, with trust-on-first-use.
- **Silent post-install.** No console window; the script's output is relayed into the app log.
- **Light and dark.** Follows the Windows theme and changes with it while running, or pin either one from the Theme button. Log lines are coloured by level, so a failure is visible without reading.
- **Hardened binary.** ASLR, high-entropy ASLR, DEP, stack protector, statically linked.

## How It Works

```
Preflight
  elevated?                                      else stop
  read installed driver from the display class key
  MySettings.nip present?                        else stop
  NVCleanstall: Authenticode + signer pin + hash pin, staged to ProgramData
  NvPostInstall.ps1: hash pin, staged to ProgramData
  clear any stale %TEMP%\NVCleanstall workspace
  write the tweak manifest to the registry, read it back

Wizard
  page "Select Driver Version To Install"
    read the available version off the best-driver label
    same as installed?   -> "Up to date", close, done
    select "Install best driver for my hardware"
    fallback servers off, background update check on
  page "Select Components To Install"
    click Minimum, verify exactly one box is ticked and it is Display Driver
  page "Installation Tweaks"
    set every checkbox by AutomationId, then read all of them back
  page "Finished"
    Build Package -> save dialog -> wait for the .exe to stop growing

Install
  package is saved to the Desktop, so it can be shared or kept
  hash it, copy to the admin-only run directory, confirm the hashes match
  run THAT copy (never the Desktop one - the Desktop is user-writable)
  delete the staged copy once the installer exits, and sweep any leftovers
  re-read the driver version; it must match what we set out to install

Post-install
  powershell -NoProfile -ExecutionPolicy Bypass -File NvPostInstall.ps1
    1. reinstall the NVIDIA Control Panel from the Microsoft Store
    2. confirm the NVIDIA Display Container service is running
    3. import MySettings.nip
    4. rewrite the DSR Factors / Smoothness bytes, per monitor
  no console window; every line it prints is relayed into the app's log
  write the GPU interrupt priority to the device key, and read it back
  offer a reboot (once, from the app)
```

Nothing is installed unless every check above passed.

## Getting Started

### Prerequisites

- Windows 10 or 11, x64, with an NVIDIA GPU
- Administrator rights
- [NVCleanstall 1.19.0](https://www.techpowerup.com/download/techpowerup-nvcleanstall/)
- `NvPostInstall.ps1`, which ships in this repo and inside the release zip
- [WinLibs GCC](https://winlibs.com/) (UCRT) to build; no Windows SDK required

### Build

```bat
set PATH=C:\winlibs-extract\mingw64\bin;%PATH%
build.bat
```

MinGW-w64; needs `gcc` and `windres` on PATH. Produces `build\NvDriverKit.exe`,
statically linked with no non-system DLL dependencies.

In VS Code, <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>B</kbd> runs the same script.

Alternatively, from an *x64 Native Tools Command Prompt*:

```bat
build-msvc.bat
```

MSVC adds Control Flow Guard, CET shadow stack and `/analyze`, which MinGW
cannot provide. The source is identical.

To redraw the icon (nine sizes, 16 to 256):

```bat
powershell -ExecutionPolicy Bypass -File res\make-icon.ps1
```

### One-Time Setup

**Do this before your first install, while your driver settings are the way you
like them.** The run refuses to start without it, because a clean install erases
everything it restores.

Run `NvDriverKit.exe` as administrator and click **Fetch Settings**. It reads
the driver, saves what it finds, and reports how many settings it captured.
Nothing is installed and nothing about the driver is changed.

This writes `Documents\NvPostInstall\MySettings.nip` and `DsrSettings.json`,
following a relocated Documents folder if you have moved it.

The same thing without the GUI, if you would rather use a prompt:

```powershell
.\NvPostInstall.ps1 -Capture
```

### Usage

Run `build\NvDriverKit.exe` as administrator. The manifest asks for it.

| Flag | Effect |
|---|---|
| *(none)* | Full run |
| `--capture` | Fetches and saves your current settings, the same path the Fetch Settings button takes |
| `--force` | Proceed even when the installed driver is already current (clean reinstall of the same version) |
| `--dry-run` | Drives the wizard and verifies everything, stops at the Finished page without building |
| `--probe` | Launches NVCleanstall and dumps the UIA control tree |
| `--probe-attach` | Dumps an NVCleanstall window that is already open |
| `--probe-back N` | Dumps the current page, then clicks Back and dumps again, N times |
| `--dark` / `--light` | Pins the theme, the same as clicking the Theme button |
| `--theme-auto` | Follows the Windows app theme, which is the default |

Any page step that fails also dumps the live control tree before stopping, so a
broken run leaves behind exactly what is needed to re-map it.

> [!WARNING]
> **Do not start NVCleanstall while another copy is running.** Both instances
> share `%TEMP%\NVCleanstall`, and the second one starting will destroy the
> first one's workspace.

A complete run takes roughly 7 minutes: ~40 s through the wizard, ~2 min to
download and build the package, ~3 min to install, ~20 s for the post-install
script.

### Releasing

Tagging is the whole release process. Pushing a `v*` tag runs
[`release.yml`](.github/workflows/release.yml), which stamps the version into
`res/app.rc`, `src/common.h` and `res/app.manifest`, builds with MinGW-w64,
verifies the binary and publishes a GitHub Release carrying the zip and its
SHA-256:

```bash
git tag -s v1.0.1 -m "NvDriverKit v1.0.1"
git push origin v1.0.1
```

Every push and pull request on `main` runs
[`ci.yml`](.github/workflows/ci.yml), which builds and runs the same binary
checks without publishing anything.

Neither workflow can exercise the driver install: that needs an NVIDIA GPU and
NVCleanstall, so it stays a local `--dry-run`. What CI does guarantee is that
the code still compiles clean, and that the hardening flags, the single
`requireAdministrator` manifest and the absence of MinGW runtime DLLs have not
regressed.

## Configuration

`%ProgramData%\NvDriverKit\config.ini`, written with defaults on first run:

```ini
[paths]
NVCleanstall=F:\Windows\Downloads\NVCleanstall_1.19.0.exe
PostInstallScript=F:\Windows\Downloads\NvPostInstall.ps1

[pins]
nvcleanstall_sha256=...
postinstall_sha256=...

[ui]
Theme=auto
```

`Theme` is `auto`, `light` or `dark`. `auto` follows the Windows app theme and
tracks it live, so switching Windows to dark switches the window with it. The
Theme button cycles the three and writes the choice back here.

## Security Model

- **Elevated, `uiAccess=false`.** We never drive a higher-integrity UI.
- **Signer pin.** NVCleanstall must chain-validate *and* its signer thumbprint
  must equal `67E2A570…42D307B7` (TechPowerUp LLC).
- **Hash pin, trust-on-first-use.** Both inputs are SHA-256'd and recorded in
  `config.ini` on first run. A later mismatch aborts and prints both hashes.
  Clear the `[pins]` entry to accept a deliberate update.
- **No execution from user-writable paths.** Both inputs normally live in
  Downloads, which standard users can write, and an elevated process must
  never execute from there. They are copied into `%ProgramData%\NvDriverKit\bin`,
  whose DACL is reset to SYSTEM + Administrators full control, Users
  read/execute. The DACL of anything we are about to run is walked first
  (including its parent directory) and the run is refused if any other
  principal holds write, delete or WRITE_DAC.
- **Process creation.** `CreateProcessW` with `lpApplicationName` set to an
  absolute, already-verified path. No `system()`, no `ShellExecute`, no PATH
  resolution, so there is no unquoted-path or search-order hijack to exploit.
- **Verify, don't assume.** Every checkbox is read back after being set. The
  installed version is re-read after the install, and the post-install script
  does not run if it doesn't match.
- **Audit log.** Append-only, UTF-16, in `%ProgramData%\NvDriverKit`, with the
  SHA-256 of everything executed.

## Project Structure

```
NvDriverKit/
├── src/
│   ├── common.h          # Interfaces, pins, AutomationIds
│   ├── main.c            # Win32 GUI, worker thread, reboot prompt
│   ├── wizard.c          # Orchestration: wizard, build, install, post-install
│   ├── uia.c             # UI Automation helpers
│   ├── nv.c              # Driver version parsing, tweak manifest, device key
│   ├── sec.c             # Authenticode, hashes, DACLs, staging
│   ├── log.c             # Append-only audit log
│   └── theme.c           # Light/dark palettes, owner-drawn buttons, dark caption
├── res/
│   ├── app.ico           # Nine sizes, 16 to 256
│   ├── app.manifest      # requireAdministrator, uiAccess=false
│   ├── app.rc            # Icon + VERSIONINFO
│   ├── manifest.rc       # Compiled to default-manifest.o, shadows MinGW's
│   └── make-icon.ps1     # Regenerates app.ico reproducibly
├── build.bat             # MinGW-w64
└── build-msvc.bat        # MSVC: adds CFG, CET, /analyze
```

## Why Not Just Run NVCleanstall By Hand

**1. Auto-reboot would skip the post-install script.** The captured config had
`UnattendedReboot: true`. If the NVIDIA installer reboots on its own,
`NvPostInstall.ps1` never runs, the `.nip` never imports and the DSR bytes never
get written. `src/nv.c` forces that field off and this program owns the reboot
decision instead.

**2. The `.nip` precondition is checked before the wipe, not after.** A clean
install erases your driver settings; the script restores them from
`Documents\NvPostInstall\MySettings.nip`. If that file is missing, the run stops
before anything is touched and tells you to click **Fetch Settings** first.

**3. Stale workspace.** NVCleanstall reuses `%TEMP%\NVCleanstall`. A leftover
tree from an earlier session can be picked up mid-build, so it is deleted
first, under a guard that only ever removes a directory of that exact name
directly under `%TEMP%`.

**4. NVCleanstall self-updates.** It checks for new versions on its own, and a
silent bump breaks every automation path. The exe is pinned by signer thumbprint
*and* SHA-256; an unexpected build stops the run instead of being clicked blind.

## Verification

| Checked | Result |
|---|---|
| Compiles, zero warnings at `-Wall -Wextra -Wshadow` | yes |
| Standalone binary | about 144 KB, system DLLs only, no bundled runtime |
| ASLR / high-entropy ASLR / DEP | on (`DllCharacteristics 0x0160`) |
| Control Flow Guard | off (MinGW cannot emit it; use `build-msvc.bat`) |
| Embedded manifest | exactly one, `requireAdministrator`, no `asInvoker` |
| Version math + live registry read | 14/14 assertions, reads 621.01 correctly |
| Signature pin, hash pin, staging, DACL refusal | exercised on a live run |
| "Up to date" short-circuit | correct: 621.01 installed vs 621.01 available |
| All four wizard pages driven and verified | yes, via `--dry-run --force` |
| Build → Desktop → install → script → reboot | completed end to end |
| `nv_set_interrupt_priority` | writes and reads back on the real device |
| Silent script relay + stdin to `Read-Host` | verified against a stand-in script |
| Full run with the silent relay and registry write | completed; no console window, script exit 0, `DevicePriority = 3` |

The size is approximate because it depends on the toolchain. A local build with a different GCC will differ by a
few KB and may pull one more UCRT API set, so `verify-binary.ps1` asserts the properties
that matter rather than an exact byte count.

## Technical Notes

<details>
<summary><b>What the UIA probe established</b></summary>

<br>

NVCleanstall 1.19.0 is a **WPF** app and gives every control a stable
`AutomationId`, so the automation matches on ids rather than labels wherever an
id is known. Three things the screenshots got wrong:

- `BestDriver` is **empty** when the page first appears, because the version
  lookup is still running and the combo reads `Loading...`. Searching its text for
  `-desktop-win` found nothing. The code now polls `BestDriver` for a non-empty
  name, up to 90 s.
- The two page-1 checkbox labels are longer than they look. The real names are
  `"Use fallback servers (slower, bypass Cloudflare content delivery network in
  problem areas)"` and `"Periodically check for driver updates in background
  (without contacting NVIDIA servers)"`. Exact-name matching failed on both;
  they are matched by id now.
- NVCleanstall shows its own update nag (`UpdateAvailableLink`) right on page 1,
  which is why the exe is hash-pinned.

**NVCleanstall does not apply `PreviousTweaks` to the UI.** A `--dry-run` proved
it: every checkbox on the Tweaks page came up *off*, and `UnattendedReboot` came
up *on*. Those are its defaults, not the saved settings. The "Use Previous Settings"
button exists (`UsePrevious`) but would not activate through either Invoke or
the accessibility default action. So writing the registry alone configures
nothing; each control has to be driven directly. The registry write is kept
because NVCleanstall persists it for the next manual run, but it is no longer
the mechanism.

Every checkbox on the Tweaks page has an **AutomationId identical to its key in
`PreviousTweaks`**, which is what makes driving it directly clean.

Component rows are `ListItem` elements wrapping an **unnamed** `CheckBox`. The
label lives on the row, and reads `"Display Driver"`, not `"Display Driver
(required)"` as the UI shows it.

Mapped and confirmed:

| Page | Ids |
|---|---|
| Select Driver Version | `RadioAutodetect`, `BestDriver`, `CurrentDriverVersion`, `DeviceName`, `UseFallbackServers`, `CheckInBackground` |
| Select Components | `ButtonAll`, `ButtonRecommended`, `ButtonMinimum`; rows are ListItems |
| Installation Tweaks | one id per manifest key, plus combos `MSIPolicy`, `MSIPriority`, `NvEncPatchVersions`, and `UsePrevious` |
| Finished | `BuildSFX` ("Build Package"), `RunInstaller`, `ShowInFolder`, `CopyFolder` |
| Every page | `ButtonNext`, `ButtonPrev` |

The driver itself is downloaded during **Build Package**, not earlier: the
component list comes from cached metadata, so `--dry-run` reaches the Finished
page in well under a minute and never pulls the ~800 MB payload. That makes
`--dry-run --force` a cheap way to re-verify the whole wizard path.

</details>

<details>
<summary><b>How the combo boxes are driven, and why the registry write stays</b></summary>

<br>

**The Interrupt Policy/Priority and NVENC combos expose nothing to UI
Automation while they are shut.** Dumping one reads:

```
MSIPriority: type=50003 enabled=yes patterns=none 0 descendant(s)
```

A ComboBox by control type with no patterns and no children: ValuePattern,
SelectionPattern, ExpandCollapse and LegacyIAccessible all come back empty.
For three releases that was read as "nothing can drive this", and the combos
were driven instead by focusing the control and pressing Home and Down.
**That never worked.** The runs that reached the next page were NVCleanstall
selecting an entry by itself, which it does when the driver being packaged has
a patch of its own build number. The first driver to arrive with no exact
match in the list left the box empty, and the wizard refused to move.

The dump was telling the truth about a *closed* combo and nothing more. A
drop-down's entries exist as elements only while the list is down, and they
live in a window of their own that is not part of the wizard. So the combo is
now driven the way a person drives it:

1. Click the control to open the list.
2. Find the process's other visible window and read its `ListItem` children.
3. Select the entry asked for through its own SelectionItem pattern, or click
   it if that is refused.
4. Log the entry by name.

Step 4 is the read-back this page has never had, and it looks like this:

```
[OK]   MSIPriority            entry 3 of 4: "High"
       NvEncPatchVersions     1 of 192 entries are blank and are not counted
[OK]   NvEncPatchVersions     entry 0 of at least 191: "621.40 / GeForce / DCH"
```

That text comes out of the control, so it is what is in the box.

**Blank entries do not count.** The NVENC list opens with a nameless entry
above the real ones, and selecting it is exactly what "no version chosen"
means to NVCleanstall: the first version of this code picked it, reported
success, and was then told to select a patch version. Blanks are dropped
before the index is applied, so entry 0 is the first real entry.

**The NVENC entry has to match the driver, not merely be the newest.** The
list is ordered newest first, and taking the top of it is wrong whenever the
driver being packaged is newer than the newest published patch. Each entry
reads `621.40 / GeForce / DCH`: the build the patch was made for, then what it
is for. A patch is a set of byte offsets into one specific build of
`nvencodeapi64.dll`, so pointed at a different build it does not patch that
build less well, it writes over whatever lies at those offsets.

This was first believed to be why a 621.47 package built here removed the
driver already on the machine and exited with code 0 in 55 seconds. It was
not. The same package built with no patch at all behaved identically, and
setupapi shows those runs never attempted an install of any kind. Matching the
version is still right, for the reason above, but it had nothing to do with
that failure. What did is below, under what happens when an install removes
the driver and stops.

So the entry is searched for by version rather than taken by index, and if the
list has none for this driver the run says which one it does have and leaves
the patch off. Interrupt Priority still takes entry 3, High, by index.

Key presses stay as a fallback for the case where no drop-down window can be
found, since they are no worse than doing nothing, and the three checkable
things around them are logged: that NVCleanstall is the window in front, since
an injected key goes to the focused control of that window and nowhere else;
that the control holding keyboard focus is the one being set, since SetFocus
can report success without focus moving; and that Windows accepted each press.
Enter is never sent, because on a wizard page it can reach the default button
and move the page on.

**No usable version unticks the patch.** That covers both a version that will
not set and a list with nothing built for this driver. Ticking the NVENC patch
without choosing a version makes Next raise a modal instead of advancing, and
the page wait names that dialog rather than sitting on it for the full
download timeout. Rather than lose a staged driver to a dialog, or ship a
package the installer will later unwind, the patch itself comes off and the
run goes on without it. That changes what gets built, so the log says so in as
many words: this driver will install without the encoding session limit patch.

Losing the encoding session limit is a small thing next to a driver that
installs and then removes itself.

**The registry read-back comes from NVCleanstall's own settings.** It rewrites
`PreviousTweaks` from its UI as it shuts down, so that blob is what the wizard
actually had set, and the read has to wait for NVCleanstall to exit. 1.2.1
asked the moment the Finished page appeared, with NVCleanstall still running,
which only read back the manifest this program had written before the run: it
reported a match every time and proved nothing.

Even in the right place that check is one-directional, and the code says so: a
value that differs from the manifest proves the selection missed, while a
value that matches is only consistent with success, because the manifest had
already written that same number before NVCleanstall started. A run that had
to terminate NVCleanstall says so instead of reporting a read-back, because a
terminated process never saved anything to compare against.

The priority is **also** written straight to the GPU's device key after the
install:

```
HKLM\SYSTEM\CurrentControlSet\Enum\PCI\VEN_10DE&DEV_*\<instance>
    \Device Parameters\Interrupt Management\Affinity Policy\DevicePriority
```

The device is found by walking `Enum\PCI` for the instance whose `Service` is
`nvlddmkm`, the value from the manifest is written, and it is read back to
confirm. `0` Undefined, `1` Low, `2` Normal, `3` High. The driver only reads it
at device start, which the reboot covers.

Both halves earn their place. The device-key write is the only part that can be
verified against real hardware, so it stays as the check. Setting it on the
Tweaks page is what makes it last: a device-key write applies to the install
that just ran, while a package built with the setting carries it every time
that package is installed.

</details>

<details>
<summary><b>The tweak manifest</b></summary>

<br>

`g_manifest` in `src/nv.c` is the single source of truth for the Installation
Tweaks page. It is written to
`HKCU\Software\techPowerUp\NVCleanstall\PreviousTweaks` as JSON, then verified
twice: once by reading the registry back, once by reading the UI.

`DisableNvContainer` must stay `false`: `NvPostInstall.ps1` requires the
`NVDisplay.ContainerLocalSystem` service, and the NVIDIA Control Panel will not
open without it.

</details>

<details>
<summary><b>When NVCleanstall updates</b></summary>

<br>

The hash pin will stop the run. Then:

1. `NvDriverKit.exe --probe` and read the dump in the log.
2. Update `NVCS_WINDOW_TITLE` and any changed control names in `src/common.h`
   and `src/nv.c`.
3. Clear the `[pins]` entry for `nvcleanstall_sha256`.
4. `--dry-run` to confirm every page and checkbox still resolves.

</details>

**The installer asks before it installs, and something has to answer.**
NVCleanstall's package opens a plain Yes/No box titled after the driver:

```
NVIDIA 621.47 Drivers (Modded by NVCleanstall)
Do you want to install the NVIDIA 621.47 graphics drivers?
                                            [ Yes ]  [ No ]
```

Until version 1.2.2 this program pressed nothing. It launched the package and
waited an hour for a process that was sitting on that box. Every install the
tool had ever completed was finished by whoever happened to be at the machine,
which is not automation. The tell is CPU time: a blocked installer had used
0.046 seconds of it after eight minutes, where a real one burns tens of seconds
in its first minute.

Only that box is answered. A Yes button is not by itself a reason to press
anything, since "restart your computer now?" has one too, so the dialog has to
belong to the installer process, carry an enabled Yes, and be asking about
installing. Anything else is named in the log, with its text, and left alone.
Not every package asks: the 621.40 build goes straight to work, so the wait for
the box gives up after five minutes rather than failing the run.

**An install that removes the driver and then stops.** This is the failure
mode that cost an afternoon on 8 Dec 2026, and the logs are unambiguous once
read. Every driver install writes a `Device Install` section to
`C:WindowsINFsetupapi.dev.log` carrying the version. That day:

```
14:47:53  uninstall  621.40 removed     then nothing
16:05:47  uninstall  621.40 removed     then nothing
17:37:46  uninstall  621.40 removed     then nothing
19:57:11  uninstall  621.40 removed
19:58:41  install    621.47             27 seconds, clean
```

The first three were not failed installs. The installer tore the old driver
down, disabled `nvlddmkm` and the Display Container service, and exited two to
five seconds later without ever attempting to install anything. The exit code
was 0 each time.

Ruled out by those logs: the NVENC patch (two of the three had none), the
confirmation box (answered about eight seconds in on the first run, which
still quit), a pending reboot (the machine did not restart between 05:28 and
20:00, and the run that worked was inside that same uptime), and locked files
alone (the run that worked had exactly as many as one that did not).

What is left is state accumulated over repeated driver installs, which is
what DDU exists to clear. The three teardowns did that job slowly and by
accident, and the fourth attempt then installed first time. So when a run
ends with no driver, it says so, names any program holding driver files open,
and puts the last working driver back by itself.

**The "tampered package" warning is normal.** Every install from an
NVCleanstall package logs this, including the ones that work:

```
!!! sig: Failed to verify file '_nvngx.dll' against catalog 'NV_DISP.CAT'
!!! sig: Driver package appears to be tampered. Filename = nv_dispi.inf
!   sig: Driver package appears to be tampered, but user wants to install it anyway.
```

Repacking the driver leaves `_nvngx.dll` no longer matching NVIDIA's catalog
hash. It is alarming to read and it is not a fault. It is not a reason to
suspect a package that otherwise installed cleanly.

## Known Limits

- The automation is validated against **NVCleanstall 1.19.0** only.
- Combo boxes (Interrupt Priority, NVENC patch target) expose no UI Automation
  pattern while closed, so they are set by opening the drop-down with a mouse
  click and selecting the entry inside it, which does report back by name.
  Interrupt Policy is left at its default.
- **The NVENC patch is skipped on a driver it was not built for.** TechPowerUp
  publishes one patch per driver build and lags the driver by days or weeks, so
  a freshly released driver usually has none. The patch rewrites byte offsets in
  one specific build of `nvencodeapi64.dll`; applied to another build it writes
  over whatever lies at those offsets. When there is no matching patch the run
  unticks it, says so in the log, and builds a package without the encoding
  session limit lifted.
- **An install can remove the old driver and then stop without installing.**
  It is leftover state from earlier installs rather than anything wrong with
  the package, and the fix is DDU. The run warns, names the programs holding
  driver files open, and puts the last working driver back by itself. See the
  section above for what the logs showed.
- Secure Boot is fine. The re-signed package installs via NVCleanstall's own
  root certificate. **Do not enable Memory Integrity (HVCI)**; a patched,
  re-signed driver package will not load with it on.

## License

MIT. See [LICENSE](LICENSE).
