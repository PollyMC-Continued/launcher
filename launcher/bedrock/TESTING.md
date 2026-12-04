# Bedrock Edition — manual test checklist (Phase 1, Steps A–E)

This is the required manual test checklist for Bedrock Edition support (the code paths that
cannot be verified without real Windows/Linux machines, game ownership and network access).
Every item marked **[U]** is a *defensively implemented but unverified* item: the Phase 0
verification report proved the surrounding design, but the exact behavior could not be
checked from the development environment. Verify before shipping; if an item fails, the
launcher must surface a clear error (never a wrong download or a silent wrong behavior).

> Re-applied crash fix + the three 2026-12 features (every version, every distro,
> skin/cape sync). Verification states below were re-checked live on 2026-12-03/04.

## 0. Build

- [ ] Windows: builds with MSVC (C++/WinRT headers, `winrt/Windows.Management.Deployment.h`).
      `GdkPackageInstaller.cpp` needs the Microsoft.Windows.CppWinRT headers — the
      `runtimeobject.lib` link pragma is already in the file. Verify the launcher's Windows
      build chain actually ships them (vcpkg/CI); if the toolchain is MinGW-only this file
      must be revisited (C++/WinRT headers require MSVC).
- [ ] Linux: builds clean; the whole `launcher/bedrock/` tree compiles (nothing there is
      Windows-only — the WinRT/COM code is behind `Q_OS_WIN`).
- [ ] macOS: builds; launching a Bedrock instance fails with the "no backend on this
      platform" message (expected — decision 6: no macOS support).
      2026-12-04 fix: the first macOS CI attempt failed compiling `BedrockLaunchSteps.cpp`
      (the skin-pack helper `writeSkinPackJson()` used `Q_OS_WIN`/`Q_OS_LINUX`-guarded
      constants outside the guard); its body now sits behind the same guard with a
      compile-only stub on macOS, and every bedrock source now passes a per-platform
      (Win/Linux/mac) preprocessor scenario check (brace balance, guarded-symbol use,
      Windows-only tokens off Windows). Re-run the CI to confirm.
      2026-12-04 fix #2: the second CI round (Arch + macOS, Qt 6.11) failed on
      `BedrockLaunchSteps.cpp` line 288 — `qBound<qint64>(0, value, 100)` mixes int
      literals with a qint64 value and Qt 6.11's new mixed-type qBound overloads make
      that ambiguous. All three arguments are qint64 now (exact match for the primary
      overload on every Qt; verified against both the Qt 6.11 four-overload set and
      the legacy single-overload set). Re-run the CI to confirm.
      2026-12-04 fix #3: the first live run showed the progress fix flooding the log
      with `Requesting http://assets1.xboxlive.com/.../MinecraftUWP...msixvc: 0% (4.5 MiB
      of 1.94 GiB)` — one full-URL line per 2 s, ~450 lines for one game package.
      NetRequest's own status ("Requesting <url>") is copied by ConcurrentTask into every
      per-chunk TaskStepProgress and was being adopted as the byte-line label; it is
      never adopted now (`isNetActionStatus()`), so the enclosing task's status labels
      the line ("Downloading the Bedrock 1.26.65.1 game package: 34% (660 of 1930 MiB)"),
      byte lines are limited to one per 5 s (was 2 s), and identical consecutive lines
      (a stalled transfer) and identical repeated statuses are dropped. **[U]** the
      game-package and engine downloads show friendly labeled lines at a readable
      cadence and no line ever carries a raw URL; a stalled download stays silent.

## 0.5. Headless self-test (CI)

- [x] **`pollymc --bedrock-selftest` runs the whole Bedrock Linux backend pipeline without a
      GUI and exits with a code** — 0 (every step passed), 1 (a step failed) or 2 (the overall
      timeout hit). It loads the version list, ensures the pinned licensing client (download,
      SHA-256 check, unpack, `ldd` library check, `--version`/`--help` probe), ensures the
      pinned GDK-Proton engine stack (umu, engine, GDK DLLs, CA bundle, online-login payload)
      and - unless `--bedrock-skip-package` - stages the game package of the newest Release
      `.msixvc` version (or `--bedrock-version <id>`) into a throwaway instance and
      hash-verifies it. A staged (not extracted) package is the *expected* outcome on a
      runner without an Xbox account: extraction needs the licensing client's signed-in
      account. The game itself never starts (no display, no Vulkan 1.3 driver on a runner).
- [x] `.github/workflows/bedrock-test.yml` runs it on `ubuntu-24.04` with
      `QT_QPA_PLATFORM=offscreen` (build, then `./build/pollymc --bedrock-selftest
      --dir "$RUNNER_TEMP/pollymc-data"`); on failures the launcher's log file is uploaded.
      Re-run it on any change under `launcher/bedrock/`; it is also triggerable by hand
      (workflow_dispatch) with the version, the package skip and the timeout as inputs.
- [ ] Verify the "stays staged" console line is **informational now** (`I:`, not `W:`), and
      that the first launch on a fresh data dir: sets the licensing client up, stages the
      package, extracts it in the **same** launch (marker `extracted=true`), and then starts
      the game - the earlier behavior (staged again on every launch until the *second*
      launch, with the licensing client downloaded only after the ensure step) is what the
      `BedrockEnsureGameStep::runInstall` sequencing fix removed.
- [ ] Verify an instance with a configured **"Xodus executable"** (instance Settings page,
      `BedrockXodusPath`) extracts with that binary on install/update too (the install task
      now carries the override; before, the override was ignored outside the launch step and
      the package stayed staged forever even with a valid local `xodus-cli`).

## 1. Java regression (rule 5: shared-code changes need explicit verification)

- [ ] Create, launch, update, copy, export, group, shortcut a **Java** instance; the shared
      changes (InstanceList, LaunchController, LaunchTask, InstancePageProvider,
      NewInstanceDialog, MainWindow, InstanceWindow, CreateShortcutDialog) must not change
      Java behavior:
  - [ ] Java launch still shows account selection, online/offline, server status steps.
  - [ ] `LaunchTask::instance()` still returns the MinecraftInstance for Java launches
        (it is a `dynamic_cast` now).
  - [ ] The New Instance dialog's Java pages (Custom / Import / Modrinth / CurseForge /
        ATLauncher / FTB / Technic) work unchanged; the Minecraft Edition switch defaults
        to Java.
  - [ ] Resource import into a Java instance still works; into a Bedrock instance it now
        says "only into a Minecraft (Java) instance".
- [ ] `instance.cfg` of old Java instances still loads (the `OneSix` branch of
      `InstanceList::loadInstance` is untouched).

## 2. Windows — GDK pipeline (current versions, .msixvc)

Prerequisites: Windows 10/11, a Microsoft account that owns *Minecraft for Windows* (or
Game Pass), Windows Gaming Services installed.

- [ ] Create a Bedrock instance with a current release (e.g. 1.26.x) with "Download the
      game files on creation" checked: the package downloads with progress, the SHA-256
      is verified (checksum validator + final file check), the file lands in
      `<dataRoot>/bedrock/packages/<versionId>/`.
- [ ] First launch / creation install: Windows shows the entitled install
      (AddPackageAsync); verify the install succeeds on an owning account and produces
      the package under the WindowsApps/XboxGames layout.
- [ ] **[U]** AddPackageAsync with a locally downloaded .msixvc: confirm Windows accepts
      the file without a Store-initiated download (BedrockLauncher does the same, but
      verify on a clean machine without a prior Store install of the game).
- [ ] **[U]** Behavior on an account that does **not** own the game: expect a deployment
      error; verify the launcher surfaces the HRESULT and Windows' own error text
      (nothing silently proceeds).
- [ ] Version-switch warning: install version A, then point the instance (or a second
      instance) at version B and launch: the dialog "Replace the installed Bedrock game?"
      must appear, No aborts the install with a clear message, Yes installs B.
- [ ] AUMID activation: the launch log shows the package full name, the AUMID
      (`<family>!<appId>` read from the installed AppxManifest.xml) and the activated PID;
      the game opens.
- [ ] **Crash fix (GUI-thread dialog)**: launch an instance whose first data redirection
      adopts existing game data - the "Move the Bedrock game data into this instance?"
      dialog must appear and the launcher must not crash. The dialog runs inside
      `BedrockWindowsLaunchStep::launchBlocking()` on a QtConcurrent worker thread, so
      `redirectGameData()` asks through `askYesNoOnGuiThread()` (a direct
      `QMessageBox::question()` there crashed the launcher). Also answer with No: the
      launch continues with shared data, logged, no crash. **[U]** the BlockingQueuedConnection
      marshal (Qt 6 functor overload of `QMetaObject::invokeMethod`) on every Windows
      build; a deadlock would show as the launch hanging while the dialog is up.
- [ ] **Startup watch**: with Gaming Services broken (or the package sabotaged for the
      test), activation "succeeds" but the game dies within seconds - the launch must FAIL
      with "The activated Bedrock game did not survive the startup watch" plus the exit code
      (hex + decimal) and a likely cause (`GdkPackageInstaller::watchActivatedProcess`, a
      ~10 s watch). A healthy launch must NOT be failed by the watch (a game still loading
      after 10 s is normal). **[U]** exit-code → cause table vs. real failures.
- [ ] Entitlement error text: with a non-owning (or offline/local Windows) account, the
      install fails with "Windows refused to install ... The GDK install is an entitled
      deployment ..." - the message must state that ownership + one online sign-in is
      required and that nothing is bypassed.
- [ ] **[U]** Data redirection: with "Keep this instance's game data separate" on:
      `%APPDATA%\Minecraft Bedrock` becomes a junction to the instance's `gamedata`
      folder; worlds/packs written by the game land in the instance; a second instance
      gets its own empty data on its launch (the junction is re-pointed). Verify:
      the junction survives a game restart; the adoption dialog on first redirect;
      the `.pre-instance` backup when the game recreates its folder after a version
      switch. **Back up the user's worlds before this test.**
- [ ] With the setting off: the game's default data folder is used and a log line says so.
- [ ] Optional helper: point "GDK launch helper DLL" at BedrockLauncher's
      `gamelaunchhelper.dll`: on the next launch it is copied next to the installed game
      and the exact version stays pinned (no auto-update). **[U]** verify the DLL placement
      path (`<installLocation>/gamelaunchhelper.dll`) matches a real BedrockLauncher
      deployment.
- [ ] Version marker: `<instance>/game/.bedrock_install` records version/packaging/sha256;
      relaunching skips the install when the installed package matches.

## 3. Windows — legacy UWP pipeline (versions ≤ 1.21.120.20, .appx)

Prerequisites: developer mode enabled (Settings → For developers).

Boundary (re-verified against the Metadata database on 2026-12-03): preview 1.21.120.20 is
the last `.Appx` package, 1.21.120.21 the first `.msixvc` one; release 1.21.120.4 was already
`.msixvc`. The boundary constant (`BedrockVersion::legacyUwpBoundaryVersion()`) is only a
FALLBACK for versions whose sources provide no file name/URL - extension-based
classification always wins.

- [ ] Pick an old version: the fe3 SOAP chain runs (GetConfig → GetCookie → SyncUpdates →
      GetExtendedUpdateInfo2); the download URL resolves and downloads; the SHA-256 from
      the Metadata database is verified.
- [ ] **[U]** The SOAP envelope bodies were written from the MS-WUSP shapes, not
      byte-compared with BedrockLauncher's StoreNetwork.cs — compare them once against
      the GPL-3 source (the parsing is lenient on namespaces; a drift must show up as a
      clear error, not a wrong download).
- [ ] **[U]** Versions that only the Rayth mirror knows (no Metadata file name, no GdkLinks
      URL) get the boundary-based packaging fallback in the load task (≤ 1.21.120.20 →
      .appx, newer → .msixvc): pick such a version and verify it appears in the list, is
      selectable and routes to the right pipeline instead of failing with "packaging
      unknown". A source-provided extension must always win over the fallback.
- [ ] The package extracts into `<instance>/game`, `AppxSignature.p7x` is deleted, the
      folder registers in developer mode at **launch** time (manifest at its final
      location), the game activates through the `minecraft:` protocol.
- [ ] Dependency failure fallback: on a machine missing the framework packages, the
      manifest is rewritten without `<PackageDependency>` entries (original kept as
      `AppxManifest-original.xml`) and the registration retried once.
- [ ] Data redirection for the legacy pipeline links the package family's LocalState
      (`%LOCALAPPDATA%\Packages\<family>\LocalState`); **[U]** verify the family name
      resolution (AUMID split, fallback `Name_PublisherId` from the full name).

## 4. Linux — experimental GDK-Proton backend

Prerequisites: Vulkan 1.3-class driver (RADV 26.1+ / NVIDIA 595+), internet, a Microsoft
account that owns the game, `tar` and `vulkaninfo` available.

- [ ] First launch of a GDK-era version: the setup task downloads, hash-verifies and
      unpacks, in order: the umu zipapp, the WineGDK engine archive, the GDK dependency
      DLLs, the CA bundle, the OpenSSL XCurl set, the Xodus client. All land under
      `<dataRoot>/bedrock/`. A mismatched hash aborts with "refused to install" and
      nothing unverified stays.
- [ ] **[U]** The SHA-256 pins were **re-verified live on 2026-12-03** and all still match
      upstream; keep re-verifying them on every release review (BedrockArtifacts.h):
        - umu 1.4.3 zipapp `3f8fdc03...a33bb` and its `umu-run` entry point
          `577181db...870e`: downloaded and hashed.
        - GDK dependency DLLs `libHttpClient.GDK.dll` `718f0c68...b9e24` and `XCurl.dll`
          `28443194...f7161f`: downloaded and hashed.
        - OpenSSL XCurl set rev `504bb166e4e7` (`504bb166...9523f`): downloaded and hashed.
        - Xodus rev `64d39eb87a56-p11` (`adb23afb...d853a`): downloaded and hashed.
        - BedrockLauncher 2026.10.19.270 helper zip (`d23a5e77...66097`): downloaded,
          hashed, and the inner `native/gamelaunchhelper/gamelaunchhelper.dll` confirmed.
        - WineGDK engine rev `wow64-archs-native22` (`46927aa8...cb3ed`): verified against
          BOTH the upstream published `.sha256` sidecar and the BedrockOnLinux master
          `bol/config.py` pin (the 862 MB archive itself was not re-downloaded). Both
          sources agree; the pinned release tag still exists upstream.
      The resolution walks every GitHub releases page (`BedrockArtifactTask`), which matters:
      the pinned engine/xodus releases now sit several pages below the newest ones.
- [ ] The licensing client needs a one-time login outside the launcher (its own HOME is
      `<dataRoot>/bedrock/xodus-home`): run `xodus-cli login` there once; the game data
      (`{xodus} run {game_dir} {wrapper}`) then extracts/decrypts into the instance's `game` folder.
- [ ] The per-instance prefix `proton-prefix` is created; the game runs through umu-run
      with PROTONPATH/WINEPREFIX set; the console shows the game's own output (LoggedProcess).
- [ ] **[U]** The umu environment as implemented sets PROTONPATH, WINEPREFIX,
      PROTON_VERB=run, GAMEID=0, STORE=none, UMU_FOLDERS_PATH and HOME (xodus-home).
      Compare once with BedrockOnLinux's `bol/prefix.py` (`proton_umu_cmd`: upstream also
      sets `PROTON_USE_WOW64=1` for the wow64 WineGDK engine) and `bol/launch.py`: the
      upstream recipe also sets Windows App Runtime bootstrap overrides
      (MICROSOFT_WINDOWSAPPRUNTIME_BOOTSTRAP_*) and DLL overrides whose exact values
      were not pinned in Phase 0 — add them here if the game fails to start.
- [x] WineGDK token registry: **RESOLVED 2026-12-03** against BedrockOnLinux master
      `bol/auth.py` (`wine_reg_set_refresh_token`): the engine reads
      `HKLM\Software\Wine\WineGDK` value `RefreshToken` (REG_SZ), written to the
      **machine** hive. The launcher previously wrote `HKCU\` (wrong hive, never seen by
      the game); it now writes `HKLM\` via `umu-run reg add`. **[U]** only the runtime
      behavior (that `reg add HKLM` succeeds in the per-instance prefix without elevated
      rights) remains device-verified.
- [x] Vulkan check parsing bug, fixed **2026-12-04** (field report, 10.2.0, release
      1.26.65.1): a machine with a working Vulkan 1.3 driver still logged "vulkaninfo
      did not report a usable Vulkan API version; the game may fail to start.". Root
      cause: `vulkaninfo --summary` prints the device line as `apiVersion        = 1.3.290`
      and the pattern `apiVersion[\s:]*([0-9]+)\.([0-9]+)` skipped everything but `=`,
      so it could never match (the check read like a failure on every driver). Now
      both the `=`-separated plain form and the old packed SDK form
      (`apiVersion = 4202742 (1.2.189)`) parse; if vulkaninfo exits non-zero with
      nothing parsed, it is retried once without `--summary` (old builds don't know
      it) and the warning quotes the stderr reason / exit code; the "Vulkan Instance
      Version" line is deliberately not read — the *device* is what must be 1.3-class.
      **[U]** on a 1.3 machine the line must read "Vulkan 1.3.x found: the D3D12
      renderer can run."; on llvmpipe-only the launch must still fail with the
      RADV/NVIDIA recommendation; a missing `vulkaninfo` stays a warning, not a stop.
- [x] Backend download progress in the launch log, fixed **2026-12-04** (same field
      report: "Executing task 1 out of 2" was the only line while ~1 GB downloaded
      silently). Root cause, twofold: the setup's nested layers (the engine sequence
      with six artifact tasks, each with its own NetJob) never reached the log — only
      the top container's status was connected — and NetJob's own
      "Executing 1 task(s) (0 out of 1 are done)" even overwrote each artifact's
      "Downloading ..." status text (`BedrockArtifactTask`/`BedrockInstallTask` no
      longer forward it). `BedrockTaskProgressLogger` now flattens the stream into
      the launch log: every status text, at most one
      "<label>: 34% (120.4 of 354.6 MiB)" byte line per 2 s, one
      "<stage>: done" line per finished step; container counters ("Executing task
      1 of 6") and unlabeled net-action duplicates stay off the log; the same fix
      covers the game-package download ("Downloading the Bedrock X game package:
      ..."). **[U]** the log shows umu zipapp, WineGDK engine, both GDK DLLs, the CA
      bundle, the OpenSSL XCurl set and the Xodus client each with download progress
      and "Unpacking ...: done" on first launch, and a relaunch with the backend
      already present logs none of them (no spam from cached artifacts).
- [ ] Aborting a launch kills the game process; closing the console window while the
      game runs asks (same as Java behavior through the shared LaunchController path).
- [ ] Legacy UWP versions must fail pre-flight ("Windows-only") before anything downloads.
- [ ] Restart after everything is installed: no network is used for the engine/prefix
      (the game itself still needs internet per start — state as known limit).
- [x] **Field report 2026-12-04 (PollyMC-Continued 10.2.0, release 1.26.65.1)**: the
      licensing client `xodus-cli` died with `error while loading shared libraries:
      libwebkit2gtk-4.1.so.0: cannot open shared object file`, exit code 127 — the
      machine lacks the webkit2gtk 4.1 system library. Confirmed the game output
      lines reach the launcher log through LoggedProcess. Design bug found and fixed:
      exit 127 was reported as "finished (exit code 127)" and the step SUCCEEDED;
      nothing bypassed or downloaded anything wrong — the failure was only mislabeled.
- [ ] **[U]** webkit2gtk dependency handling (2026-12-04 fix): the Linux pre-flight now
      prints an informational line (the licensing client needs the system webkit2gtk
      4.1 library; Debian/Ubuntu `libwebkit2gtk-4.1-0`, Fedora `webkit2gtk4.1`, Arch
      `webkit2gtk-4.1`, openSUSE `libwebkit2gtk-4_1-0`, Alpine `webkit2gtk-4.1`, Void
      `webkit2gtk`, Gentoo `net-libs/webkit-gtk`, NixOS nix-ld/FHS) before the engine
      download. Verify the line appears in the pre-flight block on each distro and
      that the package names still match the distros' repos (verified live 2026-12-04
      against Debian/Fedora/Arch/openSUSE/Alpine package pages).
- [ ] **[U]** The ldd pre-check in `BedrockLinuxLaunchStep::startGameProcess()`: on a
      machine without webkit2gtk 4.1 the launch must fail BEFORE the game process
      starts, listing the exact unresolved libraries (e.g. `libwebkit2gtk-4.1.so.0,
      libjavascriptcoregtk-4.1.so.0`) and the per-distro install commands; on a
      machine with everything installed, `ldd` resolves and the launch proceeds. A
      missing `ldd` (rare) must silently skip the check, not block the launch.
- [ ] **[U]** Early-exit failure handling: a game process that exits non-zero within
      ~10 s of starting now fails the step with a diagnosis — 127 names the loader
      error and quotes the game's last output line (captured from LoggedProcess),
      126 names permissions/interpreter problems, other codes point at the log lines
      and the `xodus-cli login` state; a zero exit, or a longer play session ending
      in any code, still ends normally ("finished"). Verify both directions on a real
      machine: missing library → failure; quit after playing → success.
- [x] Missing `<WINE>` argument of the licensing client's `run`, fixed **2026-12-04**
      (field report, 10.2.0, release 1.26.65.1): the game process died before it started
      with `error: the following required arguments were not provided: <WINE>` /
      `Usage: xodus-cli run <SOURCE> <WINE>` (exit code 2). Root cause: the default
      launch command was `{xodus} run {game_dir}`, but the pinned `xodus-cli run` takes
      TWO positional arguments — the game directory (the encrypted package) and the
      command it execs the decrypted game through. That second argument is a small
      wrapper (the launcher's was never written), mirroring BedrockOnLinux's
      `bol/xodus.py: wrap_encrypted_launch`: `xodus-cli` decrypts the game executable
      into anonymous memory, publishes it through `WINE_DLL_FILE_MAP` (descriptor
      numbers, which mean nothing inside the Steam Linux Runtime container — Wine there
      died with "sendmsg: Bad file descriptor") and execs the wrapper with the NT name
      of the decrypted executable. `BedrockLinuxLaunchStep::writeLaunchWrapper()` now
      writes `xodus-launch-wrapper.sh` (POSIX sh, rewritten on every launch, under
      `<dataRoot>/bedrock/run/`): it copies every mapped descriptor into a RAM-backed
      file the container can open (staging dir `/dev/shm`, or `$XDG_RUNTIME_DIR/PollyMC`
      under Flatpak, where app instances each get their own `/dev/shm`) and rewrites
      `WINE_DLL_FILE_MAP` to those paths, picks the executable's NT name out of the map
      by name (falling back to the argument `xodus-cli` passes), restores the user's
      HOME (the licensing client itself ran with the isolated one for its keyring) and
      execs umu-run with the NT name; the default command is now
      `{xodus} run {game_dir} {wrapper}` with a new `{wrapper}` placeholder (a custom
      command that does not use `{wrapper}` is not failed over it — the wrapper is only
      written when the command references it). The sandbox verification of the wrapper
      (fake map, fake umu-run) staged both entries, rewrote the map, restored HOME and
      execed umu-run with the picked NT name. **[U]** on a real machine: the game
      starts (the umu environment item's wow64/app-runtime follow-up is the next
      suspect if it dies after this fix).

## 5. Cross-cutting

- [ ] The version list still refreshes (GdkLinks/Metadata/Rayth; cached copies; snapshot
      fallback when offline) and the channel filter shows releases/previews/old.
- [ ] Deleting a Bedrock instance leaves `<dataRoot>/bedrock` (shared cache) alone; the
      junction in the game's data location is removed or re-pointed by the *next* launch
      of another instance (a leftover junction pointing at a deleted folder must be
      replaced, not followed).
- [ ] Settings page: separate-data checkbox (Windows), helper DLL path (Windows), Xodus
      path / custom launch command / MSA token (Linux) persist and round-trip.
- [ ] The game log page shows the launch log lines for every step (install, redirect,
      activation); the pre-flight lines describe the real pipeline being used.

## 6. Every version (2026-12: list coverage + routing)

- [ ] With all sources reachable the list carries the full merged set (593 versions on
      2026-12-03: Metadata's history back to 0.12.0.1, GdkLinks' current URLs, Rayth's
      update ids): releases AND previews AND the "Old versions (legacy UWP)" filter all
      show entries. The dead Beta channel of the Rayth list stays hidden by design.
- [ ] The shipped emergency snapshot (regenerated 2026-12-03) now carries legacy versions
      too (newest 15 current + 15 legacy releases, 15 current + 10 legacy previews
      including 1.21.120.20, with updateIds): with the network cut off and the cache
      cleared, the snapshot fallback must list both current and old versions, and a
      legacy snapshot entry must resolve its download through the fe3 chain.
- [ ] Selecting a current version routes to the GDK pipeline on Windows and the
      GDK-Proton backend on Linux; selecting a legacy (≤ 1.21.120.20 / .appx) version
      routes to the UWP developer-mode pipeline on Windows and fails the Linux
      pre-flight with the explicit "Legacy UWP packages ... are Windows-only" message
      before anything downloads.
- [ ] **[U]** A version whose packaging is derived from the number fallback (no known
      file name/URL) routes exactly like an extension-classified one of the same era -
      in particular the 1.21.120.4 case (a .msixvc release *below* the boundary number)
      must never be routed to the legacy pipeline through the fallback: it has a known
      file name, so the fallback must not touch it.

## 7. Launcher-chosen skin and cape (2026-12: skin/cape sync)

Per-instance settings: skin PNG (64x64; legacy 64x32 accepted), arm model
classic (geometry.humanoid.custom) / slim (geometry.humanoid.customSlim), optional cape
PNG, and the sync toggle (on by default). The `BedrockSkinSyncStep` runs between the
ensure-game and platform steps on Windows and Linux and writes a personal skin pack
under `games/com.mojang/skin_packs/launcher_personal/`.

- [ ] Settings round-trip: skin path, arm model, cape path and the sync checkbox
      persist (instance.cfg) and survive a launcher restart; verbose description shows
      the sync state.
- [ ] With a skin set: launching writes `launcher_personal/skins.json`,
      `launcher_skin.png`, `texts/en_US.lang`, `texts/languages.json` (and
      `launcher_cape.png` with a cape set) into the game's ACTIVE data folder - with
      separate-data on that is the instance's `gamedata` (the junction created right
      after in the same launch points the game at it), with separate-data off the game's
      own default folder. Re-launching after changing the PNG updates the pack's bytes.
- [ ] Validation: a non-PNG, a wrong-size skin (e.g. 128x128) or a missing file fails
      the launch with the clear message instead of silently shipping a broken skin;
      a cape without a skin fails with the "capes ride on a skin entry" message.
- [ ] In-game: the dressing room lists the pack ("Launcher skin"); equipping it once
      makes the game launch with the launcher-chosen skin and cape afterwards.
      **[U] The in-game persistence key**: the game keys the player's selected skin by
      the pack's serialize/localization names (fixed here as
      `launcher_personal`/`launcher_skin` for exactly this reason). Verify on-device
      that (a) the selection persists across restarts with the same ids, (b) a texture
      re-sync with unchanged ids updates the worn skin without re-picking, and (c)
      renaming nothing breaks: if the game shows a NEW pack after a re-sync instead of
      updating the selected one, the persistence key format differs from what the code
      assumes - capture it from a real dressing-room selection then.
- [ ] **[U]** skins.json shape: top-level fields follow Microsoft's skin pack JSON
      reference (serialize_name/localization_name/skins[].{localization_name, geometry,
      texture, type:"free"}); the `cape` field per skin entry is the community-documented
      way to attach a cape texture (not in Microsoft's reference, but the basis of every
      custom-cape pack builder). Verify the pack loads (and the cape shows) on the
      oldest and newest supported game versions.
- [ ] **[U]** Linux backend data path: the pack is written into the per-instance prefix
      at `<prefix>/drive_c/users/steamuser/AppData/Roaming/Minecraft
      Bedrock/games/com.mojang/skin_packs/launcher_personal/` (the WineGDK game is a
      Windows GDK title; steamuser is umu's Wine user). Verify the game actually reads
      skin packs from there.
- [ ] macOS: the step compiles as a silent no-op (both `executeTask()` and the
      `writeSkinPackJson()` helper are behind the `Q_OS_WIN`/`Q_OS_LINUX` guard with
      no-op `#else` branches — the 2026-12-04 build fix) and a configured skin changes
      nothing there (no Bedrock backend on macOS).

## 8. Packaging — every distro (2026-12)

- [ ] `packaging/flatpak/org.pollymc.PollyMC.yml` builds with flatpak-builder from the
      working tree on a clean machine; the resulting sandbox launches (GUI, network),
      lists Bedrock versions, and the Linux GDK-Proton backend reaches its setup task.
      **[U]** built only statically here: KDE runtime branch 6.10 (the branch the
      family's official flathub manifest uses), the gamemode meson options, the
      wheel/nupkg onnxruntime assembly into `/app/ort` (+ the `/app/lib` copy on the
      flatpak loader path), and the dir-source + libnbtplusplus git-source combination.
- [ ] `packaging/appimage/build-appimage.sh` produces a runnable .AppImage on a clean
      Qt6 machine. **[U]** linuxdeploy pinned tags (linuxdeploy `1-alpha-20251107-1`,
      plugin-qt `1-alpha-20250213-1`, both verified to exist; the plugin version differs
      from linuxdeploy's, which is fine), the qt plugin's bundling of Qt 6 on newer
      distros, and `$ORIGIN` resolution of the bundled libonnxruntime.
- [ ] `packaging/linux/build-anywhere.sh`: on Debian/Ubuntu, Fedora, Arch, openSUSE,
      Alpine, Void, Gentoo install the matrix and build; on NixOS `--nix` builds through
      the flake. **[U]** every package name matrix was written from the distros'
      December 2026 repositories but not executed on each distro here; the per-package
      retry must surface a renamed package, and the cmake configure step must then name
      anything genuinely missing. **[U]** the plain fallback (no package manager at all)
      only checks cmake/ninja/qmake6/pkg-config(gamemode) and leaves Qt to the system.
- [ ] `download/bedrock-offline-linux-setup.sh` (the offline single-player route): on
      each supported distro it installs Flatpak, adds Flathub and installs
      `io.mrarm.mcpelauncher`; the first start must show the Google ownership check
      (the game's own - never bypassed), and skipping the in-game Microsoft/Xbox
      sign-in must yield the local offline profile. **[U]** the per-distro Flatpak
      package names (incl. `app-containers/flatpak` on Gentoo, the NixOS module note)
      and the distrobox fallback path were not executed on every distro here.
