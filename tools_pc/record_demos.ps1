# record_demos.ps1 -- guided pad-demo recording session for the demo harness
# (tools_pc/demobatch.sh), Windows PowerShell version of record_demos.sh.
# Walks the standard demo set one level at a time: shows what to play,
# launches the level with input recording on, then asks keep / redo / skip.
# Pad only: mouse input is not recorded.
#
#   powershell -ExecutionPolicy Bypass -File record_demos.ps1 -Dir <game dir> [-Secs 90] [-Only dam,statue] [-Force]
#
# Demos land in <game dir>\demos\<name>.demo (+ .meta, same format as
# levelbench.sh --record). Personal input recordings: gitignored, never
# committed. Existing demos are skipped unless -Force, so an interrupted
# session can simply be re-run.
param(
    [Parameter(Mandatory = $true)][string]$Dir,
    [int]$Secs = 90,
    [string[]]$Only = @(),
    [switch]$Force
)
$ErrorActionPreference = 'Stop'
$Dir = (Resolve-Path $Dir).Path
$exe = Join-Path $Dir 'ge007.x86_64.exe'
if (-not (Test-Path $exe)) { throw "no ge007.x86_64.exe in $Dir" }
$demos = Join-Path $Dir 'demos'
New-Item -ItemType Directory -Force -Path $demos | Out-Null
$seed = '0123456789abcdef'
$md5 = (Get-FileHash -Algorithm MD5 $exe).Hash.ToLower().Substring(0, 8)
if ($Only.Count -eq 1 -and $Only[0] -like '*,*') { $Only = $Only[0].Split(',') }

$list = @(
    @('dam',      33, 'Fight along the dam road and the first guard towers; do NOT go through the gate (a missed gate soft-locks replays).'),
    @('facility', 34, 'Vent drop, toilets, then fight down the first corridors (lots of guards, doors).'),
    @('archives', 24, 'Get akimbo / rockets if you can and fire rockets near your feet and at walls (D545 re-check).'),
    @('statue',   22, 'Head out across the park toward the statue; shoot guards at distance (far textures, fog).'),
    @('jungle',   37, 'Move along the jungle path; turn and strafe a lot (outdoor motion, interpolation feel).'),
    @('cradle',   41, 'Cross the catwalks, fight on them; look down/around the platforms.')
)

function Record-One($name, $lvl) {
    $demo = Join-Path $demos "$name.demo"
    $start = Get-Date
    $vars = @{ GE_QUITFRAME = [string]($Secs * 60); GE_RSEED = $seed; GE_INPUTRECORD = $demo }
    foreach ($k in $vars.Keys) { Set-Item "env:$k" $vars[$k] }
    try {
        $p = Start-Process -FilePath $exe -ArgumentList ('-level_{0:D2}' -f $lvl) -WorkingDirectory $Dir -PassThru
        if (-not $p.WaitForExit(($Secs + 90) * 1000)) {
            Write-Host '   game did not quit in time; stopping it'
            $p.Kill()
        }
    } finally {
        foreach ($k in $vars.Keys) { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
    }
    @("level=$('{0:D2}' -f $lvl)", "secs=$Secs", "seed=$seed", "binary_md5=$md5",
      "recorded=$(Get-Date -Format s)", 'script=none') |
        Set-Content -Encoding Ascii "$demo.meta"
    $crash = Join-Path $Dir 'ge007.crash.log'
    return ((Test-Path $crash) -and ((Get-Item $crash).LastWriteTime -gt $start))
}

Write-Host "Guided demo recording: $($list.Count) levels, ${Secs}s each, into $demos"
Write-Host 'Pad only. Skip the intro with a button. No pause, no F10. The game quits by itself.'
foreach ($e in $list) {
    $name, $lvl, $what = $e
    if ($Only.Count -gt 0 -and $Only -notcontains $name) { continue }
    $demo = Join-Path $demos "$name.demo"
    # A demo counts as recorded only if it has its .meta and at least 80% of
    # the expected reads (~60 per second); shorter ones were cut off.
    $reads = 0; if (Test-Path $demo) { $reads = @(Get-Content $demo).Count }
    if ((Test-Path "$demo.meta") -and $reads -ge $Secs * 48 -and -not $Force) {
        Write-Host "`n== ${name}: already recorded (use -Force to redo), skipping"; continue
    }
    while ($true) {
        Write-Host "`n== $name (level $lvl): $what"
        $a = Read-Host '   Enter = record, s = skip, q = quit'
        if ($a -eq 's') { break }
        if ($a -eq 'q') { Write-Host 'stopped'; exit 0 }
        $crashed = Record-One $name $lvl
        $lines = @(Get-Content $demo -ErrorAction SilentlyContinue)
        $moves = @($lines | Where-Object { $f = $_ -split ' '; $f[0] -ne '0' -or $f[1] -ne '0' -or $f[2] -ne '0' }).Count
        Write-Host "   recorded: $($lines.Count) reads, $moves with input"
        if ($crashed) { Write-Host '   CRASH LOG present (ge007.crash.log) - keep it for me' }
        if ($moves -eq 0) { Write-Host '   !! no pad input captured - is the pad connected?' }
        $a = Read-Host '   k = keep, r = redo'
        if ($a -eq 'r') { Remove-Item -Force -ErrorAction SilentlyContinue $demo, "$demo.meta"; continue }
        break
    }
}
Write-Host "`nDone. Demos:"
Get-ChildItem $demos -Filter *.demo | ForEach-Object { Write-Host "  $($_.Name)" }
