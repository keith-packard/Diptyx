;
; SPDX-License-Identifier: MIT
;
; Copyright © 2026 Keith Packard
;
; Permission is hereby granted, free of charge, to any person obtaining a copy of this
; software and associated documentation files (the "Software"), to deal in the Software
; without restriction, including without limitation the rights to use, copy, modify, merge,
; publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
; to whom the Software is furnished to do so, subject to the following conditions:
;
; The above copyright notice and this permission notice shall be included in all copies or
; substantial portions of the Software.
;
; THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
; INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
; PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
; FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
; OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
; DEALINGS IN THE SOFTWARE.
;
; The Duodecimo simulator's installer for Windows (NSIS 3): the program and the collections
; chosen (fonts, hyphenation, translations, the sample book), for everyone into Program
; Files or for one user into %LOCALAPPDATA%\Programs, as NSIS's MultiUser page offers (an
; administrator is asked to elevate first; anyone else installs for themselves). The
; collections go in card beside the program, which the simulator reads as if on each
; user's card (%LOCALAPPDATA%\Duodecimo), whose own files, the books and their places, come
; first. The settings are in %APPDATA%\Duodecimo. An earlier simulator's card and settings,
; in Diptyx folders, go on being used while no Duodecimo folder exists (host/paths.cpp).
; stage.py lays out STAGE and writes its sections, and makensis builds from them; the
; Windows build's installer target runs both (configure it with
; -DCOLLECTIONS=FONT-COLLECTIONS/fonts, then ninja installer). ICON is the simulator's icon,
; drawn by the build (art/logo.5c):
;
;     makensis -DSTAGE=STAGE -DVERSION=VERSION -DICON=ICO -DOUTFILE=FILE installer.nsi
;
; An installation made as the Diptyx simulator is left in place: it has its own folder,
; shortcuts, and uninstall entry, and is removed as before.

Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"

Name "Duodecimo simulator"
OutFile "${OUTFILE}"

!define MULTIUSER_EXECUTIONLEVEL Highest
!define MULTIUSER_MUI
!define MULTIUSER_INSTALLMODE_COMMANDLINE
!define MULTIUSER_USE_PROGRAMFILES64
!define MULTIUSER_INSTALLMODE_INSTDIR "Duodecimo"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_KEY "Software\Duodecimo"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_VALUENAME "InstallDir"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_KEY "Software\Duodecimo"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_VALUENAME "InstallDir"
!include "MultiUser.nsh"
SetCompressor /SOLID lzma
VIProductVersion "0.0.0.0"
VIAddVersionKey "ProductName" "Duodecimo simulator"
VIAddVersionKey "FileDescription" "The Duodecimo e-reader firmware, on a computer"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "MIT License; see licenses\NOTICES.txt"

!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\Duodecimo"
!define MUI_ABORTWARNING
; The simulator's own icon, for the installer and the uninstaller too.
!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Start the Duodecimo simulator"
!define MUI_FINISHPAGE_RUN_FUNCTION StartSimulator

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\program\licenses\Duodecimo.txt"
!insertmacro MULTIUSER_PAGE_INSTALLMODE
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_COMPONENTS
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Section "Duodecimo simulator (required)" sec_program
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "${STAGE}\program\*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  WriteRegStr SHCTX "Software\Duodecimo" "InstallDir" "$INSTDIR"
  CreateShortcut "$SMPROGRAMS\Duodecimo simulator.lnk" "$INSTDIR\duodecimo-simulator.exe"
  ; The card's folder, to put books in: each user's own, so named for Explorer to find. The
  ; simulator goes on using an earlier card in Diptyx while no Duodecimo folder exists, so
  ; for the installing user then, the shortcut opens that one.
  SetShellVarContext current
  StrCpy $0 "Duodecimo"
  ${IfNot} ${FileExists} "$LOCALAPPDATA\Duodecimo\*.*"
  ${AndIf} ${FileExists} "$LOCALAPPDATA\Diptyx\*.*"
    StrCpy $0 "Diptyx"
  ${EndIf}
  ${If} $MultiUser.InstallMode == "AllUsers"
    SetShellVarContext all
  ${EndIf}
  CreateShortcut "$SMPROGRAMS\Duodecimo card.lnk" "$WINDIR\explorer.exe" "shell:Local AppData\$0"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayName" "Duodecimo simulator"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayVersion" "${VERSION}"
  WriteRegStr SHCTX "${UNINSTALL}" "Publisher" "The Duodecimo project"
  WriteRegStr SHCTX "${UNINSTALL}" "URLInfoAbout" "https://duodecimo.org"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayIcon" "$INSTDIR\duodecimo-simulator.exe"
  WriteRegStr SHCTX "${UNINSTALL}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegDWORD SHCTX "${UNINSTALL}" "NoModify" 1
  WriteRegDWORD SHCTX "${UNINSTALL}" "NoRepair" 1
SectionEnd

SectionGroup /e "Collections for the card" sec_card
!include "${STAGE}\collections.nsh"
SectionGroupEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_program} "The simulator, the manual, and the licenses of what it is made of."
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_card} "Fonts, hyphenation, translations, and a sample book, read as if on the simulator's card."
!include "${STAGE}\descriptions.nsh"
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "un.Duodecimo simulator" sec_unprogram
  SectionIn RO
  Delete "$SMPROGRAMS\Duodecimo simulator.lnk"
  Delete "$SMPROGRAMS\Duodecimo card.lnk"
  RMDir /r "$INSTDIR"
  DeleteRegKey SHCTX "${UNINSTALL}"
  DeleteRegKey SHCTX "Software\Duodecimo"
SectionEnd

; The card holds the reader's books and their places in them, and the settings; they stay
; unless asked for, and only the uninstalling user's go: the Duodecimo folders, or the
; Diptyx ones the simulator uses in their place when they are missing.
Section /o "un.My card and settings" sec_uncard
  SetShellVarContext current
  ${If} ${FileExists} "$APPDATA\Duodecimo\*.*"
    RMDir /r "$APPDATA\Duodecimo"
  ${Else}
    RMDir /r "$APPDATA\Diptyx"
  ${EndIf}
  ${If} ${FileExists} "$LOCALAPPDATA\Duodecimo\*.*"
    RMDir /r "$LOCALAPPDATA\Duodecimo"
  ${Else}
    RMDir /r "$LOCALAPPDATA\Diptyx"
  ${EndIf}
SectionEnd

!insertmacro MUI_UNFUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_unprogram} "The simulator."
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_uncard} "Also your card in $LOCALAPPDATA\Duodecimo (its books and reading places) and your settings in $APPDATA\Duodecimo, or their earlier Diptyx folders if the simulator uses those."
!insertmacro MUI_UNFUNCTION_DESCRIPTION_END

; Started through Explorer, the simulator runs as the user, not elevated as an installation
; for everyone is.
Function StartSimulator
  ; The installer has the foreground and may hand it on; without this, Windows keeps the
  ; window of a program it starts behind, as a taskbar button.
  System::Call 'user32::AllowSetForegroundWindow(i -1)'
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\duodecimo-simulator.exe"'
FunctionEnd

Function .onInit
  !insertmacro MULTIUSER_INIT
FunctionEnd

Function un.onInit
  !insertmacro MULTIUSER_UNINIT
FunctionEnd
