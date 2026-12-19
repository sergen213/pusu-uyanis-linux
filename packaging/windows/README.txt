Pusu: Uyanış for Windows (native port)
======================================

This is a native reimplementation of the Pusu: Uyanış engine. It needs the original game,
which is not included: you import it once from your own copy.

Install (recommended)
  Run Pusu-Setup-<version>-x64.exe. It finds an installed original game by itself, or you choose
  the original disc (or a CUE/BIN or ISO image), or a ZIP of the game or disc files. Every file is
  checked against the original game. It installs for your user only (no administrator rights),
  adds Start menu and desktop shortcuts, and an entry in Settings > Apps for uninstalling.

Portable (this ZIP)
  1. Unpack the folder anywhere you can write to.
  2. Open a command prompt in the folder and import the original game once, for example:
       bin\pusu-game.exe --import "D:\"                                (the original disc)
       bin\pusu-game.exe --import "C:\Program Files (x86)\Pusu"        (installed original game)
       bin\pusu-game.exe --import "C:\Downloads\Pusu.zip"              (a ZIP of the game or disc files)
     The data goes to %LOCALAPPDATA%\pusu\data.
  3. Start bin\pusu-game.exe.

Settings are in the game's AYARLAR menu and apply at once. Ray tracing and FSR are on by default
when your graphics card supports them (Vulkan); OpenGL is available too.
Updates: AYARLAR > YENİ SÜRÜM downloads the next release, checks it, and restarts the game.
Saves and settings: %LOCALAPPDATA%\pusu and %APPDATA%\pusu (kept on uninstall and update).

This build was tested under Wine and Proton on Linux, not on a Windows PC. Windows SmartScreen
may warn because the files are not signed.

Licences: share\doc\pusu\THIRD-PARTY-NOTICES.txt and share\licenses\. The sources of the LGPL
libraries are in Pusu-Windows-<version>-sources.tar of the same release.
