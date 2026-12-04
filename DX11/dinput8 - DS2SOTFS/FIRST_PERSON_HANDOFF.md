# DS2 SOTFS first person - handoff (2026-09-25)

Source: `dinput8\firstperson.cpp` (all first person code), `dinput8\dllmain.cpp` (config, V toggle,
50 ms camera thread). Not in git. Last good copy: scratchpad `firstperson.good.cpp`, and a
`firstperson.preNN.cpp` backup before every scripted edit (pre39 = before the last build).

Build: `MSBuild dinput8.sln -p:Configuration=Release -p:Platform=x64 -p:GenerateDebugInformation=false`
Deploy: copy `Release\DS2Configurator.dll` to `...\Game\DLLMods\` only while `DarkSoulsII` is not
running. Log: `DLLMods\DS2Configurator.log` (the `fp:`, `camera:`, `motion:` lines, every 0.5 s).
Config: `DLLMods\DS2Configurator.txt` (keys `First Person View`, `First Person FOV`, `Follow Rate` 0.150).

## What works (confirmed by him)
- V toggles first person / the original camera (foreground window only; the original mode is fully stock).
- Body faces the view; 8-way walking via the game's locked-on movement.
- Rolls, backsteps: the game's own (the old SetFacing detour that sent every roll right is removed).
- Sprint (speed from the camera stub's position deltas; hold time from PlayerDodgeCtrl +0x10/+0x14).
- Head and helmet hidden (NaN at player+0x83C).
- Camera pinned to the head bone ("appears to be on his head now").
- Body motion smooth ("the body moves very smoothly now") - from easing animation param 7.
- Separate `First Person FOV`.

## The one open problem
Moving AND turning the mouse at the same time makes the camera jerk. His exact words:
"move, don't touch camera = amazing; camera, don't move = amazing; both at once = awful";
"if I hold W and A then move the cam, it jerks the cam every single time I move the mouse".
Video `F:\Cursor Projects\NewTest925.mp4`, frames 284-288: during a steady pan the near pillar and
the far arch shift by different amounts for a frame and spring back = a sideways camera
POSITION lurch, not a rotation glitch. The camera record (`camera:` log line) shows 0 turn
reversals, tilt < 2 deg/frame, position steps of 24-35 mm/frame with spikes to 50-94 mm.

### Tried for it and did NOT fix it (do not repeat)
- Easing the body's heading behind the view (body swung across the screen - his video 151932.mp4).
- World-space eye easing (felt like input lag - "AWFUL").
- Velocity easing at the locked-on hand-off (exe+0x389366), world then heading-relative; now NOT installed.
- Keys from the game's own heading (xmm14, layout 1 = conjugated xyzw, proven 0.000 rad error) - installed, did not help.
- Sideways head offset forced to 0 - installed, did not help.
- CamTail (re-seat the camera after the turn at exe+0x4A0CF9) - NEVER RUNS (tail calls 0): that path is not the first person camera's.

### Best next step
Bisect our own code first (memory rule "bisect-your-own-code-first"). Add one config key per
first-person piece (head pin offsets, boom compensation, arm carry, look-at-from-body, walk-angle
easing, forced strafe) and have him flip them in ONE session while holding W+A and turning.
Prime suspects: the eye offset is built from his body matrix (vf+0x138 at exe+0x49B8DC) BEFORE the
camera applies this frame's turn, so the eye point runs a frame behind the view; and the boom
compensation in PivotLookAt uses last frame's view direction. Find where the first person camera
actually finalizes its position (not exe+0x4A0CF9) and correct the eye point there.

## Hooks installed (all found by signature at runtime)
| Site | What |
|---|---|
| exe+0x38A470 (PlayerTurnCtrl slot 4) | NoteTurnSelf: facing, head camera params, stance, sprint, roll latch |
| exe+0x38E440 / +0x38E5D0 | dodge setters -> roll latch |
| exe+0x49B92C (0x45 bytes) | PivotLookAt: look point = his eye (pinned), boom cancelled, speed measured |
| exe+0x49B9AC (31 bytes) | PivotArm: camera arm carried rigidly with the look point |
| exe+0x386FBE | movement branch: force the locked-on path; MoveDecide builds the key direction |
| exe+0x363E9B / +0x36409B | walk-angle anim param 7 from the keys, eased (the body-smoothness fix) |
| exe+0x398A18 | head look-at IK held straight ahead in first person |
| exe+0x4A0CF9 | CamTail - installed but never executes |

Camera param block = cameraPtr+0xD30: +0x04 FOV, +0x0C side, +0x10 height, +0x14 forward, +0x18 distance.
Camera object fields (only valid inside the stubs, rbx): +0x650 pivot, +0x660 look, +0x670 position,
+0x680 orbit point, +0x610..+0x640 his body matrix copy.

## His rules for this work
Never ask about frame rate. Never drive his game or take his screen. Do not ask him to test
until a fix is proven; he has said he will not test again until it is. Plain American English.
One change per build, with a log counter proving it ran.
