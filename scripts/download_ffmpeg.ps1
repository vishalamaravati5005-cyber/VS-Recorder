$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$urls = @(
    "https://github.com/m-ab-s/FFmpeg-Builds/releases/latest/download/ffmpeg-master-win32-static.zip",
    "https://github.com/m-ab-s/FFmpeg-Builds/releases/latest/download/ffmpeg-master-win32-gpl.zip",
    "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win32-gpl.zip",
    "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-latest-win32-gpl.zip"
)

$ok = $false

foreach ($url in $urls) {
    Write-Host "Trying: $url"

    try {
        Remove-Item ffmpeg.zip -ErrorAction SilentlyContinue
        Remove-Item ffmpeg_tmp -Recurse -Force -ErrorAction SilentlyContinue

        Invoke-WebRequest -Uri $url -OutFile ffmpeg.zip -UseBasicParsing
        Expand-Archive -Path ffmpeg.zip -DestinationPath ffmpeg_tmp -Force

        $exe = Get-ChildItem -Path ffmpeg_tmp -Recurse -Filter ffmpeg.exe |
            Where-Object { !$_.PSIsContainer } |
            Select-Object -First 1

        if ($exe) {
            Copy-Item $exe.FullName -Destination ffmpeg.exe -Force
            Write-Host "Found ffmpeg: $($exe.FullName)"
            $ok = $true
            break
        }
    }
    catch {
        Write-Host "Failed: $_"
    }
}

if (-not $ok) {
    throw "Could not download ffmpeg.exe"
}
