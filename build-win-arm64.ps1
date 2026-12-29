# SPDX-License-Identifier: MIT
# One-click Windows ARM64 PanVK (vulkan_panfrost.dll) build script over WDDM 2.2 virtio-kbase.
# Uses Visual Studio 2022/2025 WinSDK 10.0.26100.0 + clang-cl (--target=aarch64-pc-windows-msvc) + lld-link.
#
# Usage:
#   .\build-win-arm64.ps1 -PrecompDir .\panfrost-libpan-precomp -OutDir .\dist-win-arm64
param(
    [Parameter(Mandatory = $true)]
    [string]$PrecompDir,
    [string]$BuildDir = "",
    [string]$OutDir = "",
    [switch]$WithWgl,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $BuildDir) { $BuildDir = Join-Path $ScriptDir "build-win-arm64" }
if (-not $OutDir)   { $OutDir   = Join-Path $ScriptDir "dist-win-arm64" }
$PrecompAbs = (Resolve-Path $PrecompDir).Path

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}
New-Item -ItemType Directory -Force -Path $BuildDir, $OutDir | Out-Null

# Locate Visual Studio ARM64 tools + WinSDK 10.0.26100.0
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath
if (-not $vs) { throw "Visual Studio ARM64 C++ tools missing" }

Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=arm64 -host_arch=x64 -winsdk=10.0.26100.0'

# Ensure LLVM clang-cl / lld-link / llvm-lib are discoverable
$llvmCandidates = @(
    "$vs\VC\Tools\Llvm\x64\bin",
    "$vs\VC\Tools\Llvm\bin",
    "C:\Program Files\LLVM\bin"
)
foreach ($cand in $llvmCandidates) {
    if (Test-Path (Join-Path $cand "clang-cl.exe")) {
        $env:PATH = "$cand;$env:PATH"
        break
    }
}
$clangCl = (Get-Command clang-cl.exe -ErrorAction Stop).Source
$lldLink = (Get-Command lld-link.exe -ErrorAction Stop).Source
$llvmLib = (Get-Command llvm-lib.exe -ErrorAction SilentlyContinue)
$arExe = if ($llvmLib) { $llvmLib.Source } else { (Get-Command lib.exe -ErrorAction Stop).Source }
Write-Host "Using clang-cl: $clangCl"
Write-Host "Using lld-link: $lldLink"
Write-Host "Using archiver: $arExe"

# Create precompiled libpan tool shims (serves architecture-independent C/C++/SPV from Pass 1)
$shimDir = Join-Path $BuildDir "precomp-shims"
New-Item -ItemType Directory -Force -Path $shimDir | Out-Null
$shimPy = Join-Path $shimDir "precomp_shim.py"
@'
import os, shutil, sys

precomp_dir = os.environ["PANFROST_PRECOMP_DIR"]
tool = sys.argv[1]
args = sys.argv[2:]

def copy_out(dst):
    base = os.path.basename(dst)
    src = os.path.join(precomp_dir, base)
    if not os.path.isfile(src):
        sys.stderr.write(f"precomp_shim({tool}): missing {src}\n")
        sys.exit(2)
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    shutil.copyfile(src, dst)

if tool == "mesa_clc":
    out_file = None
    dep_file = None
    i = 0
    while i < len(args):
        if args[i] == "-o" and i + 1 < len(args):
            out_file = args[i + 1]; i += 2
        elif args[i] == "--depfile" and i + 1 < len(args):
            dep_file = args[i + 1]; i += 2
        else:
            i += 1
    if not out_file:
        sys.stderr.write("precomp_shim(mesa_clc): missing -o\n")
        sys.exit(2)
    copy_out(out_file)
    if dep_file:
        os.makedirs(os.path.dirname(os.path.abspath(dep_file)), exist_ok=True)
        with open(dep_file, "w", encoding="utf-8") as f:
            f.write(f"{out_file}:\n")
elif tool == "vtn_bindgen2":
    # args: <input.spv> <out.cpp> <out.h>
    for dst in args[1:]:
        copy_out(dst)
elif tool == "panfrost_compile":
    # args: libpan_shaders <ver> <input.spv> <out.h> <out.c>
    for dst in args[3:]:
        copy_out(dst)
else:
    sys.stderr.write(f"precomp_shim: unknown tool {tool}\n")
    sys.exit(2)
'@ | Set-Content -Path $shimPy -Encoding UTF8

$pyExe = (Get-Command python.exe -ErrorAction Stop).Source
foreach ($t in @("mesa_clc", "vtn_bindgen2", "panfrost_compile")) {
    "@echo off`r`n`"$pyExe`" `"$shimPy`" $t %*" | Set-Content -Path (Join-Path $shimDir "$t.cmd") -Encoding ASCII
}
$env:PANFROST_PRECOMP_DIR = $PrecompAbs
$env:PATH = "$shimDir;$env:PATH"

# Generate Meson cross-file for Windows ARM64 using clang-cl + lld-link
$crossFile = Join-Path $BuildDir "win-arm64-clang-cl.ini"
$cEsc = $clangCl.Replace('\', '/')
$lEsc = $lldLink.Replace('\', '/')
$aEsc = $arExe.Replace('\', '/')
@"
[binaries]
c = ['$cEsc', '--target=aarch64-pc-windows-msvc']
cpp = ['$cEsc', '--target=aarch64-pc-windows-msvc']
ar = '$aEsc'
c_ld = '$lEsc'
cpp_ld = '$lEsc'

[built-in options]
c_args = ['-D_ARM64_', '-DARM64', '-D_WIN64', '-D_WIN32_WINNT=0x0A00', '-Wno-deprecated-declarations', '-Wno-macro-redefined']
cpp_args = ['-D_ARM64_', '-DARM64', '-D_WIN64', '-D_WIN32_WINNT=0x0A00', '-Wno-deprecated-declarations', '-Wno-macro-redefined']
c_link_args = ['/MACHINE:ARM64']
cpp_link_args = ['/MACHINE:ARM64']

[host_machine]
system = 'windows'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
"@ | Set-Content -Path $crossFile -Encoding UTF8

if ($WithWgl) {
    $wdk = Join-Path $BuildDir "wdk"
    $header = Get-ChildItem $wdk -Filter d3d10umddi.h -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if (!$header) {
        $pkg = "microsoft.windows.wdk.arm64"
        $version = "10.0.26100.6584"
        $zip = Join-Path $BuildDir "wdk.zip"
        Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/$pkg/$version/$pkg.$version.nupkg" -OutFile $zip
        Expand-Archive -Path $zip -DestinationPath $wdk -Force
        $header = Get-ChildItem $wdk -Filter d3d10umddi.h -Recurse | Select-Object -First 1
    }
    if (!$header) { throw "Missing WDK D3D headers" }
    $env:INCLUDE += ";$($header.DirectoryName);$($header.Directory.Parent.FullName)\shared"
}

$galliumDrivers = if ($WithWgl) { "panfrost" } else { "" }
$enableGl = if ($WithWgl) { "true" } else { "false" }
$buildName = if ($WithWgl) { "meson-wgl" } else { "meson" }
$mesonBuild = Join-Path $BuildDir $buildName
if (-not (Test-Path (Join-Path $mesonBuild "build.ninja"))) {
    meson setup $mesonBuild $ScriptDir `
        --cross-file $crossFile `
        --buildtype=release `
        -Db_vscrt=static_from_buildtype `
        -Dzlib:default_library=static `
        -Dexpat:default_library=static `
        -Dvulkan-drivers=panfrost `
        -Dpanfrost-kmds=kbase `
        -Dpanfrost-virtio=true `
        "-Dgallium-drivers=$galliumDrivers" `
        -Dmesa-clc=system `
        -Dprecomp-compiler=system `
        -Dllvm=disabled `
        -Ddraw-use-llvm=false `
        -Dshared-glapi=disabled `
        -Degl=disabled `
        -Dglx=disabled `
        -Dgbm=disabled `
        "-Dopengl=$enableGl" `
        -Dgles1=disabled `
        -Dgles2=disabled `
        -Dplatforms=windows `
        -Dzstd=disabled `
        -Dbuild-tests=false
    if ($LASTEXITCODE -ne 0) { throw "Meson setup failed" }
}

if ($WithWgl) {
    $early = ninja -C $mesonBuild -t targets all | ForEach-Object {
        if ($_ -match '^(src/.*(?:panvk_(?:image|device_memory|wsi|instance)\.c|wsi_common_win32\.cpp|vkb_dxgi\.cpp|wgl\.c|pan_resource\.c|tgsi_to_nir\.c)\.obj):') {
            $Matches[1]
        }
    }
    ninja -C $mesonBuild -k 0 src/gallium/frontends/d3d10umd/libd3d10umd.a @early
    $target = "src/gallium/targets/wgl/libgallium_wgl.dll"
    $glTarget = "src/gallium/targets/libgl-gdi/opengl32.dll"
    $ddiTarget = "src/gallium/targets/d3d10umd/vkbase_d3d11.dll"
    ninja -C $mesonBuild -k 8 $target $glTarget $ddiTarget
    if ($LASTEXITCODE -ne 0) { throw "WGL build failed" }
    $ddi = Join-Path $mesonBuild $ddiTarget
    $ddiHeaders = & dumpbin /nologo /headers $ddi | Out-String
    $ddiExports = & dumpbin /nologo /exports $ddi | Out-String
    if ($ddiHeaders -notmatch 'machine \(ARM64\)' -or
        $ddiExports -notmatch '\bOpenAdapter10\b' -or
        $ddiExports -notmatch '\bOpenAdapter10_2\b') {
        throw "D3D ARM64 architecture or DDI export check failed"
    }
    Copy-Item -Force $ddi $OutDir
    $wgl = Join-Path $mesonBuild $target
    $headers = & dumpbin /nologo /headers $wgl | Out-String
    $exports = & dumpbin /nologo /exports $wgl | Out-String
    if ($headers -notmatch 'machine \(ARM64\)' -or
        $exports -notmatch '\bDrvCreateContext\b' -or
        $exports -notmatch '\bDrvSwapBuffers\b') {
        throw "WGL ARM64 architecture or ICD export check failed"
    }
    $gl = Join-Path $mesonBuild $glTarget
    $glHeaders = & dumpbin /nologo /headers $gl | Out-String
    $glExports = & dumpbin /nologo /exports $gl | Out-String
    if ($glHeaders -notmatch 'AA64 machine \(ARM64\)' -or
        $glExports -notmatch '\bwglCreateContext\b' -or
        $glExports -notmatch '\bglReadPixels\b') {
        throw "OpenGL ARM64 architecture or export check failed"
    }
    $glDir = Join-Path $OutDir "opengl"
    New-Item -ItemType Directory -Force -Path $glDir | Out-Null
    $smoke = Join-Path $ScriptDir "src/gallium/targets/libgl-gdi/tests/panfrost_smoke.c"
    $obj = Join-Path $mesonBuild "panfrost_smoke.obj"
    $exe = Join-Path $glDir "panfrost_smoke.exe"
    & $clangCl --target=aarch64-pc-windows-msvc /nologo /std:c11 /MT /O2 $smoke "/Fo$obj" "/Fe$exe" /link opengl32.lib user32.lib gdi32.lib
    if ($LASTEXITCODE -ne 0) { throw "WGL smoke test build failed" }
    Copy-Item -Force $gl,$wgl $glDir
}

ninja -C $mesonBuild `
    src/panfrost/vulkan/vulkan_panfrost.dll `
    src/panfrost/vulkan/panfrost_icd.aarch64.json
if ($LASTEXITCODE -ne 0) { throw "PanVK build failed" }

Copy-Item -Force (Join-Path $mesonBuild "src/panfrost/vulkan/vulkan_panfrost.dll") (Join-Path $OutDir "vulkan_panfrost.dll")
$icdJsonPath = Join-Path $OutDir "panfrost_icd.aarch64.json"
Copy-Item -Force (Join-Path $mesonBuild "src/panfrost/vulkan/panfrost_icd.aarch64.json") $icdJsonPath
$icd = Get-Content -Raw $icdJsonPath | ConvertFrom-Json
$icd.ICD.library_path = ".\vulkan_panfrost.dll"
$icd | ConvertTo-Json -Depth 4 | Set-Content -Path $icdJsonPath -Encoding ASCII

# Verify ARM64 PE header, required Vulkan ICD exports, and zero non-system DLL dependencies
$dllOut = Join-Path $OutDir "vulkan_panfrost.dll"
$hdr = & dumpbin /nologo /headers $dllOut | Out-String
if ($hdr -notmatch "AA64 machine \(ARM64\)") {
    throw "vulkan_panfrost.dll is NOT ARM64!"
}
$exp = & dumpbin /nologo /exports $dllOut | Out-String
if ($exp -notmatch "vk_icdGetInstanceProcAddr") {
    throw "vulkan_panfrost.dll missing vk_icdGetInstanceProcAddr export!"
}
$dump = & dumpbin /nologo /dependents $dllOut
if ($LASTEXITCODE -ne 0) { throw "dumpbin /dependents failed" }
$deps = $dump | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^[^\s\\/]+\.dll$' }
if (-not $deps) { throw "No DLL imports parsed from dumpbin" }
Write-Host "Imported DLLs: $($deps -join ', ')"
$badDeps = $deps | Where-Object { $_ -notmatch "^(GDI32|KERNEL32|USER32|ADVAPI32|NTDLL|WS2_32|OLE32|SHELL32|API-MS-WIN-.*)\.dll$" }
if ($badDeps) {
    throw "vulkan_panfrost.dll has unexpected non-system DLL dependencies: $($badDeps -join ', ')"
}
Write-Host "SUCCESS: Built self-contained verified ARM64 vulkan_panfrost.dll -> $OutDir"
Get-ChildItem $OutDir
