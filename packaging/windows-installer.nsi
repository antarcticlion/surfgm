; SURFGM_R1 Windows installer (NSIS)
; Build: makensis windows-installer.nsi   (run from this directory;
;         bundle must exist at ../build-win64/SURFGM_R1.vst3)
Unicode true

!include "MUI2.nsh"
!include "LogicLib.nsh"

Name "SURFGM_R1"
OutFile "SURFGM_R1-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\VST3\SURFGM_R1.vst3"
RequestExecutionLevel user
SetCompressor /SOLID lzma

!define MUI_ICON "icon_hyo.ico"
!define MUI_UNICON "icon_hyo.ico"
!define MUI_ABORTWARNING
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "..\LICENSE"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Japanese"
!insertmacro MUI_LANGUAGE "English"

Section "SURFGM_R1 VST3" SecMain
    SetOutPath "$INSTDIR"
    File /r "..\build-win64\SURFGM_R1.vst3\*.*"
    WriteUninstaller "$INSTDIR\uninstall.exe"
    ; Per-user uninstall entry (no admin rights needed)
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\SURFGM_R1" "DisplayName" "SURFGM_R1 VST3"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\SURFGM_R1" "UninstallString" '"$INSTDIR\uninstall.exe"'
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\SURFGM_R1" "DisplayVersion" "1.0.0"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\SURFGM_R1" "Publisher" "SURFGM_R1 Contributors"
SectionEnd

Section "Uninstall"
    DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\SURFGM_R1"
    RMDir /r "$INSTDIR"
SectionEnd
