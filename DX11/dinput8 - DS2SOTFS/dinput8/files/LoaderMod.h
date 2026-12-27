// Public mod ABI for DLL Loader v2.
// =============================================================================
// A mod is a DLL in  <game>\bin\DLLMods\  — the loader LoadLibrary's it, so its
// DllMain runs. To draw in-game GUI / read input / register art, a mod does
// TWO things:
//
//   1. EXPORT the optional lifecycle hooks below (LoaderMod_*). The loader
//      GetProcAddress's them from each mod DLL and calls the ones it finds.
//
//   2. From inside LoaderMod_OnDrawUI(), call the Loader_* widget functions.
//      Those are exported by the proxy DLL (d3d9.dll, ...); a mod resolves
//      them once with GetProcAddress, or links this header's inline helpers.
//
// Everything is a stable C ABI — safe across compilers and languages. The GUI
// is drawn INSIDE the game's own frame (Present hook), so it works in
// exclusive fullscreen, borderless and windowed identically, at frame rate.
//
// A minimal mod:
//
//     #include "LoaderMod.h"
//     static int g_open = 1;
//     extern "C" __declspec(dllexport) void LoaderMod_OnDrawUI(void) {
//         if (Loader_BeginWindow("My Mod", &g_open)) {
//             Loader_Text("Hello from a mod!");
//             if (Loader_Button("Click me")) { /* ... */ }
//             Loader_EndWindow();
//         }
//     }
// =============================================================================

#ifndef DLLLOADER_MOD_ABI_H
#define DLLLOADER_MOD_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// 1. LIFECYCLE HOOKS — a mod EXPORTS these; all are optional.
//    The loader calls whichever ones a mod DLL exports.
// ---------------------------------------------------------------------------
// Called once, shortly after the renderer is up (so fonts/textures exist).
// LoaderModContext is reserved for future ABI versioning — currently opaque.
typedef struct LoaderModContext LoaderModContext;
// void LoaderMod_Init(LoaderModContext* ctx);
// Called once on unload.
// void LoaderMod_Shutdown(void);
// Called every game frame BEFORE the GUI frame opens. `dt` = seconds since the
// previous frame. Use for game-state logic; do NOT call Loader_* widgets here.
// void LoaderMod_OnFrame(double dt);
// Called every game frame INSIDE the GUI frame. This is where a mod calls the
// Loader_* widget functions to paint its own windows.
// void LoaderMod_OnDrawUI(void);
// Optional EARLY load. A mod exporting this is loaded and called when the game
// creates its graphics API object (Direct3DCreate9 ...), BEFORE the first
// frame, instead of on the first Present. For fixes that must be in place
// during the game's own startup. No renderer or widgets exist yet: no
// Loader_* calls here. LoaderMod_Init etc. still run later as usual.
// void LoaderMod_EarlyInit(void);

// ---------------------------------------------------------------------------
// 2. WIDGET API — the proxy DLL EXPORTS these; a mod CALLS them from
//    LoaderMod_OnDrawUI(). All return-on-interaction widgets return non-zero
//    on the frame the user interacts.
// ---------------------------------------------------------------------------

// Window container. `openFlag` (optional) gets a close button that flips it;
// pass null for an always-open window. Returns 0 if collapsed/closed — skip
// the body and DO NOT call Loader_EndWindow in that case.
__declspec(dllexport) int  Loader_BeginWindow(const char* title, int* openFlag);
__declspec(dllexport) void Loader_EndWindow(void);
__declspec(dllexport) void Loader_SetNextWindowSize(float w, float h);
__declspec(dllexport) void Loader_SetNextWindowPos(float x, float y);
// Force an existing window's rect (overrides user-resized/persisted state).
// Call BEFORE Loader_BeginWindow each frame to pin a modal in place.
__declspec(dllexport) void Loader_SetWindowRect(const char* title,
                                                int x, int y, int w, int h);
// Mark the next window non-resizable (no edge/corner resize handles).
__declspec(dllexport) void Loader_SetNextWindowNoResize(void);

// Basic widgets.
__declspec(dllexport) int  Loader_Button(const char* label);
// Button with an explicit width (height auto). Use to make button rows
// align (e.g. equal-width OK / Cancel).
__declspec(dllexport) int  Loader_ButtonW(const char* label, float widthPx);
// A button drawn in its PRESSED style when `pressed` is non-zero. This is how
// a tab or a list row shows it is the current one, with the loader's own
// colors and clipping rather than a rectangle painted over the top.
__declspec(dllexport) int  Loader_ButtonEx(const char* label, float widthPx,
                                           int pressed);
// Widget ids are hashed from the label, so two buttons that read the same
// are the same button. Wrap each row of a list in PushID(row) / PopID() and
// equal labels stay distinct.
__declspec(dllexport) void Loader_PushID(int n);
__declspec(dllexport) void Loader_PopID(void);
// A header that stays put while the rest of the window scrolls under it - a
// list's tabs and search box, say. Everything placed between the two is the
// header; call BeginPinned first thing after BeginWindow.
__declspec(dllexport) void Loader_BeginPinned(void);
__declspec(dllexport) void Loader_EndPinned(void);
// 1 while any text box has the keyboard, whoever drew it. A mod with hotkeys
// of its own checks this rather than listing its fields by name - a list is
// out of date the day a field is added.
__declspec(dllexport) int  Loader_AnyInputFocused(void);
__declspec(dllexport) int  Loader_Checkbox(const char* label, int* value);
__declspec(dllexport) int  Loader_SliderFloat(const char* label, float* v,
                                              float lo, float hi);
__declspec(dllexport) int  Loader_SliderInt(const char* label, int* v,
                                            int lo, int hi);
__declspec(dllexport) void Loader_Text(const char* text);
__declspec(dllexport) void Loader_TextColored(uint32_t argb, const char* text);
__declspec(dllexport) void Loader_Separator(void);   // section header rule
__declspec(dllexport) void Loader_SameLine(void);
// Like SameLine but places the next widget at column xCol (pixels from
// the window's content-left). Useful for aligned button rows / grids.
__declspec(dllexport) void Loader_SameLineAt(float xCol);
// SliderInt without the value readout to the right (caller supplies its
// own label or display). Identical hit-test/drag behavior otherwise.
__declspec(dllexport) int  Loader_SliderIntNoLabel(const char* label,
                                                   int* v, int lo, int hi);
// Same as Loader_SliderIntNoLabel but with an explicit track width in
// pixels (caller controls fit to a row).
__declspec(dllexport) int  Loader_SliderIntNoLabelW(const char* label,
                                                    int* v, int lo, int hi,
                                                    float trackWidth);
// Float slider without the value readout, explicit track width — pair it with
// Loader_InputText to draw your own editable value box next to the track.
__declspec(dllexport) int  Loader_SliderFloatNoLabelW(const char* label,
                                                      float* v, float lo, float hi,
                                                      float trackWidth);
// Single-line editable text box. `buf` is a caller-owned buffer of `bufSize`.
// Returns 1 on any edit this frame. If `committed` is non-null it is set to 1
// on the frame the field loses focus (Enter pressed or clicked away) — use it
// to apply the typed value. widthPx 0 = default.
__declspec(dllexport) int  Loader_InputText(const char* id, char* buf,
                                            int bufSize, float widthPx,
                                            int* committed);
// 1 while the InputText with this id has keyboard focus (is being typed into).
// Use it to decide when it's safe to overwrite the box with a live value.
__declspec(dllexport) int  Loader_IsInputFocused(const char* id);
// Width of the current window's content area in pixels.
__declspec(dllexport) float Loader_ContentWidth(void);
// SCREEN-PIXEL RECT OF THE WIDGET THAT WAS JUST PLACED.
//
// Every widget records where it landed; this hands that back, so a mod can
// reserve a row with a normal widget and then draw its OWN content into the
// exact rect that row got - text in a different font or size, a highlight, a
// custom outline - without having to re-derive the layout the loader already
// did. Pair it with Loader_ImageButton(id, 0, w, h), which reserves and
// hit-tests a rect and draws nothing.
//
// Valid only immediately after the widget it describes. Any out pointer may
// be null. Returns 0 when nothing has been placed yet, in which case the
// outputs are untouched.
__declspec(dllexport) int Loader_LastItemRect(float* x, float* y,
                                              float* w, float* h);
// A SKIN: your windows in your game's own look. Set it before
// Loader_BeginWindow and clear it (nullptr) after Loader_EndWindow, so it
// reaches only your windows. Each widget then asks it to paint its face, with
// the face's screen rect; return nonzero for "drawn" and the loader's own face
// is skipped (for a button or row, 2 means you drew the label too). Layout,
// ids, clicks and typing are the loader's as always - only the look changes.
// While it runs, the Loader_Draw* calls stay clipped to the window.
//   part 1 window, 2 button, 3 checkbox box, 4 text box, 5 slider track
//        (value = how far along, 0..1), 6 separator, 7 scroll track
//        (value = where the view is), 8 scroll thumb, 9 list row.
//   state: button 0 idle / 1 hot / 2 held or shown pressed; the rest are
//        bits - 1 hot, 2 checked / focused / dragging / selected.
typedef int (*LoaderSkinFn)(int part, int state, float x0, float y0, float x1, float y1,
                            float value, const char* label, void* user);
__declspec(dllexport) void Loader_SetSkin(LoaderSkinFn fn, void* user);
// For painting over a widget you just placed (Loader_LastItemRect): while on,
// the Loader_Draw* calls keep the window's clip instead of drawing over it.
__declspec(dllexport) void Loader_KeepClip(int on);
// The twelve style colors (window bg, border, title bg, title text, text,
// muted text, button, button hot, button held, frame, frame hot, accent),
// 0xAARRGGBB premultiplied. Read them, set yours for your windows, and put
// them back after - the loader's own window uses them too.
__declspec(dllexport) void Loader_GetStyleColors(uint32_t* out12);
__declspec(dllexport) void Loader_SetStyleColors(const uint32_t* in12);
// Set the next widget's X position WITHIN THE CURRENT ROW (in pixels
// from the content-left). Unlike SameLineAt, this does NOT pull back to
// the previous row — use when starting a fresh row at a non-zero column.
__declspec(dllexport) void  Loader_SetCursorX(float xRel);
// Focus the InputText with the given id and select all its contents.
// Call BEFORE Loader_InputInt / InputText that frame to programmatically
// focus a field (e.g. on modal open) so the user can type immediately.
__declspec(dllexport) void  Loader_FocusInputText(const char* id, int selectAll);

// ---------------------------------------------------------------------------
// SPRITES + DRAG-AND-DROP — the inventory-grid primitives.
// ---------------------------------------------------------------------------
typedef uint32_t LoaderSprite;   // 0 = invalid

// Upload a w*h tightly-packed RGBA image; returns a handle usable until the
// mod is unloaded. Register art once (e.g. in LoaderMod_Init), not per frame.
__declspec(dllexport) LoaderSprite Loader_RegisterSprite(int w, int h,
                                                         const void* rgba);

// Wrap a backend-native texture pointer as a LoaderSprite WITHOUT copying.
// For DX9 backend `nativeTexture` must be an IDirect3DTexture9*. The loader
// takes a reference; do NOT release the underlying texture while the
// sprite may still be drawn. Returns 0 if the backend is not up yet or
// can't wrap. Used by mods that produce render-target textures via the
// engine's own renderer (e.g. FNV NIF -> NiRenderedTexture) and want to
// draw them with our IM-GUI sprite path.
__declspec(dllexport) LoaderSprite Loader_RegisterRawTexture(void* nativeTexture,
                                                             int w, int h);

// Return the backend-native graphics device pointer (IDirect3DDevice9* on
// the DX9 backend). Returns null if not yet initialized.
__declspec(dllexport) void* Loader_GetNativeDevice(void);

// Draw a sprite as a widget of the given pixel size. tint 0xFFFFFFFF = as-is.
__declspec(dllexport) void Loader_Image(LoaderSprite spr, int w, int h,
                                        uint32_t tint);

// A sprite that behaves like a button: reserves w*h, hit-tests it, draws the
// sprite into it, and returns 1 on the frame it is clicked. `id` only has to be
// unique within the window. Unlike Loader_DragSource this latches nothing and
// does not drag the picture around while the button is held.
__declspec(dllexport) int  Loader_ImageButton(uint32_t id, LoaderSprite spr,
                                              int w, int h);

// ---------------------------------------------------------------------------
// ABSOLUTE-POSITIONED DRAWING — screen-pixel coords, no layout, no clip.
// These let a mod paint freely-placed widgets (an inventory grid, a HUD
// gauge, a minimap) instead of being confined to the top-down layout flow.
// Colors are 0xAARRGGBB. The loader pre-multiplies as needed.
// Call only from LoaderMod_OnDrawUI(). To anchor relative to a window, draw
// the window first then read its rect with Loader_GetWindowRect.
// ---------------------------------------------------------------------------
__declspec(dllexport) void Loader_DrawRect(float x0, float y0,
                                           float x1, float y1, uint32_t argb);
// Last frame's draw-list size and what the backend did with it: vertices,
// indices and commands that went in, draw calls that came out, and the
// milliseconds the backend spent submitting them. Any pointer may be null.
__declspec(dllexport) void Loader_GetDrawStats(unsigned* verts,
                                               unsigned* indices,
                                               unsigned* cmds,
                                               unsigned* draws,
                                               float* submitMs);
// A line from (x0,y0) to (x1,y1) of the given thickness, as one quad. Use
// this instead of stamping a row of Loader_DrawRect squares along a slope.
__declspec(dllexport) void Loader_DrawLine(float x0, float y0,
                                           float x1, float y1,
                                           float thickness, uint32_t argb);
__declspec(dllexport) void Loader_DrawRectOutline(float x0, float y0,
                                                  float x1, float y1,
                                                  uint32_t argb);
// Rounded-corner rectangle (radius in px). Filled + outline (stroke width).
__declspec(dllexport) void Loader_DrawRectRounded(float x0, float y0,
                                                  float x1, float y1,
                                                  float radius, uint32_t argb);
__declspec(dllexport) void Loader_DrawRectRoundedOutline(float x0, float y0,
                                                  float x1, float y1,
                                                  float radius, float thickness,
                                                  uint32_t argb);
__declspec(dllexport) void Loader_DrawSprite(float x0, float y0,
                                             float x1, float y1,
                                             LoaderSprite spr, uint32_t tint);
// Same as Loader_DrawSprite but samples a sub-rect of the source texture
// defined by normalized UVs in [0..1]. Used by font glyph rendering where
// one atlas texture holds 256 glyphs and each glyph occupies its own UV box.
__declspec(dllexport) void Loader_DrawSpriteUV(float x0, float y0,
                                               float x1, float y1,
                                               float u0, float v0,
                                               float u1, float v1,
                                               LoaderSprite spr, uint32_t tint);
// Same as Loader_DrawSprite but the texture is rotated `degrees` around the
// rect center. Positive = clockwise. Dest rect is unchanged; the image
// "spins" inside it. Use 90/180/270 for cardinal rotations.
__declspec(dllexport) void Loader_DrawSpriteRotated(float x0, float y0,
                                                    float x1, float y1,
                                                    LoaderSprite spr,
                                                    float degrees,
                                                    uint32_t tint);
__declspec(dllexport) void Loader_DrawText(float x, float y,
                                           uint32_t argb, const char* text);
// Per-mod font support. Loads a TTF from disk + bakes an atlas at `pxHeight`,
// returns a handle (or 0 on failure). Pass the .ttf path absolutely or
// relative to the game's exe folder. Handle is valid for the rest of the
// session — no need to free. Subsequent calls with the same path+size
// return the cached handle.
typedef uint32_t LoaderFont;  // 0 = invalid / built-in font

// One glyph in an atlas a mod built itself. Pixel coordinates into that atlas,
// and the same metrics the built-in font uses: `xoff`/`yoff` are measured from
// the pen to the glyph's top-left, `xadvance` is the full pen step.
typedef struct LoaderGlyphDesc {
    unsigned short u0, v0, u1, v1;
    short          xoff, yoff;
    short          xadvance;
} LoaderGlyphDesc;

// Register an atlas the MOD rasterized, rather than a TTF the loader rasterizes
// with GDI. This is what lets a mod use a font that is not a system font and
// cannot be shipped as one - a game's own face, lifted out of its own data at
// runtime.
//
// `atlas` is a sprite from Loader_RegisterRawTexture. `glyphs` is 128 entries
// indexed by character code; 0..31 are ignored. Returns a LoaderFont, or 0.
//
// THE ATLAS MUST CONTAIN AN OPAQUE WHITE TEXEL, and `whiteU`/`whiteV` must say
// where. Every solid-color quad in the GUI samples it through the same texture
// binding, so an atlas without one draws every panel, button and separator as
// nothing at all.
__declspec(dllexport) LoaderFont Loader_RegisterFontAtlas(
        LoaderSprite atlas, int w, int h, int lineHeight, int ascent,
        int whiteU, int whiteV, const LoaderGlyphDesc* glyphs /*[128]*/);

// Make a registered font THE font for the whole loader GUI - every window, and
// the layout that measures it. 0 restores the built-in one. A mod that sets
// this should reset it on shutdown; the loader does not do that for it.
__declspec(dllexport) void Loader_SetUIFont(LoaderFont font);
__declspec(dllexport) LoaderFont Loader_LoadFontTTF(const char* ttfPath,
                                                    int pxHeight);
// Draw text at absolute (x, y) using the given font. font=0 falls back to
// the loader's default Segoe UI atlas (same as Loader_DrawText).
__declspec(dllexport) void Loader_DrawTextFont(LoaderFont font,
                                               float x, float y,
                                               uint32_t argb, const char* text);
// Pixel width of `text` when drawn with `font`.
__declspec(dllexport) int  Loader_TextWidthFont(LoaderFont font, const char* text);
// Line height (px) of the font.
__declspec(dllexport) int  Loader_TextHeightFont(LoaderFont font);
// Rect (screen px) of a window opened this frame with Loader_BeginWindow.
// Returns 0 if that window has never been shown. Lets a mod anchor absolute
// drawing to its own window.
__declspec(dllexport) int  Loader_GetWindowRect(const char* title, int* x,
                                                int* y, int* w, int* h);

// A drag SOURCE: an icon the user can pick up. `id` must be unique & stable.
// While dragged the loader carries `payload` (payloadSize bytes, copied).
// Returns non-zero on the frame a drag begins.
__declspec(dllexport) int  Loader_DragSource(uint32_t id, LoaderSprite icon,
                                             int w, int h,
                                             const void* payload,
                                             int payloadSize);
// A drop TARGET slot of the given size. If a payload is dropped on it this
// frame, returns non-zero and *outPayload points at the carried bytes
// (valid only this frame; copy them) with *outPayloadSize set.
__declspec(dllexport) int  Loader_DropTarget(uint32_t id, int w, int h,
                                             const void** outPayload,
                                             int* outPayloadSize);

// ---------------------------------------------------------------------------
// INPUT + GAME ACCESS
// ---------------------------------------------------------------------------
// Game-input block refcount. While >0 the game receives no kbd/mouse; the
// loader/mod UI does. A mod with an INTERACTIVE UI should Push when it opens
// and Pop when it closes (every Push matched by one Pop). A mod drawing only a
// PASSIVE HUD widget must NOT push — it draws over the game without grabbing
// input. The loader's own F1 window already pushes while open.
__declspec(dllexport) void Loader_PushInputBlock(void);
__declspec(dllexport) void Loader_PopInputBlock(void);
__declspec(dllexport) int  Loader_IsInputBlocked(void);

// True for one frame on the down-edge of a virtual-key code (VK_*). Lets a
// mod bind its own hotkey to toggle its window.
__declspec(dllexport) int  Loader_KeyPressed(int vk);
// True while a virtual key is HELD. Read this rather than GetAsyncKeyState for
// any key the mod has CLAIMED: claiming is implemented by blanking
// GetAsyncKeyState, and that blanks it for the claiming mod as well.
__declspec(dllexport) int  Loader_KeyDown(int vk);
// The characters typed this frame (with Shift, Caps Lock and the keyboard layout), for a
// text box a mod draws itself; returns how many. Asking says the mod has the keyboard: no
// key reaches the game while it asks each frame. Edit them with Shared/UI/TextEdit.h.
__declspec(dllexport) int  Loader_TakeTypedText(char* out, int cap);
// Nominate a key that means "looking around": while it is held the mouse goes
// to the game exactly as it does while the middle button is held, so the camera
// can be turned without letting go of the palette. 0 for none.
__declspec(dllexport) void Loader_SetLookModifier(int vk);

// True while the loader's own settings window (F1) is open. A mod can use
// this to enable "edit mode" — e.g. only let the player drag a HUD widget
// around while the loader UI is up, so it can't be moved during normal play.
__declspec(dllexport) int  Loader_IsLoaderUIOpen(void);

// Open or close the loader's own window from a mod. Intended for a mod
// whose panel is effectively the whole window: hiding its own content is
// not enough, because the empty window goes on blocking game input and
// showing a cursor. Pair it with your own hide/show hotkey so the player
// gets the game back.
__declspec(dllexport) void Loader_SetLoaderUIOpen(int open);

// A mod that draws its own mouse pointer turns this on while its UI is up:
// the loader then draws no software cursor and blanks the OS arrow, so only
// the mod's pointer shows. The loader's own window (F1) still gets its arrow.
__declspec(dllexport) void Loader_SetOwnCursor(int on);

// A mod over a game whose own pointer is the OS cursor (an image the game
// sets, as Godot's custom cursor) turns this on while its UI is up: the
// loader then neither draws its software cursor nor stamps the OS arrow, so
// the game's own pointer is the one that shows and moves. The loader's own
// window (F1) still gets its arrow.
__declspec(dllexport) void Loader_SetGameCursor(int on);

// True for one frame on the down-edge of a keybind given as a human-readable
// string in the loader's keybind grammar: "F2", "Ctrl+G", "Shift+RMouse",
// "LAlt+Num3", etc. Lets a mod offer fully rebindable hotkeys (and store them
// in its .txt with the {Rebind} marker so the loader's editor shows a rebind
// button) without shipping its own key parser. Empty string => false.
__declspec(dllexport) int  Loader_KeybindPressed(const char* bindStr);
// Like Loader_KeybindPressed but reports whether the bind is HELD this frame
// (level, not edge) — for hold-to-activate features (e.g. hold-to-zoom).
__declspec(dllexport) int  Loader_KeybindDown(const char* bindStr);
// Shared rebinding widget at absolute coordinates. A pure modifier binds on
// release, while modifier+key chords retain the standard keybind grammar.
__declspec(dllexport) int Loader_RebindButtonAt(const char* id, char* bindStr,
    int capacity, float x, float y, float w, float h);
// Register a string binding's main key with the existing mod-hotkey input path.
__declspec(dllexport) void Loader_RegisterKeybindHotkey(const char* bindStr);

// Mouse position in client pixels + button state (button 0=L,1=R,2=M).
__declspec(dllexport) void Loader_GetMouse(int* x, int* y);
// Raw mouse counts (no Windows acceleration) since the last call, also while an input block keeps
// them from the game. For a mod's own camera. Needs a game that reads raw input or DirectInput.
__declspec(dllexport) void Loader_TakeRawMouse(int* x, int* y);
// Accumulated mouse-wheel ticks this frame (+ = scroll up, - = scroll down).
__declspec(dllexport) int  Loader_GetMouseWheel(void);
__declspec(dllexport) int  Loader_MouseDown(int button);
// Edge-triggered mouse press — true for one frame on the down-edge of a button
// (button 0=L,1=R,2=M). Pair with Loader_MouseDown for hit-test + click flows
// (e.g. a right-click context menu).
__declspec(dllexport) int  Loader_MousePressed(int button);

// Integer input field. `label` shows to the right of a small textbox bound to
// `*v`. `step` (>0) adds [-] / [+] step buttons. `minV`/`maxV` clamp; pass
// `minV >= maxV` to disable clamping. Returns non-zero on the frame the value
// changes.
__declspec(dllexport) int  Loader_InputInt(const char* label, int* v,
                                           int step, int minV, int maxV);

// Base address of the game EXE — for a mod that reads/writes game memory
// directly with the standard Win32 APIs (the loader doesn't abstract that).
__declspec(dllexport) void* Loader_GetGameModule(void);

// --- Godot 4 games (winmm proxy only) -------------------------------------
// The engine's own GDExtension interface, as Godot handed it to the first
// GDExtension library it started (getProc = GDExtensionInterfaceGetProcAddress,
// library = that library's GDExtensionClassLibraryPtr). A mod uses it exactly
// like a GDExtension would: getProc("variant_call") and so on. Returns 1 and
// fills both when known; 0 otherwise (not a Godot 4 game, or another proxy).
// mainThreadId is the thread Godot called the library's init on - the engine's
// main thread; pass nullptr if not needed.
__declspec(dllexport) int Loader_GodotInterface(void** getProc, void** library,
                                                unsigned long* mainThreadId);

// --- Present sync interval (DXGI backends: DX11 / DX12) ------------------
// Force the SyncInterval the loader forwards the game's Present with:
//   -1 (default) = pass the game's own value through untouched
//    0           = present immediately (vsync off)
//    1..4        = present on the Nth vblank
// A mod cannot safely re-hook the swapchain vtable itself (the loader already
// owns that slot), so this is the supported way to change presentation timing.
//
// DX9 honors this too. D3D9 has no per-Present sync argument - the interval is
// a field of D3DPRESENT_PARAMETERS, fixed at CreateDevice and at Reset - so the
// backend applies it in both. A mod is initialized on the FIRST FRAME, after
// the device exists, so on DX9 a value set by a mod lands at the next reset
// (alt-tab in exclusive fullscreen, or a video-setting change), not instantly.
// A mod loaded early (LoaderMod_EarlyInit) runs before the game creates its
// device, so a value set there applies from the first frame.
// Still a no-op on DX8.
//
// Vsync is only one of the two things that can cap a frame rate: an engine with
// its own QPC/Sleep frame limiter stays capped even at 0.
__declspec(dllexport) void Loader_SetPresentSyncInterval(int interval);

// DX9 only: the game runs in a borderless window the size of its monitor, never
// topmost, whatever mode it asks for. Call it from LoaderMod_EarlyInit, before
// the device is created; later it applies from the next reset. Off by default.
__declspec(dllexport) void Loader_SetBorderless(int on);

// The SyncInterval the GAME passed to its first Present, or -1 if no frame has
// presented yet. Lets a mod tell the two cap sources apart: >=1 means the game
// asked for vsync; 0 means it already presents unsynced, so any remaining cap
// is internal to the engine.
__declspec(dllexport) int Loader_GetGameSyncInterval(void);

// Inject a DirectInput keypress that the game's NEXT GetDeviceState polls
// will see (one frame press, next frame release). `dik` is a DirectInput
// scan-code (DIK_ESCAPE=0x01, etc.). Bypasses our input-block gate, so
// the engine sees the key even while the overlay holds the gate. Used by
// the FNV inventory mod to close the engine's container menu — the engine
// reads keyboard via DInput in exclusive mode and won't see SendInput
// presses.
__declspec(dllexport) void Loader_InjectDinputKey(int dik);
// For a game that binds actions to virtual-key codes but reads the mouse only
// as raw mouse packets: button (2 right, 3 middle, 4 X1, 5 X2; never left)
// then reaches the game as a raw KEYBOARD packet carrying vk, and its raw
// mouse packets no longer carry that button. vk 0 = off.
__declspec(dllexport) void Loader_SetMouseButtonKey(int button, int vk);
// Hidden test copies only (V2_HEADLESS=1, ignored otherwise): the pointer
// position the game reads, in its window's client pixels. on 0 = the real one.
__declspec(dllexport) void Loader_TestCursor(int clientX, int clientY, int on);

// Pixel height of the current loader UI font. Lets a mod vertically center
// its own text inside a custom rect (e.g. context-menu rows) using the same
// metric the loader itself uses. Returns >= 1 once the renderer is up.
__declspec(dllexport) int Loader_TextHeight(void);

// Pixel width of `text` rendered by the current loader UI font. Returns 0
// for null/empty.
__declspec(dllexport) int Loader_TextWidth(const char* text);

// --- Passthrough mode --------------------------------------------------
// When ON, input outside the registered UI rects flows to the game (the
// player can walk, mouse-look, etc.) while the overlay is open. Input
// inside any rect, and any key in the "claimed" list, are still swallowed.
// Typical use from a mod with multiple draggable panes:
//   Loader_SetPassthroughMode(1);
//   int rects[] = { invX0,invY0,invX1,invY1,  eqX0,eqY0,eqX1,eqY1 };
//   Loader_SetPassthroughRects(rects, 2);
//   unsigned char claimed[] = { 'I', 'R', 'T' };  // mod hotkeys
//   Loader_SetClaimedKeys(claimed, 3);
// Call SetPassthroughMode(0) to revert to legacy block-everything behavior.
__declspec(dllexport) void Loader_SetPassthroughMode(int on);
// rects is a flat array of count*4 ints: x0,y0,x1,y1 per rect (screen px).
__declspec(dllexport) void Loader_SetPassthroughRects(const int* rects, int count);
// vks is an array of `count` VK_* codes the mod claims (always swallowed).
__declspec(dllexport) void Loader_SetClaimedKeys(const unsigned char* vks, int count);
// Keyboard navigation of the overlay's widgets (W/A/S/D/Tab move, E/Enter/
// Space press): on by default; 0 turns it off for every window.
__declspec(dllexport) void Loader_SetKeyboardNav(int on);

// Declare the VKs this mod uses as its OWN hotkeys, once, at init.
//
// Required for any hotkey that must still work while the mod holds an input
// block (Loader_PushInputBlock). The loader blocks the game with a low-level
// keyboard hook, and that hook discards the keys it swallows - a discarded key
// never reaches the OS, so from that moment neither Loader_KeybindPressed nor
// Loader_KeyPressed nor a raw GetAsyncKeyState can see it, and the window can
// never be closed with the key that opened it. Registering the key here keeps
// it readable by the mod while still hiding it from the game.
//
//   const unsigned char mine[] = { VK_OEM_3, 'W', 'A', 'S', 'D', VK_SPACE };
//   Loader_SetModHotkeys(mine, 6);
//
// Additive and permanent; safe to call more than once. Unrelated to
// Loader_SetClaimedKeys, which is about passthrough mode.
__declspec(dllexport) void Loader_SetModHotkeys(const unsigned char* vks, int count);

#ifdef __cplusplus
}
#endif

#endif // DLLLOADER_MOD_ABI_H
