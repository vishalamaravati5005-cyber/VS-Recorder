$ErrorActionPreference = "Stop"

New-Item -ItemType Directory -Force -Path package | Out-Null

Copy-Item build/Release/VSRecorder.exe package/VSRecorder.exe
Copy-Item ffmpeg.exe package/ffmpeg.exe

Set-Content -Path package/README.txt -Value "VS Recorder portable. Keep ffmpeg.exe next to VSRecorder.exe."
