$ErrorActionPreference = "Stop"

New-Item -ItemType Directory -Force -Path final | Out-Null

Copy-Item -Path package -Destination final/portable -Recurse -Force
Copy-Item Output/VSRecorder-Setup.exe final/VSRecorder-Setup.exe

Compress-Archive -Path final/* -DestinationPath VSRecorder-Windows.zip -Force
