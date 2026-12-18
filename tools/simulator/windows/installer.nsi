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
; The Diptyx simulator's installer for Windows (NSIS 3): the program and the collections
; chosen (fonts, hyphenation, translations, the sample book), for everyone into Program
; Files or for one user into %LOCALAPPDATA%\Programs, as NSIS's MultiUser page offers (an
; administrator is asked to elevate first; anyone else installs for themselves). The
; collections go in card beside the program, which the simulator reads as if on each
; user's card (%LOCALAPPDATA%\Diptyx), whose own files, the books and their places, come
; first. The settings are in %APPDATA%\Diptyx. stage.py lays out STAGE and writes its sections, and makensis
; builds from them; the Windows build's installer target runs both (configure it with
; -DCOLLECTIONS=FONT-COLLECTIONS/fonts, then ninja installer):
;
;     makensis -DSTAGE=STAGE -DVERSION=VERSION -DOUTFILE=FILE installer.nsi

Unicode true
!include "MUI2.nsh"
!include "x64.nsh"

Name "Diptyx simulator"
OutFile "${OUTFILE}"

!define MULTIUSER_EXECUTIONLEVEL Highest
!define MULTIUSER_MUI
!define MULTIUSER_INSTALLMODE_COMMANDLINE
!define MULTIUSER_USE_PROGRAMFILES64
!define MULTIUSER_INSTALLMODE_INSTDIR "Diptyx"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_KEY "Software\Diptyx"
!define MULTIUSER_INSTALLMODE_INSTDIR_REGISTRY_VALUENAME "InstallDir"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_KEY "Software\Diptyx"
!define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_VALUENAME "InstallDir"
!include "MultiUser.nsh"
SetCompressor /SOLID lzma
VIProductVersion "0.0.0.0"
VIAddVersionKey "ProductName" "Diptyx simulator"
VIAddVersionKey "FileDescription" "The Diptyx e-reader's interface, on a computer"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "MIT License; see licenses\NOTICES.txt"

!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\Diptyx"
!define MUI_ABORTWARNING
; The simulator's own icon (icon/make-icon), for the installer and the uninstaller too;
; makensis reads paths from this script's folder.
!define MUI_ICON "../icon/diptyx-simulator.ico"
!define MUI_UNICON "../icon/diptyx-simulator.ico"
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Start the Diptyx simulator"
!define MUI_FINISHPAGE_RUN_FUNCTION StartSimulator

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\program\licenses\Diptyx.txt"
!insertmacro MULTIUSER_PAGE_INSTALLMODE
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_COMPONENTS
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Section "Diptyx simulator (required)" sec_program
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "${STAGE}\program\*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  WriteRegStr SHCTX "Software\Diptyx" "InstallDir" "$INSTDIR"
  CreateShortcut "$SMPROGRAMS\Diptyx simulator.lnk" "$INSTDIR\diptyx-simulator.exe"
  ; The card's folder, to put books in: each user's own, so named for Explorer to find.
  CreateShortcut "$SMPROGRAMS\Diptyx card.lnk" "$WINDIR\explorer.exe" "shell:Local AppData\Diptyx"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayName" "Diptyx simulator"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayVersion" "${VERSION}"
  WriteRegStr SHCTX "${UNINSTALL}" "Publisher" "The Diptyx project"
  WriteRegStr SHCTX "${UNINSTALL}" "URLInfoAbout" "https://github.com/keith-packard/Diptyx"
  WriteRegStr SHCTX "${UNINSTALL}" "DisplayIcon" "$INSTDIR\diptyx-simulator.exe"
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

Section "un.Diptyx simulator" sec_unprogram
  SectionIn RO
  Delete "$SMPROGRAMS\Diptyx simulator.lnk"
  Delete "$SMPROGRAMS\Diptyx card.lnk"
  RMDir /r "$INSTDIR"
  DeleteRegKey SHCTX "${UNINSTALL}"
  DeleteRegKey SHCTX "Software\Diptyx"
SectionEnd

; The card holds the reader's books and their places in them, and the settings; they stay
; unless asked for, and only the uninstalling user's go.
Section /o "un.My card and settings" sec_uncard
  SetShellVarContext current
  RMDir /r "$APPDATA\Diptyx"
  RMDir /r "$LOCALAPPDATA\Diptyx"
SectionEnd

!insertmacro MUI_UNFUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_unprogram} "The simulator."
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_uncard} "Also your card in $LOCALAPPDATA\Diptyx (its books and reading places) and your settings in $APPDATA\Diptyx."
!insertmacro MUI_UNFUNCTION_DESCRIPTION_END

; Started through Explorer, the simulator runs as the user, not elevated as an installation
; for everyone is.
Function StartSimulator
  ; The installer has the foreground and may hand it on; without this, Windows keeps the
  ; window of a program it starts behind, as a taskbar button.
  System::Call 'user32::AllowSetForegroundWindow(i -1)'
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\diptyx-simulator.exe"'
FunctionEnd

Function .onInit
  !insertmacro MULTIUSER_INIT
FunctionEnd

Function un.onInit
  !insertmacro MULTIUSER_UNINIT
FunctionEnd
