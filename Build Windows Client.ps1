[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string] $RuntimeDirectory,
    [string] $ToolchainBin,
    [switch] $Rebuild
)
$ErrorActionPreference = 'Stop'

$runtime = (Resolve-Path -LiteralPath $RuntimeDirectory).ProviderPath.Replace('\', '/')
if (!$ToolchainBin) {
    $vendored = Join-Path $PSScriptRoot 'Dependencies/w64devkit/bin'
    if (Test-Path -LiteralPath "$vendored/make.exe") {
        $ToolchainBin = $vendored
    } else {
        $make = Get-Command make.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if (!$make) { throw 'Set -ToolchainBin to the bin folder of w64devkit 2.11.0.' }
        $ToolchainBin = Split-Path -Parent $make.Source
    }
}
$tools = (Resolve-Path -LiteralPath $ToolchainBin).ProviderPath

$drive = @('W:', 'V:', 'U:', 'T:') | Where-Object {
    -not (Test-Path -LiteralPath "$_\")
} | Select-Object -First 1
if (!$drive) { throw 'Free one of the W:, V:, U:, or T: drive letters and rebuild.' }

& subst.exe $drive $PSScriptRoot
if ($LASTEXITCODE -ne 0) { throw "Unable to map the build directory to $drive." }

$previousPath = $env:Path
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousLocation = (Get-Location).Path
try {
    $source = "$drive/"
    $dependencies = "$drive/Dependencies"
    $sdl = "$dependencies/SDL3"
    $mixer = "$dependencies/SDL3_mixer"
    $generated = "$source/make/windows-runtime-repair"
    $log = "$drive/Windows build.log"
    $env:Path = "$tools;$previousPath"
    $env:TEMP = "$drive/Build temporary files"
    $env:TMP = $env:TEMP
    New-Item -ItemType Directory -Path $generated, $env:TEMP -Force | Out-Null

    $names = @(
        'SDL3.dll', 'SDL3_mixer.dll', 'libcurl-x64.dll', 'libgme.dll',
        'libopenmpt.dll', 'libgcc_s_sjlj-1.dll', 'libstdc++-6.dll',
        'discord_partner_sdk.dll', 'libfluidsynth-3.dll', 'sndfile.dll'
    )
    $dlls = $names | ForEach-Object { Join-Path $runtime $_ }
    foreach ($dll in $dlls) {
        if (!(Test-Path -LiteralPath $dll -PathType Leaf)) {
            throw "Missing Windows runtime library $dll."
        }
    }

    Get-ChildItem -LiteralPath "$dependencies/Delay import libraries" -Filter '*.a' -File |
        Copy-Item -Destination $generated -Force

    $stamp = Join-Path $generated 'windows-runtime-recovery.sha256'
    $archiveInputs = Get-ChildItem -LiteralPath "$dependencies/Delay import libraries" -Filter '*.a' -File |
        Sort-Object Name | ForEach-Object FullName
    $hashes = ((Get-FileHash -LiteralPath ($dlls + $archiveInputs)).Hash -join [char]10)
    $outputs = @('libSDL3.dll.a', 'libSDL3_mixer.dll.a',
        'windows-runtime-files.inc', 'windows-runtime.res')
    $missing = $outputs | Where-Object { !(Test-Path -LiteralPath (Join-Path $generated $_)) }
    if ($missing -or !(Test-Path -LiteralPath $stamp) -or
        (Get-Content -LiteralPath $stamp -Raw).Trim() -ne $hashes) {
        Set-Location -LiteralPath $generated
        foreach ($name in $names[0..1]) {
            & "$tools/gendef.exe" "$runtime/$name"
            if ($LASTEXITCODE) { throw "Could not read the exports from $name." }
            $definition = [IO.Path]::GetFileNameWithoutExtension($name) + '.def'
            & "$tools/dlltool.exe" -d $definition -D $name -y "lib$name.a" -m i386:x86-64
            if ($LASTEXITCODE) { throw "Could not create the import library for $name." }
        }

        $resources = for ($i = 0; $i -lt $names.Count; $i++) {
            '{0} RCDATA "{1}/{2}"' -f (100 + $i), $runtime, $names[$i]
        }
        $manifest = for ($i = 0; $i -lt $names.Count; $i++) {
            '{{ {0}, "{1}" }},' -f (100 + $i), $names[$i]
        }
        Set-Content -LiteralPath 'windows-runtime-files.inc' -Value $manifest -Encoding ASCII
        Set-Content -LiteralPath 'SDL3 Windows runtime.rc' -Value $resources -Encoding ASCII
        & "$tools/windres.exe" --preprocessor=gcc --preprocessor-arg=-E --preprocessor-arg=-xc-header --preprocessor-arg=-DRC_INVOKED -i 'SDL3 Windows runtime.rc' -O coff -o 'windows-runtime.res'
        if ($LASTEXITCODE) { throw 'Could not embed the Windows runtime libraries.' }
        Set-Content -LiteralPath $stamp -Value $hashes -Encoding ASCII -NoNewline
    }

    Set-Location -LiteralPath "$source/src"
    $buildArgs = @(
        'all', 'MAKE=make', 'MINGW64=1', 'SDL=1', 'WINDOWSHELL=1', 'CC=gcc',
        'EXENAME=srb2win.exe', 'SDL3_MIDI=1', 'WIN_RUNTIME_DIR=../make/windows-runtime-repair',
        "SDL3_PREFIX=$sdl", "SDL3_MIXER_PREFIX=$mixer", 'SHELL=C:/Windows/system32/cmd.exe', '-j8'
    )
    if ($Rebuild) { $buildArgs += '-B' }
    & "$tools/make.exe" @buildArgs *> $log
    if ($LASTEXITCODE) {
        Get-Content -LiteralPath $log -Tail 30
        throw "The build failed. See $(Join-Path $PSScriptRoot 'Windows build.log')."
    }
    Get-Content -LiteralPath $log -Tail 5
    "Windows build complete. The executable and debug symbols are in $(Join-Path $PSScriptRoot 'bin')."
} finally {
    Set-Location -LiteralPath $previousLocation
    $env:Path = $previousPath
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
    & subst.exe $drive /D
}
