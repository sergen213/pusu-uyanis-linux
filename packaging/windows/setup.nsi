; Pusu-Setup-<version>-x64.exe: a self-extracting wrapper around the setup wizard (pusu-installer.exe,
; src/installer_win32_main.cpp), which imports the original game, installs per user, creates the shortcuts and the
; uninstall entry. The wrapper unpacks the portable runtime tree to a temporary folder, runs the wizard from there
; (passing its own command line on, e.g. --install --source X --destination Y for unattended installs) and deletes
; the folder when the wizard closes. No game data is inside.
;   makensis -DVERSION=x.y.z -DSTAGE=<portable tree> -DICON=<pusu.ico> -DOUTFILE=<setup.exe> setup.nsi
Unicode true
SetCompressor /SOLID lzma
SetDatablockOptimize on
RequestExecutionLevel user
ManifestDPIAware true
Name "Pusu: Uyanış ${VERSION}"
Caption "Pusu: Uyanış ${VERSION} Setup"
OutFile "${OUTFILE}"
Icon "${ICON}"
BrandingText "Pusu: Uyanış ${VERSION}"
AutoCloseWindow true
ShowInstDetails nevershow
Page instfiles

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "Pusu: Uyanış (native)"
VIAddVersionKey "FileDescription" "Pusu: Uyanış Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "Pusu native port; see licences inside"

!include "FileFunc.nsh"

Section
  DetailPrint "Unpacking Pusu ${VERSION}..."
  InitPluginsDir
  SetOutPath "$PLUGINSDIR\payload"
  File /r "${STAGE}\bin"
  File /r "${STAGE}\share"
  SetOutPath "$TEMP"
  ${GetParameters} $R0
  HideWindow
  ExecWait '"$PLUGINSDIR\payload\bin\pusu-installer.exe" $R0' $0
  SetErrorLevel $0
SectionEnd
