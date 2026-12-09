# Changelog

All notable changes to this project will be documented in this file.

## [1.2.2] - 2026-12-08

- A run that ends with no driver says what the logs say: an installer that removes the old driver and then stops without installing is leftover state from earlier installs, not a bad package, and the fix is DDU in safe mode followed by installing the built package by hand
- Programs known to hold NVIDIA driver files open are named before the install starts. On 8 Dec 2026 setupapi listed SignalRGB, Discord and MSI Afterburner holding driver DLLs through the teardowns, each leaving files that survive until a reboot. It warns and does not block, since whether closing Discord is worth it is not this program's call
- The missing-driver diagnostic reads ClassGUID as well as Class. Windows leaves Class empty on modern device keys, so the check that was meant to say whether the card was still on the bus reported no NVIDIA adapter at all while Device Manager showed the card sitting at code 28
- The driver installer's confirmation box is answered. NVCleanstall's package opens with a Yes/No asking whether to install the driver, and this program never pressed anything: every install it has completed was finished by a person who happened to be watching. Left alone the installer waits, burning 0.046 seconds of CPU across a full hour, while the run is recorded as a timeout against a process that was never asked to start. Only that box is answered. A Yes button is not on its own a reason to press it, so the dialog has to belong to the installer and has to be asking about installing; anything else is named in the log and left for a person
- A running install reports its elapsed time every minute, and an install blocked on a dialog says which dialog, instead of counting down an hour in silence
- The fallback installer goes through the same path, so a recovery cannot stall on the prompt that stalled the install it was recovering from
- An install that fails and leaves no driver behind is recovered automatically: the last package this program watched install and verified is hash-checked, staged to the admin-only directory and run. The run is still reported as failed, because it was, but the machine ends with a working GPU instead of a basic display adapter. The package that worked is recorded in `[recovery]` in config.ini as it installs
- The NVENC patch is only applied when the list holds one built for the driver being packaged. A patch is a set of byte offsets into one specific build of nvencodeapi64.dll, so the newest patch on offer is the right one only when its version matches; aimed at another build it writes over whatever happens to sit at those offsets
- When no matching patch exists the patch is unticked and the run carries on without it, with the driver version named in the log. TechPowerUp publishes a patch per driver build, days or weeks behind the driver itself, so a new driver routinely has none
- Among patches for the right driver the GeForce DCH one is taken, since the list holds an entry per card family and per driver model and this program packages the GeForce DCH driver. Another kind for the right driver is used only if that one is absent, and the log says so
- A post-install check that cannot read a driver version now says what is actually true of the machine: whether the card is still on the PCI bus, what state the nvlddmkm service was left in, and where the built package is so it can be run again. It used to log one line that was true and useless
- The Interrupt Priority and NVENC patch combos are set by opening the drop-down and selecting the entry inside it, instead of by key presses. Their entries exist as elements only while the list is down, which is why the controls looked undriveable
- The entry that was chosen is logged by name, so the NVENC patch target can be read back for the first time
- Blank entries are not counted when picking by index. The NVENC list opens with a nameless entry above the real ones, and selecting it is exactly what "no version chosen" means to NVCleanstall
- The read-back compares NVCleanstall's saved settings against the entry that was actually selected rather than against the manifest. NVCleanstall counts that blank entry, so the two numbering schemes differ by one and a working run was being reported as a failure
- Key presses are now only a fallback for when no drop-down window can be found. Enter is never sent, because on a wizard page it can reach the default button and move the page on
- A driver with no patch of its own build number no longer stops the run. NVCleanstall selects a matching entry by itself when there is one, which hid the fact that the key presses never moved these combos at all
- If no patch version can be chosen, the NVENC patch is unticked and the run carries on, with the log saying the driver will install without the encoding session limit patch
- NVCleanstall is brought to the front before any input is sent, because a synthesised click or key press goes to the window in front and nowhere else
- The control that actually holds keyboard focus is checked against the one being set, so a press aimed at the wrong control is reported rather than assumed to have worked
- Input that Windows refuses is logged instead of swallowed, which previously looked identical to a control that ignored it
- The combo read-back waits for NVCleanstall to exit before reading its settings. It used to ask the moment the Finished page appeared, which read back the manifest this program had written before the run and reported a match whatever the wizard had set
- A run that had to terminate NVCleanstall says the combo selections cannot be read back, rather than reporting a match against a file it never wrote

## [1.2.1] - 2026-11-29

- NVCleanstall is located by searching rather than from a path compiled into the binary: beside the exe, one folder up, then the real Downloads folder wherever it has been relocated to
- A configured path that no longer resolves is replaced by that search and written back, so an install whose drive letters changed repairs itself on the next launch
- A failed lookup lists every location that was checked instead of naming a single path
- Physical input is blocked while a wizard page is being driven, so a stray keystroke cannot knock the automation off-script mid-sequence; it is released for the download, build and install waits
- Long waits report that they are still alive every 30 seconds, and name the page the wizard appears to be on when it is not the expected one
- Cancel asks for confirmation during a run and defaults to No, so a stray Enter cannot abandon a driver install
- NVCleanstall is launched into a job tied to this process, so quitting mid-run no longer leaves it running and holding its own staged copy open, which made the next run fail to start
- A staging failure caused by a file still in use now says so and names the path, instead of printing a bare error number
- The driver installer is deliberately left outside that job, so closing the app during an install cannot kill a part-finished driver
- The NVENC patch target version is now chosen instead of left empty: the version list is moved to its first entry, which is the newest build NVCleanstall offers for the driver being packaged
- A page wait that is blocked behind an NVCleanstall dialog names that dialog and stops, rather than waiting out the full timeout against a wizard that never started. This was the stall that followed the NVENC patch being ticked with no version selected
- Interrupt Priority is set to High on the tweak page, so it is built into the driver package. It was previously only written to the device key after the install, which the next driver package reverted
- Combo selections are read back from NVCleanstall's own saved settings once the wizard moves on, so a selection that failed to land is reported rather than assumed

## [1.2.0] - 2026-11-08

- Dark mode, covering the title bar, the window, the buttons, the status line and the log
- A Theme button cycles Auto, Light and Dark; Auto follows the Windows setting and changes with it while the app is open
- The choice is remembered in `[ui] Theme` in `config.ini`
- `--dark`, `--light` and `--theme-auto` set it from the command line
- Log lines are coloured by level: steps, successes, warnings and failures are now distinguishable at a glance
- The log moved from a plain edit to a rich edit, and its text cap was raised so a long run cannot lose its tail
- Buttons are owner-drawn in both themes, with hover, pressed, focus and disabled states
- Minimum window width is 780, wide enough for the status line beside the new button

## [1.1.1] - 2026-10-30

- `verify-binary.ps1` rejects an unknown parameter instead of silently checking the default binary
- README binary size figures match the released build

## [1.1.0] - 2026-10-31

- Fetch Settings button saves your current driver settings without opening a PowerShell prompt
- The app reports how many settings were captured, read back from the saved file rather than from the script output
- `--capture` runs the same path unattended
- The preflight message for missing settings points at the button instead of a PowerShell command
- Release builds stamp the window title and the manifest identity as well as the file properties
- The repository carries the version being prepared, so a plain local build shows the right number

## [1.0.1] - 2026-10-30

- NvPostInstall.ps1 is tracked in the repo and ships inside the release zip
- Post-install script defaults to the copy beside the exe instead of a fixed F: path
- Release notes are generated from this changelog at tag time
- README header icon matches the application icon
- README binary figures describe the released build rather than a local one

## [1.0.0] - 2026-10-30

- Initial release
- Drives NVCleanstall 1.19.0 through all four wizard pages via UI Automation
- Builds a clean-install package, verifies it, and installs the driver
- Reinstalls the NVIDIA Control Panel from the Microsoft Store
- Restores saved driver profiles and DSR Factors / Smoothness
- Signature and SHA-256 pinning on both inputs, staged to a hardened ProgramData directory
- ASLR, high-entropy ASLR and DEP enabled, with a single requireAdministrator manifest
- GitHub Actions CI and a tag-driven release pipeline
