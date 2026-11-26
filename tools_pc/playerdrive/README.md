# playerdrive: player-realistic release chaos and menu-driven level coverage

The release gate's game tiers (`verify.sh`, `release_gate.sh`, `artifact_gates.sh`) launch levels
with `-level_NN` and inject input inside the game. These tools do neither. They start the game the
way a player does: no arguments, no `GE_*` environment. They drive it with real OS input events and
judge only what a player could also see: the game log, F12 screenshots, the exit code and the crash log.

| File | Platform | Input path |
|---|---|---|
| `pdrive.ps1` | Windows | `SendInput` (scancodes, mouse) |
| `pdrive_posix.py` | macOS | CoreGraphics `CGEventPost` (needs Accessibility for the caller; over ssh that is `/usr/libexec/sshd-keygen-wrapper`) |
| `pdrive_posix.py` | Linux | X11 XTest (needs a logged-in X11 desktop session; GNOME on Xorg, not Wayland) |

All of them read one step language (`launch`, `wait`, `key`, `hold`, `combo`, `click`, `move`,
`point`, `rand`, `shot`, `waitlog`, `minimize`/`restore`/`maximize`/`resize`, `close`,
`expectexit`, `relaunch`, `log`). The full list is in the header of `pdrive.ps1`, plus `cmdtab`
(app switch away) in `pdrive_posix.py`.

## Scripts

- `menu_levels.py`: generates the **menu-driven level sweep**. For each of the 20 solo missions:
  a fresh launch; Return through the boot screens, file select and mode select; then point the
  menu crosshair at the mission tile, "Agent" and the START tab and press A on each. The pass
  evidence is the game's own `STAGE <id> at frame` log line (`WAITLOG ok`). Then it skips the
  intro, takes F12 shots around a seeded burst of in-level input, and opens and closes F10, then quits with the window close button (the F10 hub remembers its
  cursor row in-level, so a key count to "Quit to Desktop" is not deterministic); the run expects `EXIT rc=0`. Needs every mission unlocked: stage the install with
  `stage_unlocked.py`.
- `p1.txt` (new player through to quit), `p7.txt` (seeded menu masher with relaunches), `f12t.txt`
  (F12 mashed across level → title transitions), `m1.txt` (window/focus chaos: app switch,
  minimize/restore, fullscreen, resize, Cmd+Q).

## Running

```sh
python3 tools_pc/playerdrive/stage_unlocked.py <install> <scratch>/ml        # throwaway copy, AllUnlocked = 1
python3 tools_pc/playerdrive/menu_levels.py > <scratch>/levels.txt
# Windows (must run in the logged-in desktop session, e.g. a schtasks /IT job):
powershell -ExecutionPolicy Bypass -File tools_pc/playerdrive/pdrive.ps1 -Game <scratch>/ml -Script <scratch>/levels.txt -Out <scratch>/out
# macOS / Linux (DISPLAY set on Linux):
python3 tools_pc/playerdrive/pdrive_posix.py <scratch>/ml <scratch>/levels.txt <scratch>/out
```

Verdict: `steps.log` has one `WAITLOG ok` and one `EXIT rc=0` per level, and no `ge007.crash.log`
exists. A `WAITLOG MISS` with the mission-select or briefing shot shows where the menu path
went wrong.

Keep the machine's screensaver and sleep off for the run. Synthetic input does not always count as
activity, and a locked screen eats the input.
