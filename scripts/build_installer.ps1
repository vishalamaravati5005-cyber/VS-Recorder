$ErrorActionPreference = "Stop"

$iss = @"
[Setup]
AppName=VS Recorder
AppVersion=1.0
AppPublisher=VS Recorder
DefaultDirName={autopf}\VS Recorder
DefaultGroupName=VS Recorder
OutputDir=Output
OutputBaseFilename=VSRecorder-Setup
Compression=lzma
SolidCompression=yes
PrivilegesRequired=admin

[Files]
Source: "package\*"; DestDir: "{app}"; Flags: recursesubdirs

[Icons]
Name: "{group}\VS Recorder"; Filename: "{app}\VSRecorder.exe"
Name: "{commondesktop}\VS Recorder"; Filename: "{app}\VSRecorder.exe"
"@

Set-Content -Path installer.iss -Value $iss -Encoding ASCII

$iscc = Get-ChildItem -Path "C:\Program Files (x86)" -Recurse -Filter ISCC.exe -ErrorAction SilentlyContinue |
    Select-Object -First 1

if (-not $iscc) {
    $iscc = Get-ChildItem -Path "C:\Program Files" -Recurse -Filter ISCC.exe -ErrorAction SilentlyContinue |
        Select-Object -First 1
}

if (-not $iscc) {
    throw "ISCC.exe not found"
}

& $iscc.FullName installer.iss
