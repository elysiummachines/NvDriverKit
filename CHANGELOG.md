# Changelog

All notable changes to this project will be documented in this file.

## [1.2.2] - 2026-12-08

- The driver installer's confirmation box is answered, so an unattended run no longer sits on it and times out having installed nothing
- An install that leaves no driver behind is recovered from the last verified package, hash-checked and staged to the admin-only directory; the run is still reported as failed
- A run that ends with no driver points at DDU, and any program holding NVIDIA driver files open is named before the install starts
- The NVENC patch target is the newest entry the list offers, preferring GeForce DCH, since published patches lag the driver by days or weeks
- Interrupt Priority and the NVENC patch target are set by opening the drop-down instead of by key presses, and the entry that was chosen is logged by name
- The missing-driver diagnostic reads ClassGUID as well as Class, and reports what is actually true of the machine instead of one line that was true and useless
- A running install reports its elapsed time every minute, and one blocked on a dialog names that dialog
- Combo selections are read back from NVCleanstall's own settings after it exits, with its blank first entry not counted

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
