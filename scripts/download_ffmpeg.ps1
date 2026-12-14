$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$url = "https://github.com/defisym/FFmpeg-Builds-Win32/releases/latest/download/ffmpeg-master-latest-win32-gpl.zip"

Write-Host "Downloading FFmpeg from: $url"

Remove-Item ffmpeg.zip -ErrorAction SilentlyContinue
Remove-Item ffmpeg_tmp -Recurse -Force -ErrorAction SilentlyContinue

try {
    Invoke-WebRequest -Uri $url -OutFile ffmpeg.zip -UseBasicParsing
    Expand-Archive -Path ffmpeg.zip -DestinationPath ffmpeg_tmp -Force

    $exe = Get-ChildItem -Path ffmpeg_tmp -Recurse -Filter ffmpeg.exe |
        Where-Object { !$_.PSIsContainer } |
        Select-Object -First 1

    if ($exe) {
        Copy-Item $exe.FullName -Destination ffmpeg.exe -Force
        Write-Host "Successfully downloaded ffmpeg.exe from $($exe.FullName)"
    } else {
        throw "Could not find ffmpeg.exe in the downloaded archive"
    }
} catch {
    Write-Host "Failed to download: $_"
    throw "Could not download ffmpeg.exe"
}
