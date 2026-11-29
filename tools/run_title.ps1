<#
.SYNOPSIS
  One crash-loop round: build, relink a dumped title, run it, show where it stopped.

.DESCRIPTION
  Expects a title folder laid out like games/<Title>/uroot/ (the dump: eboot.bin, sce_module/*.prx,
  other *.prx). Missing ELFs are unwrapped next to uroot/ with tools/self_to_elf.py
  (eboot.elf, <module>.elf). Every unwrapped module is linked with --module, /app0 is uroot/.
  The title runs from build/bin (next to the native DLLs) with a timeout; the tail of its
  stdout/stderr and the exit code are printed. Exit code of this script: 0 if the title ran
  and exited 0, 1 on build/relink failure, 2 if the title failed or timed out.

.EXAMPLE
  powershell -File tools/run_title.ps1 -Title games/ExtractedGame
  powershell -File tools/run_title.ps1 -Title games/ExtractedGame -NoBuild -TimeoutSeconds 60
  powershell -File tools/run_title.ps1 -Title games/ExtractedGame -Release   # optimized build in build-release/
  powershell -File tools/run_title.ps1 -Title games/ExtractedGame -NoBuild -Survey  # list many blockers

  -Survey runs the title with PS4RL_SURVEY=1 (docs/survey.md): unimplemented functions and
  unresolved imports return a failure value instead of aborting, and the summary of every one
  that was called is printed at the end. Only its first entry is reliable. A survey run is not
  recorded in the README progress table.
#>
param(
    [Parameter(Mandatory = $true)][string]$Title,
    [switch]$NoBuild,
    [switch]$Release,
    [int]$TimeoutSeconds = 60,
    [switch]$Survey,
    [string]$MinGwBin = "C:\msys64\ucrt64\bin"
)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Test-Path $MinGwBin) { $env:PATH = "$MinGwBin;" + $env:PATH }  # its libstdc++ must win (AGENTS.md §5)

$titleDir = (Resolve-Path $Title).Path
$uroot = Join-Path $titleDir "uroot"
if (-not (Test-Path $uroot)) { "no uroot/ folder in $titleDir"; exit 1 }

# ---- 1. ELFs (unwrap what is missing) ------------------------------------------------------
$selfs = @(Get-Item (Join-Path $uroot "eboot.bin"))
$selfs += Get-ChildItem $uroot -Filter *.prx -File
if (Test-Path (Join-Path $uroot "sce_module")) { $selfs += Get-ChildItem (Join-Path $uroot "sce_module") -Filter *.prx -File }
$modules = @()
foreach ($s in $selfs) {
    $elf = Join-Path $titleDir ([IO.Path]::GetFileNameWithoutExtension($s.Name) + ".elf")
    if (-not (Test-Path $elf)) {
        python tools/self_to_elf.py $s.FullName $elf | Out-Null
        if ($LASTEXITCODE -ne 0) { "cannot unwrap $($s.FullName)"; exit 1 }
    }
    if ($s.Name -ne "eboot.bin") { $modules += @("--module", $elf) }
}
$eboot = Join-Path $titleDir "eboot.elf"

# ---- 2. Build -------------------------------------------------------------------------------
$buildDir = if ($Release) { "build-release" } else { "build" }
if (-not $NoBuild) {
    if (-not (Test-Path (Join-Path $root "$buildDir\CMakeCache.txt"))) {
        $type = if ($Release) { "Release" } else { "Debug" }
        cmake -B $buildDir -G Ninja "-DCMAKE_BUILD_TYPE=$type" | Out-Null
    }
    $b = cmake --build $buildDir 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0) { "BUILD FAILED"; $b | Select-String "error" | Select-Object -First 15; exit 1 }
}

# ---- 3. Relink ------------------------------------------------------------------------------
$exe = Join-Path $root "$buildDir\bin\game.exe"
$r = & (Join-Path $root "$buildDir\bin\ps4-relinker.exe") $eboot -o $exe --app0 $uroot @modules 2>&1 | ForEach-Object { "$_" }
if ($LASTEXITCODE -ne 0) { "RELINK FAILED"; $r | Select-Object -Last 15; exit 1 }
$r | Where-Object { $_ -match '^patch sites|^PE:|bound statically|imported function\(s\)|have no native' }

# ---- 4. Run ---------------------------------------------------------------------------------
$out = Join-Path $env:TEMP "ps4rl_title_out.txt"
$err = Join-Path $env:TEMP "ps4rl_title_err.txt"
$env:PS4RL_STATS = '1'  # frame-rate / draw counts every 5 s (libSceGnmDriver)
$surveyFile = Join-Path $env:TEMP "ps4rl_survey.txt"
if ($Survey) {
    $env:PS4RL_SURVEY = '1'
    $env:PS4RL_SURVEY_FILE = $surveyFile
    Remove-Item $surveyFile -ErrorAction SilentlyContinue
} else {
    Remove-Item Env:PS4RL_SURVEY -ErrorAction SilentlyContinue  # a normal run always aborts loudly
}
$p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -NoNewWindow -PassThru `
    -RedirectStandardOutput $out -RedirectStandardError $err
$null = $p.Handle  # keep the handle so ExitCode stays readable
$timedOut = -not $p.WaitForExit($TimeoutSeconds * 1000)
if ($timedOut) { $p.Kill(); $p.WaitForExit() }
"--- run: " + $(if ($timedOut) { "TIMEOUT after $TimeoutSeconds s (killed)" } else { "exit 0x{0:X8}" -f $p.ExitCode })
"--- stdout (tail)"; Get-Content $out -Tail 15
"--- stderr (tail)"; Get-Content $err -Tail 25

if ($Survey) {
    "--- survey summary ($surveyFile)"
    if (Test-Path $surveyFile) { Get-Content $surveyFile } else { "(no summary written)" }
    if ($timedOut -or $p.ExitCode -ne 0) { exit 2 }
    exit 0
}

# ---- 5. Progress (README "Title progress") --------------------------------------------------
$stop = Get-Content $err | Select-String -Pattern 'UNIMPLEMENTED: (\S+)' | Select-Object -First 1
$stoppedAt = if ($stop) { $stop.Matches[0].Groups[1].Value } elseif ($timedOut) { "timeout after $TimeoutSeconds s" } elseif ($p.ExitCode -ne 0) { "exit 0x{0:X8}" -f $p.ExitCode } else { "" }
$progressModules = @()
for ($i = 0; $i -lt $modules.Count; $i += 2) { $progressModules += @("--module", $modules[$i + 1]) }
python tools/title_progress.py measure --relinker (Join-Path $root "$buildDir\bin\ps4-relinker.exe") --elf $eboot @progressModules --stopped-at "$stoppedAt"
if ($LASTEXITCODE -ne 0) { "title_progress.py failed (README progress not updated)" }
if ($timedOut -or $p.ExitCode -ne 0) { exit 2 }
exit 0
