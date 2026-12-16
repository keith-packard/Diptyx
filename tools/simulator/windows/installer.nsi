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
; The Diptyx simulator's installer for Windows (NSIS 3): the program, per user, without
; administrator rights, into %LOCALAPPDATA%\Programs\Diptyx, and the collections chosen
; (fonts, hyphenation, translations, the sample book) into the card the simulator reads,
; %APPDATA%\Diptyx\card. stage.py lays out STAGE and writes its sections, and makensis
; builds from them; the Windows build's installer target runs both (configure it with
; -DCOLLECTIONS=FONT-COLLECTIONS/fonts, then ninja installer):
;
;     makensis -DSTAGE=STAGE -DVERSION=VERSION -DOUTFILE=FILE installer.nsi

Unicode true
!include "MUI2.nsh"

Name "Diptyx simulator"
OutFile "${OUTFILE}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\Diptyx"
InstallDirRegKey HKCU "Software\Diptyx" "InstallDir"
SetCompressor /SOLID lzma
VIProductVersion "0.0.0.0"
VIAddVersionKey "ProductName" "Diptyx simulator"
VIAddVersionKey "FileDescription" "The Diptyx e-reader's interface, on a computer"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "MIT License; see licenses\NOTICES.txt"

!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\Diptyx"
!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_FINISHPAGE_RUN "$INSTDIR\diptyx-simulator.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start the Diptyx simulator"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\program\licenses\Diptyx.txt"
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
  WriteRegStr HKCU "Software\Diptyx" "InstallDir" "$INSTDIR"
  CreateShortcut "$SMPROGRAMS\Diptyx simulator.lnk" "$INSTDIR\diptyx-simulator.exe"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "Diptyx simulator"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL}" "Publisher" "The Diptyx project"
  WriteRegStr HKCU "${UNINSTALL}" "URLInfoAbout" "https://github.com/keith-packard/Diptyx"
  WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" "$INSTDIR\diptyx-simulator.exe"
  WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegDWORD HKCU "${UNINSTALL}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL}" "NoRepair" 1
SectionEnd

SectionGroup /e "The card's collections" sec_card
!include "${STAGE}\collections.nsh"
SectionGroupEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_program} "The simulator, the manual, and the licenses of what it is made of."
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_card} "Fonts, hyphenation, translations, and a sample book, for the simulator's card in $APPDATA\Diptyx\card."
!include "${STAGE}\descriptions.nsh"
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "un.Diptyx simulator" sec_unprogram
  SectionIn RO
  Delete "$SMPROGRAMS\Diptyx simulator.lnk"
  RMDir /r "$INSTDIR"
  DeleteRegKey HKCU "${UNINSTALL}"
  DeleteRegKey HKCU "Software\Diptyx"
SectionEnd

; The card holds the reader's books and their places in them, and the settings; they stay
; unless asked for.
Section /o "un.The card and the settings" sec_uncard
  RMDir /r "$APPDATA\Diptyx"
SectionEnd

!insertmacro MUI_UNFUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_unprogram} "The simulator."
  !insertmacro MUI_DESCRIPTION_TEXT ${sec_uncard} "Also the card in $APPDATA\Diptyx (its books, fonts, and reading places) and the settings."
!insertmacro MUI_UNFUNCTION_DESCRIPTION_END
