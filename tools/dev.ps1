<#
.SYNOPSIS
  Build and test inside the development container. Needs Docker Desktop running.
.EXAMPLE
  ./tools/dev.ps1 test        # release build and all tests
  ./tools/dev.ps1 asan        # AddressSanitizer and UndefinedBehaviorSanitizer
  ./tools/dev.ps1 tsan        # ThreadSanitizer
  ./tools/dev.ps1 clang       # the tests again, built with Clang
  ./tools/dev.ps1 fuzz 60     # fuzz the file parsers, seconds per target
  ./tools/dev.ps1 ci          # everything above, the memory gate and a CI lint
  ./tools/dev.ps1 bench --sizes 100,300 --queries 500
  ./tools/dev.ps1 shell
#>
param(
    [ValidateSet('image', 'test', 'debug', 'asan', 'tsan', 'clang', 'fuzz', 'ci', 'bench', 'shell')]
    [string]$Task = 'test',
    [Parameter(ValueFromRemainingArguments)]
    [string[]]$Rest
)

$root = Split-Path $PSScriptRoot -Parent
$image = 'road-router-dev'

# "image ls" prints nothing, without erroring, when the image is absent.
if ($Task -eq 'image' -or -not (docker image ls -q $image)) {
    docker build -f "$root/docker/dev.Dockerfile" -t $image "$root/docker"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    if ($Task -eq 'image') { exit 0 }
}

function Build-And-Test([string]$preset) {
    "cmake --preset $preset && cmake --build --preset $preset && ctest --preset $preset -j `$(nproc)"
}

$options = @('--rm', '--network', 'none', '-v', "${root}:/src", '-w', '/src')
if ($Task -eq 'ci') {
    # Each step runs as its own process so that one failure does not hide others.
    $shell = (Get-Process -Id $PID).Path
    $failed = @()
    foreach ($step in 'test', 'debug', 'asan', 'tsan', 'clang', 'fuzz') {
        Write-Host "=== $step"
        & $shell -NoProfile -File $PSCommandPath $step
        if ($LASTEXITCODE -ne 0) { $failed += $step }
    }
    Write-Host '=== memory gate'
    python "$root/tools/memory_gate.py"
    if ($LASTEXITCODE -ne 0) { $failed += 'memory gate' }
    if (docker image ls -q rhysd/actionlint) {
        Write-Host '=== workflow lint'
        docker run --rm --network none -v "${root}:/repo" -w /repo rhysd/actionlint .github/workflows/ci.yml
        if ($LASTEXITCODE -ne 0) { $failed += 'workflow lint' }
    } else {
        Write-Host '=== workflow lint skipped: rhysd/actionlint image not present'
    }
    if ($failed) { Write-Host "FAILED: $($failed -join ', ')"; exit 1 }
    Write-Host 'ALL CHECKS PASSED'
    exit 0
}

switch ($Task) {
    'shell' { docker run -it @options $image bash }
    'test'  { docker run @options $image sh -c (Build-And-Test 'release') }
    'debug' { docker run @options $image sh -c (Build-And-Test 'debug') }
    'asan'  { docker run @options $image sh -c (Build-And-Test 'asan') }
    # ThreadSanitizer needs to switch off address randomisation, which the
    # default seccomp profile forbids.
    'tsan'  { docker run @options --security-opt seccomp=unconfined $image setarch -R sh -c (Build-And-Test 'tsan') }
    'clang' { docker run @options $image sh -c (Build-And-Test 'clang') }
    'fuzz' {
        $seconds = if ($Rest) { [int]$Rest[0] } else { 30 }
        $seed = if ($Rest.Count -gt 1) { [int]$Rest[1] } else { 1 }
        docker run @options $image sh -c "cmake --preset fuzz && cmake --build --preset fuzz && sh tools/fuzz.sh $seconds $seed"
    }
    'bench' {
        # "$@" passes the extra arguments through without re-parsing them.
        $script = 'cmake --preset release >/dev/null && cmake --build --preset release >/dev/null && build/release/router_bench "$@"'
        docker run @options $image sh -c $script bench @Rest
    }
}
exit $LASTEXITCODE
