# DS2 SOTFS first person - handoff (2026-09-25)

## MP bar, December 30, 2026, late (newest)

INSTALLED as `DS2Configurator.dll` D2ACC6DE; the Early DLL is unchanged. NOT PLAYED. All tests pass outside the game (`runmana`, `runhud`, `runui`, `runreal`, `runwin`, `runarm`). Committed and pushed; the user began testing it the same evening. Backup: `Documents\Mod Backups\DS2 2026-12-30 before the MP bar`.

- **The switch:** HUD page, `MP Bar` (settings file `MP Bar`), off by default.
- **How (`mana.cpp`, its head has every offset):** the game still does the casting. Four of its functions are asked first: a cast begins, the spell leaves the hand, castings left, castings given back. MP are paid when the spell leaves the hand. Herbs give the game's own percentages (35, 50, 70), a bonfire all. Every other thing that restores castings does it too.
- **Castings follow the MP** (half the MP, half of each spell's castings). They are what the game saves, so MP survive a restart without a file of ours, to within half a casting of the spell with the most. No spell attuned: full after a restart.
- **How much:** 60 at attunement 1, 110 at 10, 190 at 20, 320 at 40, 420 at 60, 560 at 99, times what rings and hoods give for castings. Costs: `PRICES`, all 106 spells. `runmana.ps1 -Spells <list>` checks them against castings read from the player's own files; that list stays out of git. A hex that also takes souls still does.
- **The bar (`ManaBar` in `menu.cpp`):** the stamina bar's own pieces from `FE_HPgage_01`, the places and masks of the game's layout, the green part turned blue as it is read. Length, yellow part and its wait go by the game's own numbers for stamina. It goes with HUD Scale, Edge Margin and the layout of Health & Stamina. Status effects and the two small icons move one bar lower.
- **Not known:** how it looks over the real HUD in motion (its slide in and out goes by a clock beside the game's), and whether every spell pays once: one cast that leaves the hand several times would pay each time, as it would have used a casting each time. The log (`mana:` lines) shows each payment.
- The number by the spell icon is how many casts the MP allow (at most 99). The attunement menu still shows castings.
## State, December 29, 2026 (start here)
Installed: `DS2Configurator.dll` 02714868 (was 2C730F16), `Early\DS2ConfiguratorEarly.dll` 714093F5. Tested outside the game; the user has reported nothing on it yet, so its parts (Weapon Tilt, bow, armor out of view, pointer after Alt+Tab) count as **not played**. What it changed is under its build below.
Next: hear how those look in the game, then "The one open problem" further down. The larger project's handoff is linked below; its rules hold here too.

## Handoff, December 27, 2026 (read this first)
**Tested and installed December 27, 2026 (build 8122D0F6, was 4E8B0250), not seen in the game yet:**

- **Head in first person.** The player saw it again in 4E8B0250. The pieces of the head were learned from draws while the head
  bone was broken, but the game drops a whole face then, so it was never learned. Now they are learned from the poses
  (`HeadBones`, `SeePiece` in `PoseUpdate`): 3 frames, and again (`Relearn`) when a piece comes late or changes. The head is
  hidden only in draws for his own view. The older notes below about learning from draws and 60 frames no longer hold.
- **Tab** now always opens Equipment (`g_topSeen` is cleared), and does nothing in the character creator.
- **Build D7D85DBA (installed the same night, was 8122D0F6)** adds `DS2Configurator_StandAside(int on)` for the campaigns' level
  editor: while it is 1 the player is seen from outside, whatever camera is up. `realtest.cpp` covers it.
- **Build 15A9C3ED (installed December 28, 2026, was D7D85DBA, not played)** adds the page **Campaigns** (`CampaignsPage` in `menu.cpp`): play,
  edit or start a custom campaign. It shows only while `DS2Campaigns.dll` is loaded. When the level editor opens from it, the pointer stays with the editor (`AfterClose`).
- **Build 02714868 (installed December 29, 2026, was 2C730F16, not played)**: the user saw the pointer stuck in the middle again. Likely cause: a shop of the level editor's merchant that stood open with nobody there (fixed in `DS2Campaigns.dll`); not proven. This build only adds a line to the log (`Watch` in `window.cpp`): `mouse: the pointer has been in the middle of the screen for 3 s`, with what the game wanted, answered and had free, and whether our menu was open.
- **Build 2C730F16 (installed December 29, 2026, was 9FBD1D5A, not played)**, asked for after playing:
  - **Weapons pointed too low:** slider Viewmodel, **Weapon Tilt** (`weaponTilt`, 40 degrees up from where the arm holds it, -20 to 60). `Raise()` turns the weapon around its grip, two-handed too. Models face -z and blades run along -y; which weapon is in which hand comes from the slots.
  - **Bow too far left:** `BOW_SIDE` .06, `BOW_REST` .10, drawn straight back along the view; the arrow lies on the line of sight.
  - **Armor in view while walking:** the body hangs .08 lower and .14 further back (`CLEAR_UNDER`, `CLEAR_BACK`), and is back in place when he looks down. Of 389 armor pieces 83 were in view before and 1 is now, looking level.
  - **Pointer stuck in the middle after Alt+Tab** (`window.cpp`): it should be gone; tested with `runwin.ps1`, not in the game.
  - **Esc in the creator's boxes** (`Hud::InCreatorsBox`, `controls.cpp`).
  - **Campaigns page:** Editor Field of View, and Editor Controls: every key of the level editor (`EditorKeysPage` in `menu.cpp`; the editor keeps them, `CampaignsMenu_SetKey`). With an older `DS2Campaigns.dll` these two rows are not there.
  - New test `runarm.ps1` (`armtest.cpp`): where weapon, bow, arrow and body are, seen from the eyes.
- **Build 9FBD1D5A (installed December 28, 2026, was AE8B0887, played)**: whoever said yes to Recommended Controls gets them on every new save, profile and campaign by itself; `E` is Confirm too (picking up,
  messages); mouse sensitivity is one above the lowest (option byte +0x14 = 10). `controls.cpp`, the page that asks in `menu.cpp`, tests in `realtest.cpp`.
- **Build AE8B0887 (installed December 28, 2026, was ED892220, played)**: the reticle is drawn only while the game shows its HUD, and never over the level editor
  (the user: "reticle should only be visible if other hud elements are visible"). The game counts how many times over each element is hidden (scene + 0x18: 0x505D30 up, 0x505D20 down)
  and draws it only at 0 or less; `Hud::Shown()` asks for the bars, the equipment and the souls. Log: `hud: on screen` / `hud: off screen, and the reticle with it`.
- **Build ED892220 (installed December 28, 2026, was 15A9C3ED, played)**: the menu also opens over the level editor (`over` in `Begin`), unless something is typed or dragged there
  (`CampaignsMenu_Editing`); `DS2Configurator_MenuOpen` tells the editor to wait. Needs the `DS2Campaigns.dll` of the same day: with an older one the page is not shown. `uitest.cpp` covers it.
- **Tests are in `tests`** now. `build.ps1` first (makes `tests\build\DS2Configurator.dll`), then `runreal.ps1` (the game's own
  code, mapped but not started), `runhud.ps1`, `runwin.ps1`, `runui.ps1` (these two need the installed settings file). All passed.
- **Next:** let the player look at first person, their shadow, the character
  creator and the equipment screen, then read the `head:` lines in `DLLMods\DS2Configurator.log`.
- **The larger project** (custom campaigns and the in-game editor), the user's rules and how to work:
  https://github.com/Desgeras2/D3-Loader/blob/dr2otr/level-editor-plan/DX9/DX964%20Modern%20Loader/v2/Samples/ds2_campaigns/HANDOFF.md

## Update, December 27, 2026, late night
Installed build 4E8B0250: in the recommended controls left click is the right weapon, right click the left weapon, and Ctrl with
either is the heavy attack (`Attacks`, `controls.cpp`; the game's own bindings, no hook). `Keyboard Version` 2 marks a preset that
has them; an older one gets only the attacks changed, once. Not seen in the game yet. Before it:
Installed build 540C8D48: the head again, not seen in the game yet. The player saw it in first person and missed it in the
character creator. Two causes. (1) The pieces of the head were learned behind the loading screen of a new game, where
nothing is drawn, so face and hair were never found; only frames in which his view drew him count now, and pieces that
come late (hair, helmet) are found too. (2) A character built while the head was hidden took over the hidden value
(player+0x83C is NaN) and nothing gave it back; now something does. `DLLMods\DS2Configurator.log` is always written, with
lines that start with "head:" and "menu:" only, unless logging is on. Before it:
Build A71750D5: head shown and reticle hidden in the character creator. The game leaves its camera and the
"in a menu" flag as in play there, so the creator's scene (FeSceneTestCharaMaking, exe+0x10BB2F0) is watched for in
hud.cpp (`Hud::InCreator`). Not seen in the game yet. Before it:
Installed build A2899962 (the Early DLL is unchanged). BBE235E0 before it was played: its kick is in, its Next/Previous
keys were not what was wanted, its equipment screen fix did not work, and his shadow had no head. This one is tested
outside the game only, but on the game's own code: the test copies the exe into memory and runs the hooked functions.

- **Kick** (`controls.cpp`, offsets at its top) goes in where the game reads its buttons (0x364E49): a queued light
  attack that 0x396680 answers with "guard break" (0x10, two-handed 0x11). A weapon without one does nothing.
- **Hotkeys**: 8 keys, each for one spell or item (`Hotkey n Key`, `Hotkey n Item` = the item's id). The key presses the
  game's own next-item or next-spell button with the bag's index set one slot before the wanted one. Only what is
  attuned or in a quick item slot can be chosen. Bag: [[[[exe+0x16148F0]+0xA8]+0x10]+0x10]+0x10.
- **Keyboard question**: once, 6 s into the world and 2 s standing still (`Keyboard Preset` = 0). Yes changes the game's
  own bindings on its thread (hook 0xB08660, through 0xB084F0). `Keyboard Before` is a hash of the bindings it changed.
  Also on the System page, Recommended Controls. Tab (Equipment) and Esc (one step back in menus) are the mod's,
  hooks 0xB09B5B and vtable slot 0x10B6808, only while the preset is 1.
- **Equipment screen** (`FaceHim`, `firstperson.cpp`): view 8 of the InGame camera operator. Its finished picture is
  turned around him until it is in front of his face. The hands-off lock is let go there. Third person is untouched.
- **Head** (`HeadAway`): the head is hidden for a few frames to learn which bones of which pieces go with it. After that
  the game keeps a real head and only the draws for his own view get bones without it. Passes 2 to 0x1E are shadow
  passes. Hooks 0x2F2780, 0x2F1910, 0x2F3016. If nothing is learned in 60 frames, the old way: gone everywhere.
- **Not known until it is played:** all of the above but the kick. Log lines: `controls:`, `hotkeys:`, `keyboard:`,
  `head:`. Turn on System, Debug Logging.
## Update, December 27, 2026, evening
Installed build B121E52A plus `DLLMods\Early\DS2ConfiguratorEarly.dll`. The build before it, 9F51972A, was played and
liked. This one is tested outside the game only.

- **Window and mouse** (`window.cpp`, offsets at its top): Borderless Window (hook 0xAE9560), Double Click Fix (0xB09BF3,
  0xB09D84), and the game's DirectInput mouse and keyboard held at rest while the menu is open and until its last
  button is up. `early\early.cpp` is its own small DLL: on a scaled screen the game must say it knows about scaling
  before its first window, and the configurator is loaded on the first frame. Without it borderless is soft.
- **Hooks** (`hook.h`): every new hook compares the game's bytes first and is taken out again on unload.
- **Shots** (`firstperson.cpp`, 0x4402B0): in first person his own arrows, spells and throws leave toward what the
  middle of the screen is on (the game's own camera ray, 0x43FA80). Arcs keep their lift. Enemies, second bursts and
  third person are left alone. Reticle: the real bow sight, read from the game (`kSight` in `gameart.h`), off by default.
- **Hands on things**: on ladders, in events (doors, chests, levers) and while appearing the body is drawn as animated
  and the eyes follow his real head. A flag still set while he walks is ignored.
- **Fists**: with nothing in a hand it is turned to point ahead. **Head**: shown whenever the view is not his eyes
  (menus, character creator, other cameras). **Third person**: Horizontal Offset (`Side Offset`).
- **Letterbox** (`hud.cpp`): Cutscene Letterboxing off moves the bars' picture (id 7 of 0x10B0068) off the screen.
- **Text sharpness, not done**: FeFont_Big has the same letters 41 px high (Small 28), so it would be sharper, but the
  game spaces text by each font's own pixel sizes; swapping needs the sizes scaled everywhere the font is used.
- **Not known until it is played:** all of the above in the real game. Log lines: `window:`, `mouse:`, `letterbox:`,
  `view:`, `hands on:`, `empty hands:` (with the shot counts). Turn on System, Debug Logging.
## Update, December 27, 2026, earlier
Branch `first-person`. Installed build 9F51972A (menu in the game's own art, dual wield stance, HUD page). The build
before the restyle, F5180B5F, was played; everything since is tested outside the game only.

- **Menu** (`menu.cpp`, art and letters in `gameart.h`, readers in `files\`): opens with `` ` `` or both sticks
  pressed in. Drawn through D3-Loader v2 (`LoaderMod_*` exports), so it needs `Game\d3d11.dll`; without it the
  text file still works. All art is read from the installed game at start; none is in this repository.
  FeFont_Small's letter sheets are DXT3, FeFont_Big's DXT5.
- **Settings** (`settings.h`, saver in `dllmain.cpp`): the menu sets the variable and calls `SettingChanged(key)`;
  only that key's line is rewritten, 0.4 s after the last change. A new key goes in `LoadConfig` and in `SAVED`.
- **Hands** (`firstperson.cpp`): own field of view and position (`SetViewmodel`), resting hands evened out, a bow
  moved whole so the arrow points where he looks, spells lowered per hand, and the aiming view (InGame camera
  operator, vtable slot 0x10F4788 -> 0x495B60) put at his eyes.
- **Two weapons** (`SetDualWield`): with a weapon in each hand the hands move apart and each blade turns outward,
  after the wrist limit (before it, the limit undid the turn). A shield in either hand: nothing changes.
- **HUD** (`hud.cpp`, offsets explained at its top): two hooks, 0x505C50 (an element opens its scene) and 0xB508E0
  (a control updates). Each element is placed by its root's matrix at root+0x50, multiplied onto what the game had
  there. Both hooks compare the game's bytes first; on another version the HUD is left alone. Moved: health and
  stamina, status effects, equipment, souls, boss health, status buildup. Not moved: co-op and enemy health,
  lock-on, reticle, messages. Log: `hud:` lines.
- **Not known until it is played (HUD, two weapons):** that each class is the element it is named after (names come
  from the executable), that the boxes in HUD Layout sit on the real elements, how dual wield looks.
- **Not known until it is played:** whether the game hides his body in the aiming view, whether the action gate
  closes while a bow is drawn, which slot byte is in use for a left-hand cast, where a spell's glow attaches.
  The `hands:` and `holds:` log lines answer these (menu, Keys page, "Write a log").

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
