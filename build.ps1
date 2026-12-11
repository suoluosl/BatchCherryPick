param(
    [string]$ToolchainPath,
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_.-]*\.exe$')]
    [string]$OutputName = 'BatchCherryPick.exe',
    [string]$Version = '1.0.0'
)

$ErrorActionPreference = 'Stop'

if ($Version -notmatch '^\d+(\.\d+){2,3}$') {
    throw 'Version must contain three or four numeric components, for example 1.0.0 or 1.0.0.1.'
}
$components = foreach ($part in $Version.Split('.')) {
    $number = 0
    if (![int]::TryParse($part, [ref]$number) -or $number -gt 65535) {
        throw 'Each Version component must be between 0 and 65535.'
    }
    $number
}
$versionText = $components -join '.'
$versionParts = @($components)
if ($versionParts.Count -eq 3) { $versionParts += 0 }
$manifestVersion = $versionParts -join '.'
$numericVersion = $versionParts -join ','

$sourceDir = Join-Path $PSScriptRoot 'src'
$buildDir = Join-Path $PSScriptRoot 'build'
$output = Join-Path $buildDir $OutputName
$resourceDir = Join-Path $buildDir ('resource-' + [guid]::NewGuid().ToString('N'))
$resource = Join-Path $resourceDir 'app.rc'
$sources = @((Join-Path $sourceDir 'main.cpp'), (Join-Path $sourceDir 'git.cpp'))
$definitions = @('UNICODE', '_UNICODE', 'WIN32_LEAN_AND_MEAN', 'NOMINMAX', '_WIN32_WINNT=0x0A00', 'NDEBUG')
$libraries = @('comctl32', 'ole32', 'shell32', 'shlwapi', 'user32', 'gdi32', 'uxtheme', 'dwmapi', 'uuid', 'version')

function Invoke-BuildTool([string]$Executable, [string[]]$Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$(Split-Path -Leaf $Executable) exited with code $LASTEXITCODE."
    }
}

function Find-MsvcCompiler {
    if ($env:VSCMD_ARG_TGT_ARCH -notin @('x64', 'amd64')) {
        if (!$env:ProgramFiles -or !${env:ProgramFiles(x86)}) { return }
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (!(Test-Path -LiteralPath $vswhere)) { return }

        $devShell = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'Common7\Tools\Launch-VsDevShell.ps1'
        if ($LASTEXITCODE -eq 0 -and $devShell) {
            & $devShell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Host
        }
    }

    if ($env:VSCMD_ARG_TGT_ARCH -in @('x64', 'amd64') -and (Get-Command rc.exe -ErrorAction SilentlyContinue)) {
        return (Get-Command cl.exe -ErrorAction SilentlyContinue).Source
    }
}

$compiler = if (!$ToolchainPath) { Find-MsvcCompiler }
$null = New-Item -ItemType Directory -Path $resourceDir -Force

# Generate versioned resources in the build directory without editing project sources.
$resourceText = Get-Content -LiteralPath (Join-Path $sourceDir 'app.rc') -Raw -Encoding UTF8
$replacements = @(
    @{ Pattern = '(?m)^FILEVERSION[ \t]+\d+(?:[ \t]*,[ \t]*\d+){3}[ \t]*\r?$'; Value = "FILEVERSION $numericVersion" },
    @{ Pattern = '(?m)^PRODUCTVERSION[ \t]+\d+(?:[ \t]*,[ \t]*\d+){3}[ \t]*\r?$'; Value = "PRODUCTVERSION $numericVersion" },
    @{ Pattern = '(?m)^([ \t]*VALUE[ \t]+"FileVersion"[ \t]*,[ \t]*")[^"]*("[ \t]*)\r?$'; Value = '${1}' + $versionText + '${2}' },
    @{ Pattern = '(?m)^([ \t]*VALUE[ \t]+"ProductVersion"[ \t]*,[ \t]*")[^"]*("[ \t]*)\r?$'; Value = '${1}' + $versionText + '${2}' }
)
foreach ($replacement in $replacements) {
    if ([regex]::Matches($resourceText, $replacement.Pattern).Count -ne 1) {
        throw 'The version resource template has an unexpected format.'
    }
    $resourceText = [regex]::Replace($resourceText, $replacement.Pattern, $replacement.Value)
}
$manifestText = Get-Content -LiteralPath (Join-Path $sourceDir 'app.manifest') -Raw -Encoding UTF8
$identityPattern = '(<assemblyIdentity\s+type="win32"\s+name="BatchCherryPick\.Application"\s+version=")[^"]+("[^>]*/>)'
if ([regex]::Matches($manifestText, $identityPattern).Count -ne 1) {
    throw 'The application manifest template has an unexpected format.'
}
$manifestText = [regex]::Replace($manifestText, $identityPattern, ('${1}' + $manifestVersion + '${2}'))
$utf8 = [System.Text.UTF8Encoding]::new($false)
[System.IO.File]::WriteAllText($resource, $resourceText, $utf8)
[System.IO.File]::WriteAllText((Join-Path $resourceDir 'app.manifest'), $manifestText, $utf8)
Copy-Item -LiteralPath (Join-Path $sourceDir 'resource.h') -Destination (Join-Path $resourceDir 'resource.h')
Copy-Item -LiteralPath (Join-Path $sourceDir 'app-icon.ico') -Destination (Join-Path $resourceDir 'app-icon.ico')

if ($compiler) {
    $resourceObject = Join-Path $resourceDir 'app.res'
    Push-Location -LiteralPath $resourceDir
    try {
        Invoke-BuildTool 'rc.exe' @('/nologo', '/fo', $resourceObject, $resource)
    } finally {
        Pop-Location
    }

    Push-Location -LiteralPath $buildDir
    try {
        $arguments = @('/nologo', '/std:c++20', '/utf-8', '/O2', '/W4', '/EHsc', '/MT', "/Fe:$output")
        $arguments += $definitions | ForEach-Object { "/D$_" }
        $arguments += $sources + $resourceObject
        $arguments += $libraries | ForEach-Object { "$_.lib" }
        $arguments += '/link', '/SUBSYSTEM:WINDOWS', '/MACHINE:X64', '/MANIFEST:NO'
        Invoke-BuildTool $compiler $arguments
    } finally {
        Pop-Location
    }
} else {
    $compilerNames = @('x86_64-w64-mingw32-clang++.exe', 'x86_64-w64-mingw32-g++.exe')
    if ($ToolchainPath) {
        $toolchain = (Resolve-Path -LiteralPath $ToolchainPath).Path
        $compiler = $compilerNames | ForEach-Object { Join-Path $toolchain "bin\$_" } |
            Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    } else {
        $compiler = (Get-Command $compilerNames -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    }

    if (!$compiler) {
        throw 'Use Visual Studio C++ Build Tools with a Windows SDK, or pass -ToolchainPath to an x64 LLVM-MinGW or MinGW-w64 toolchain.'
    }

    $windres = Join-Path (Split-Path -Parent $compiler) 'x86_64-w64-mingw32-windres.exe'
    $resourceObject = Join-Path $resourceDir 'app-resource.o'
    Push-Location -LiteralPath $resourceDir
    try {
        Invoke-BuildTool $windres @('-J', 'rc', '-O', 'coff', '--codepage', '65001', '-i', $resource, '-o', $resourceObject)
    } finally {
        Pop-Location
    }

    $arguments = @('-std=c++20', '-O2', '-Wall', '-Wextra', '-municode', '-mwindows', '-static', '-s')
    $arguments += $definitions | ForEach-Object { "-D$_" }
    $arguments += $sources + $resourceObject
    $arguments += $libraries | ForEach-Object { "-l$_" }
    $arguments += '-o', $output
    Invoke-BuildTool $compiler $arguments
}

Write-Output $output
