# pdrive.ps1 -- player-realistic driver for the v0.7.0 chaos sign-off (docs/dev/notes/CHAOS-SIGNOFF-v070.md).
# Launches the game the way Explorer does (no args, no GE_* env, no stdio), drives it with OS-level
# SendInput keyboard/mouse at human timing, takes F12 shots (the player screenshot key), and records
# what it did. Observation only: the game log, crash log, shots, working set, file states.
#
#   powershell -ExecutionPolicy Bypass -File pdrive.ps1 -Game <dir with ge007.x86_64.exe> -Script <steps.txt> -Out <dir>
#
# Step language (one per line, # comments):
#   launch                 start the exe (no args) and wait for its window
#   wait <ms>              sleep
#   key <Name> [holdms]    tap a key (scancode SendInput); Names below
#   hold <Name> <ms>       hold a key
#   combo <A>+<B>[+<C>]    press in order, release in reverse (e.g. combo Alt+F4, combo Alt+Tab)
#   click [left|right] [holdms]
#   move <dx> <dy> [steps] [stepms]   relative mouse motion
#   wheel <delta>
#   shot <name>            F12, then rename the newest screenshots/shot_NNN.png to <seq>_<name>.png
#   oshot <name>           OS screen capture (for dialogs / when the game may not be drawing)
#   focus                  bring the game window to the foreground
#   minimize | restore | maximize
#   resize <w> <h>         window outer size
#   close                  WM_CLOSE (the window's X button)
#   expectexit <s>         wait up to <s> for the process to exit; record rc
#   rand <seed> <count> <minms> <maxms> <keyset>   random taps from a comma list of key names
#   dialogs                press Enter on any dialog window the process owns (after an oshot)
#   log <text>
#   point <gx> <gy>        put the pointer on front-end UI coords (440x330 space, mapped across the
#                          centred 4:3 region of the client area; the menu crosshair follows it)
#   waitlog <regex> <s>    wait up to <s> for <regex> in data/ge007.log; logs WAITLOG ok / MISS
param([Parameter(Mandatory)][string]$Game, [Parameter(Mandatory)][string]$Script, [Parameter(Mandatory)][string]$Out,
      [string]$Exe = "ge007.x86_64.exe")
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$stepLog = Join-Path $Out "steps.log"; $memCsv = Join-Path $Out "mem.csv"
"t_ms,working_set_mb,private_mb,handles" | Set-Content $memCsv

Add-Type -ReferencedAssemblies System.Drawing,System.Windows.Forms @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class PD {
  [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit)] public struct U { [FieldOffset(0)] public MOUSEINPUT mi; [FieldOffset(0)] public KEYBDINPUT ki; }
  [StructLayout(LayoutKind.Sequential)] public struct INPUT { public uint type; public U u; }
  [DllImport("user32.dll", SetLastError=true)] static extern uint SendInput(uint n, INPUT[] i, int cb);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hh, bool r);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int x, y; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  // front-end UI point (440x330) -> screen, across the centred 4:3 region of the client area
  public static bool PointUi(IntPtr h, double gx, double gy) {
    RECT r; if (!GetClientRect(h, out r)) return false;
    double w = r.r - r.l, hh = r.b - r.t; if (w <= 0 || hh <= 0) return false;
    double vw = w, vh = hh, ox = 0, oy = 0;
    if (w / hh > 4.0 / 3.0) { vw = hh * 4.0 / 3.0; ox = (w - vw) / 2; } else { vh = w * 3.0 / 4.0; oy = (hh - vh) / 2; }
    POINT p; p.x = (int)(ox + gx / 440.0 * vw); p.y = (int)(oy + gy / 330.0 * vh);
    if (!ClientToScreen(h, ref p)) return false;
    return SetCursorPos(p.x, p.y); }
  // a player's pointer is over their window: if it is outside, put it at the centre
  public static bool PointerInto(IntPtr h) {
    RECT r; POINT p; if (!GetWindowRect(h, out r) || !GetCursorPos(out p)) return false;
    if (p.x > r.l + 8 && p.x < r.r - 8 && p.y > r.t + 32 && p.y < r.b - 8) return false;
    SetCursorPos((r.l + r.r) / 2, (r.t + r.b) / 2); return true; }
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  public static int Size() { return Marshal.SizeOf(typeof(INPUT)); }
  public static uint Key(ushort scan, bool ext, bool up) {
    INPUT[] a = new INPUT[1]; a[0].type = 1; a[0].u.ki.wScan = scan;
    a[0].u.ki.dwFlags = 0x8u | (ext ? 0x1u : 0u) | (up ? 0x2u : 0u);
    return SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
  }
  public static uint Mouse(int dx, int dy, uint flags, uint data) {
    INPUT[] a = new INPUT[1]; a[0].type = 0; a[0].u.mi.dx = dx; a[0].u.mi.dy = dy; a[0].u.mi.dwFlags = flags; a[0].u.mi.mouseData = data;
    return SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
  }
  // top-level visible windows of a process: "hwnd|class|title" lines
  public static string Windows(uint pid) {
    StringBuilder all = new StringBuilder();
    EnumWindows(delegate(IntPtr h, IntPtr l) {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h)) {
        StringBuilder c = new StringBuilder(256), t = new StringBuilder(256);
        GetClassName(h, c, 256); GetWindowText(h, t, 256);
        all.Append(h.ToInt64()).Append('|').Append(c).Append('|').Append(t).Append('\n');
      }
      return true; }, IntPtr.Zero);
    return all.ToString();
  }
}
"@
if ([PD]::Size() -ne 40) { throw "INPUT struct is $([PD]::Size()) bytes, need 40" }

# scancodes (set 1); E = extended
$Scan = @{
  W=0x11; A=0x1E; S=0x1F; D=0x20; E=0x12; Q=0x10; R=0x13; F=0x21; X=0x2D; Z=0x2C; Space=0x39; Return=0x1C; Enter=0x1C;
  Tab=0x0F; Escape=0x01; Esc=0x01; Backspace=0x0E; LShift=0x2A; LCtrl=0x1D; Alt=0x38;
  F4=0x3E; F10=0x44; F11=0x57; F12=0x58; '1'=0x02; '2'=0x03; '3'=0x04;
  Up=0xE048; Down=0xE050; Left=0xE04B; Right=0xE04D; Win=0xE05B
}
$sw = [Diagnostics.Stopwatch]::StartNew()
$script:proc = $null; $script:hwnd = [IntPtr]::Zero; $script:seq = 0; $script:lastMem = -60000
function Log([string]$m) { $line = ("{0,8} {1}" -f $sw.ElapsedMilliseconds, $m); Add-Content $stepLog $line; Write-Host $line }
function KeyTap([string]$n, [int]$holdMs = 60) {
  if (-not $Scan.ContainsKey($n)) { throw "unknown key $n" }
  $s = $Scan[$n]; $ext = $s -gt 0xFF; $code = [uint16]($s -band 0xFF)
  [void][PD]::Key($code, $ext, $false); Start-Sleep -Milliseconds $holdMs; [void][PD]::Key($code, $ext, $true)
}
function KeyDown([string]$n) { $s = $Scan[$n]; [void][PD]::Key([uint16]($s -band 0xFF), ($s -gt 0xFF), $false) }
function KeyUp([string]$n)   { $s = $Scan[$n]; [void][PD]::Key([uint16]($s -band 0xFF), ($s -gt 0xFF), $true) }
function GameWin {
  if (-not $script:proc -or $script:proc.HasExited) { return [IntPtr]::Zero }
  $script:proc.Refresh(); return $script:proc.MainWindowHandle
}
function EnsureFocus([string]$why) {
  $h = GameWin; if ($h -eq [IntPtr]::Zero) { return }
  if ([PD]::GetForegroundWindow() -ne $h) {
    KeyTap Alt 10   # an Alt tap lets SetForegroundWindow succeed from a background process
    [void][PD]::SetForegroundWindow($h); Start-Sleep -Milliseconds 150
    $ok = [PD]::GetForegroundWindow() -eq $h
    Log "FOCUS-RESTORE before '$why' -> $(if ($ok) {'ok'} else {'FAILED'})"
  }
}
function SampleMem([bool]$force = $false) {
  if (-not $script:proc -or $script:proc.HasExited) { return }
  if ($force -or ($sw.ElapsedMilliseconds - $script:lastMem) -ge 60000) {
    $script:proc.Refresh(); $script:lastMem = $sw.ElapsedMilliseconds
    "{0},{1:N1},{2:N1},{3}" -f $sw.ElapsedMilliseconds, ($script:proc.WorkingSet64/1MB), ($script:proc.PrivateMemorySize64/1MB), $script:proc.HandleCount |
      ForEach-Object { $_ -replace ',(?=\d{3}\b)', '' } | Add-Content $memCsv
  }
}
function OsShot([string]$name) {
  $script:seq++; $f = Join-Path $Out ("{0:D3}_{1}.os.png" -f $script:seq, $name)
  $b = [Windows.Forms.SystemInformation]::VirtualScreen
  $bmp = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size); $bmp.Save($f, [Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $bmp.Dispose()
  Log "oshot $f"
}
function GameShot([string]$name) {
  $dir = Join-Path $Game "screenshots"
  $before = @(); if (Test-Path $dir) { $before = @(Get-ChildItem $dir -Filter *.png | ForEach-Object Name) }
  EnsureFocus "shot $name"; KeyTap F12 60
  $deadline = $sw.ElapsedMilliseconds + 4000; $new = $null
  while ($sw.ElapsedMilliseconds -lt $deadline -and -not $new) {
    Start-Sleep -Milliseconds 200
    if (Test-Path $dir) { $new = Get-ChildItem $dir -Filter *.png | Where-Object { $before -notcontains $_.Name } | Sort-Object LastWriteTime | Select-Object -Last 1 }
  }
  $script:seq++
  if ($new) { $dst = Join-Path $Out ("{0:D3}_{1}.png" -f $script:seq, $name); Copy-Item $new.FullName $dst; Log "shot $name -> $dst" }
  else { Log "shot $name -> NO FILE (game not drawing / not focused / not running)"; OsShot "$name-fallback" }
}

Log "pdrive start game=$Game script=$Script"
foreach ($raw in Get-Content $Script) {
  $line = ($raw -replace '#.*$', '').Trim(); if (-not $line) { continue }
  $p = $line -split '\s+'; $cmd = $p[0].ToLower()
  SampleMem
  if ($cmd -eq 'relaunch') { if ($script:proc -and -not $script:proc.HasExited) { continue }
    Log "relaunch: previous process exited rc=$(if ($script:proc) { $script:proc.ExitCode } else { 'n/a' })"; $cmd = 'launch' }
  if ($script:proc -and $script:proc.HasExited -and $cmd -notin @('launch','expectexit','log','wait','oshot')) {
    Log "SKIP '$line' (process exited rc=$($script:proc.ExitCode))"; continue
  }
  switch ($cmd) {
    'launch' {
      # F10 > Restart Game relaunches the game as a NEW process this driver does not own: close strays
      $exeFull = (Join-Path $Game $Exe)
      Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exeFull -and (-not $script:proc -or $_.Id -ne $script:proc.Id) } | ForEach-Object { Log "closing a stray instance pid=$($_.Id) (a self-relaunch via F10 Restart Game)"; $_.Kill() }
      $psi = New-Object Diagnostics.ProcessStartInfo (Join-Path $Game $Exe)
      $psi.WorkingDirectory = $Game; $psi.UseShellExecute = $true   # Explorer-style: no stdio, no args
      $script:proc = [Diagnostics.Process]::Start($psi)
      $t0 = $sw.ElapsedMilliseconds
      while ((GameWin) -eq [IntPtr]::Zero -and -not $script:proc.HasExited -and ($sw.ElapsedMilliseconds - $t0) -lt 180000) { Start-Sleep -Milliseconds 250 }
      Log "launch pid=$($script:proc.Id) window=$(GameWin) after $($sw.ElapsedMilliseconds - $t0) ms"
      SampleMem $true
    }
    'wait'   { Start-Sleep -Milliseconds ([int]$p[1]) }
    'key'    { EnsureFocus $line; KeyTap $p[1] ($(if ($p.Count -gt 2) {[int]$p[2]} else {60})); Log $line }
    'hold'   { EnsureFocus $line; KeyDown $p[1]; Start-Sleep -Milliseconds ([int]$p[2]); KeyUp $p[1]; Log $line }
    'combo'  { EnsureFocus $line; $ks = $p[1] -split '\+'; foreach ($k in $ks) { KeyDown $k; Start-Sleep -Milliseconds 40 }
               [array]::Reverse($ks); foreach ($k in $ks) { KeyUp $k; Start-Sleep -Milliseconds 20 }; Log $line }
    'click'  { EnsureFocus $line; if ([PD]::PointerInto((GameWin))) { Log "pointer moved into the window" }; $btn = $(if ($p.Count -gt 1) {$p[1]} else {'left'}); $hold = $(if ($p.Count -gt 2) {[int]$p[2]} else {60})
               $dn,$up = $(if ($btn -eq 'right') {0x8,0x10} else {0x2,0x4})
               [void][PD]::Mouse(0,0,$dn,0); Start-Sleep -Milliseconds $hold; [void][PD]::Mouse(0,0,$up,0); Log $line }
    'move'   { EnsureFocus $line; $n = $(if ($p.Count -gt 3) {[int]$p[3]} else {20}); $ms = $(if ($p.Count -gt 4) {[int]$p[4]} else {8})
               $dx = [int]$p[1]; $dy = [int]$p[2]
               for ($i = 0; $i -lt $n; $i++) { [void][PD]::Mouse([int]($dx/$n), [int]($dy/$n), 0x1, 0); Start-Sleep -Milliseconds $ms }; Log $line }
    'wheel'  { EnsureFocus $line; [void][PD]::Mouse(0,0,0x800,[uint32]([int]$p[1] -band 0xFFFFFFFF)); Log $line }
    'shot'   { GameShot $p[1] }
    'oshot'  { OsShot $p[1] }
    'focus'  { EnsureFocus 'focus'; Log 'focus' }
    'minimize' { [void][PD]::ShowWindow((GameWin), 6); Log 'minimize' }
    'restore'  { [void][PD]::ShowWindow((GameWin), 9); Log 'restore' }
    'maximize' { [void][PD]::ShowWindow((GameWin), 3); Log 'maximize' }
    'resize' { [void][PD]::MoveWindow((GameWin), 100, 60, [int]$p[1], [int]$p[2], $true); Log $line }
    'close'  { [void][PD]::PostMessage((GameWin), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Log 'close (WM_CLOSE)' }
    'dialogs' { if ($script:proc -and -not $script:proc.HasExited) {
                  $ws = [PD]::Windows([uint32]$script:proc.Id); Log ("windows: " + ($ws -replace "`n", ' ; '))
                  foreach ($w in ($ws -split "`n" | Where-Object { $_ -match '\|#32770\|' })) {
                    $h = [IntPtr][int64]($w -split '\|')[0]; [void][PD]::SetForegroundWindow($h); Start-Sleep -Milliseconds 200; KeyTap Return; Log "dialog dismissed: $w" } } }
    'expectexit' {
      $ok = $script:proc.WaitForExit([int]$p[1] * 1000)
      if ($ok) { Log "EXIT rc=$($script:proc.ExitCode)"; $script:seq++; $gl = Join-Path $Game 'data\ge007.log'; if (Test-Path $gl) { Copy-Item $gl (Join-Path $Out ("{0:D3}_exit.ge007.log" -f $script:seq)) } } else { Log "NO-EXIT after $($p[1]) s (hang?)"; OsShot 'noexit'; try { $script:proc.Kill(); Log "killed the stuck process so the next launch starts alone" } catch {} }
    }
    'rand' {
      $rng = New-Object Random ([int]$p[1]); $count = [int]$p[2]; $lo = [int]$p[3]; $hi = [int]$p[4]; $set = $p[5] -split ','
      Log "rand seed=$($p[1]) count=$count keys=$($p[5])"
      for ($i = 0; $i -lt $count; $i++) {
        if ($script:proc.HasExited) { Log "rand stopped at ${i}: process exited rc=$($script:proc.ExitCode)"; break }
        $k = $set[$rng.Next($set.Count)]; EnsureFocus "rand $i"
        if ($k -eq 'LMB') { [void][PD]::PointerInto((GameWin)); [void][PD]::Mouse(0,0,0x2,0); Start-Sleep -Milliseconds 50; [void][PD]::Mouse(0,0,0x4,0) }
        elseif ($k -eq 'MOUSE') { [void][PD]::Mouse($rng.Next(-300,301), $rng.Next(-150,151), 0x1, 0) }
        else { KeyTap $k ($rng.Next(40, 160)) }
        Add-Content $stepLog ("{0,8}   rand[{1}] {2}" -f $sw.ElapsedMilliseconds, $i, $k)
        Start-Sleep -Milliseconds ($rng.Next($lo, $hi + 1)); SampleMem
      }
    }
    'point'  { EnsureFocus $line; $ok = [PD]::PointUi((GameWin), [double]$p[1], [double]$p[2])
               [void][PD]::Mouse(1,0,0x1,0); Start-Sleep -Milliseconds 30; [void][PD]::Mouse(-1,0,0x1,0)   # a real motion event for SDL
               Log "$line -> $(if ($ok) {'ok'} else {'FAILED'})" }
    'waitlog' {
      $re = $p[1]; $lim = [int]$p[2] * 1000; $t1 = $sw.ElapsedMilliseconds; $hit = $false; $lf = Join-Path $Game 'data\ge007.log'
      while (($sw.ElapsedMilliseconds - $t1) -lt $lim) {
        if ((Test-Path $lf) -and (Select-String -Quiet -Path $lf -Pattern $re)) { $hit = $true; break }
        if ($script:proc.HasExited) { break }
        Start-Sleep -Milliseconds 500 }
      if ($hit) { Log "WAITLOG ok '$re' after $($sw.ElapsedMilliseconds - $t1) ms" } else { Log "WAITLOG MISS '$re' after $($sw.ElapsedMilliseconds - $t1) ms (exited=$($script:proc.HasExited))" } }
    'log'    { Log ("NOTE " + ($p[1..($p.Count-1)] -join ' ')) }
    default  { Log "UNKNOWN STEP '$line'" }
  }
}
Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Join-Path $Game $Exe) -and (-not $script:proc -or $script:proc.HasExited -or $_.Id -ne $script:proc.Id) } | ForEach-Object { Log "end: closing a stray instance pid=$($_.Id)"; $_.Kill() }
SampleMem $true
# collect artefacts
foreach ($f in @('data\ge007.log','data\ge007.ini','data\ge007.eep','data\ge007.eep.emulator.bak','ge007.crash.log')) {
  $src = Join-Path $Game $f; if (Test-Path $src) { Copy-Item $src (Join-Path $Out ((Split-Path $f -Leaf) + '.after')) }
}
$alive = $script:proc -and -not $script:proc.HasExited
Log "pdrive end; process $(if ($alive) {'STILL RUNNING (left for the caller)'} elseif ($script:proc) {"exited rc=$($script:proc.ExitCode)"} else {'never launched'})"
