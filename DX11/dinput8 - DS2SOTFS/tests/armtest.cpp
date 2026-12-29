// His arms, his weapon and his body in first person: the mod's own functions on a skeleton with the measures of the game's body (BD_1010_M). OLD: a copy from before the weapon tilt, for the numbers only.
#include <windows.h>
#include <stdio.h>
#include <algorithm>
#include <cmath>
#include SOURCE
namespace Hud { bool InCreator() { return false; } bool Shown() { return true; } }
using namespace FirstPerson;
static int bad = 0; static void Ck(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) bad++; }
#ifdef OLD
static V3 g_torsoStep = { 0, 0, 0 };
#define Ck(a, b) ((void)(a))
namespace FirstPerson { void SetWeaponTilt(float) {} }
#endif
static const float DEG = 57.29578f;
static BYTE single[0x3000], player[0x1000], kit[0x200], chr[0x1000], owner[0x40];
struct Thing { BYTE self[0x40]; __declspec(align(16)) BYTE model[0x300]; };
static Thing him, right_, left_;
static BoneLink links[44]; static BYTE skel[0x40]; static float bones[44 * 12], posed[44 * 12];
static float now_ = 0;
static void Put(int i, V3 p, Q4 q = { 0, 0, 0, 1 }) { float* b = posed + i * 12; memset(b, 0, 48); *(V3*)b = p; *(Q4*)(b + 4) = q; b[8] = b[9] = b[10] = 1; }
static V3 At(int i) { return *(V3*)(bones + i * 12); }
static const int NECK = 4, L = 6, R = 25;       // collar, upper arm, forearm, hand, then 15 of the fingers
static Q4 Down(V3 way) { return Between({ 0, -1, 0 }, way); }      // a hand whose weapon, down its own -y, points there
struct Pose { V3 elbow[2], hand[2]; Q4 turn[2]; float twist; };    // left, right
static void SetPose(const Pose& p) {
    Put(0, { 0, 0, 0 }); Put(1, { 0, .966f, 0 }); Put(2, { 0, 1.083f, 0 }); Put(3, { 0, 1.22f, 0 }); Put(4, { 0, 1.46f, -.05f }); Put(5, { 0, 1.53f, -.05f });
    for (int s = 0; s < 2; s++) { const int c = s ? R : L; const float x = s ? 1.f : -1.f; const Q4 t = YawQ(p.twist); const V3 mid = { 0, 0, 0 };
        Put(c, mid + Rotate(t, { x * .068f, 1.42f, -.035f })); Put(c + 1, Rotate(t, { x * .183f, 1.389f, -.039f }));
        const V3 up = *(V3*)(posed + (c + 1) * 12); V3 e = up + (p.elbow[s] - up) * (.239f / Length(p.elbow[s] - up)), h = e + (p.hand[s] - e) * (.25f / Length(p.hand[s] - e));
        Put(c + 2, e); Put(c + 3, h, p.turn[s]); for (int f = 0; f < 15; f++) Put(c + 4 + f, h + Rotate(p.turn[s], { (f % 5 - 2) * .02f, 0, .05f + .02f * (f / 5) }), p.turn[s]); }
}
static float g_y = 0, g_p = 0;                  // the view
static bool withR = true, withL = true;
static V3 eye; static V3 Seen(V3 p) { V3 d = Rotate(YawQ(-g_y), p - eye); const float h = g_p * .5f; return Rotate({ sinf(h), 0, 0, cosf(h) }, d); }     // right, up, ahead
static float* M(Thing& t) { return (float*)(t.model + 0x10); }
static V3 Blade(Thing& t) { const V3 a = *(V3*)(M(t) + 4); const V3 d = Seen(eye + a * (-1 / Length(a))); return d; }
static float Over(Thing& t) { return asinf(Clamp(Blade(t).y, -1, 1)) * DEG; }
static void Hold(Thing& t, int hand) { float* m = M(t); const Q4 q = *(Q4*)(posed + hand * 12 + 4); memset(m, 0, 64); *(V3*)m = Rotate(q, { 1, 0, 0 }); *(V3*)(m + 4) = Rotate(q, { 0, 1, 0 }); *(V3*)(m + 8) = Rotate(q, { 0, 0, 1 }); *(V3*)(m + 12) = *(V3*)(posed + hand * 12); m[15] = 1; }
static void Frame() {
    now_ += 1 / 60.f; g_eyesPlacedMs = GetTickCount64(); g_frameDt = 1 / 60.f; g_armDt = 1 / 60.f; g_viewYaw = g_y; g_viewPitch = g_p; g_viewHave = true;
    float* m = M(him); memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; memcpy(bones, posed, sizeof bones); g_rawHead[0] = 0; g_rawHead[1] = 1.6f; g_rawHead[2] = 0;
    Hold(right_, R + 3); Hold(left_, L + 3);
    DrawnPose(him.self); if (withR) MoveHeld(right_.self); if (withL) MoveHeld(left_.self);
    eye = g_planEye; InterlockedIncrement(&g_serial);
}
static void Run(float s) { for (int i = 0; i < (int)(s * 60); i++) Frame(); }
static void Items(int r1, int l1, int r2 = 0, int l2 = 0, int out = 0) { int* i = (int*)(kit + 0x4C); memset(i, 0, 24); i[0] = r1; i[1] = l1; i[2] = r2; i[3] = l2; chr[0x2E8] = (BYTE)out; }
static void Print(const char* w) { const V3 r = Seen(At(R + 3)), l = Seen(At(L + 3)), n = Seen(At(NECK)); printf("   %-34s right hand %5.2f %5.2f %5.2f  left %5.2f %5.2f %5.2f  blade %4.0f deg  neck %.2f under %.2f behind\n", w, r.x, r.y, r.z, l.x, l.y, l.z, Over(right_), -n.y, -n.z); }
static float Off(int c) { return fabsf(Length(At(c + 2) - At(c + 1)) - .239f) + fabsf(Length(At(c + 3) - At(c + 2)) - .25f); }
int main() {
    BYTE* base = (BYTE*)VirtualAlloc(0, 0x1700000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE); g_base = (uintptr_t)base; base[RVA_MODEL_MOVED] = 0xC3;
    *(void**)(base + RVA_GAME_SINGLETON) = single; *(void**)(single + OFF_PLAYER_IN_SINGLETON) = player; *(void**)(player + 0x38) = kit; *(void**)(player + 0xB8) = chr; kit[0x48] = 0;
    for (Thing* t : { &him, &right_, &left_ }) { *(void**)(t->self + 8) = player; *(void**)(t->self + 0x18) = t->model; }
    memset(links, -1, sizeof links); const auto up = [](int i, int p) { links[i].parent = (short)p; }; up(0, -1); for (int i = 1; i < 6; i++) up(i, i - 1); for (int c : { L, R }) { up(c, 3); for (int i = 1; i < 4; i++) up(c + i, c + i - 1); for (int f = 0; f < 15; f++) up(c + 4 + f, f < 5 ? c + 3 : c + 4 + f - 5); }
    *(void**)(skel + 0x20) = links; *(void**)(him.model + 0x78) = skel; *(int*)(him.model + 0x80) = 44; *(void**)(him.model + 0x98) = bones;
    g_pivotFromBody = 1; g_headHaveF = true; g_actionFree = true; g_viewOurs = true; SetArms(.24f, .15f, .8f, .14f); SetHands(.24f, 25); SetFieldOfView(1.536f); SetViewmodel(-1, 0, 0, -.1f); SetWeaponTilt(40);      // the player's own settings
    Pose stand = { { { -.26f, 1.17f, -.06f }, { .27f, 1.17f, -.06f } }, { { -.28f, 1.02f, .13f }, { .32f, .96f, .10f } }, { Down({ -.1f, -.5f, .86f }), Down({ 0, -.35f, .94f }) }, 0 };

    printf("== a sword and a shield, standing\n"); Items(1000000, 11000000); SetPose(stand); Run(3); Print("standing"); const Q4 shield = *(Q4*)(bones + (L + 3) * 12 + 4);
    Ck(Over(right_) > 39 && Over(right_) < 42, "the sword points 40 degrees up"); Ck(Length(*(V3*)(M(right_) + 12) - At(R + 3)) < .002f && Length(*(V3*)(M(left_) + 12) - At(L + 3)) < .002f, "both things are in his hands"); Ck(Off(L) + Off(R) < .004f, "his arms keep their length");
    { const V3 n = Seen(At(NECK)); Ck(-n.y > .20f && -n.z > .22f, "his neck is far enough under and behind the eyes"); }
    SetWeaponTilt(-30); Run(2); const float low = Over(right_); const Q4 s2 = *(Q4*)(bones + (L + 3) * 12 + 4); printf("   the sword without it: %.0f deg\n", low); Ck(low < 25 && fabsf(shield.x * s2.x + shield.y * s2.y + shield.z * s2.z + shield.w * s2.w) > .9999f, "the shield is held as before"); SetWeaponTilt(40); Run(2);
    printf("== walking, looking around\n"); { float jump = 0, least = 99, was = Over(right_), hand = 0; V3 h = Seen(At(R + 3)); g_camSpeed = 2.5f; for (int i = 0; i < 600; i++) { const float a = i * .13f; Pose p = stand; p.twist = .25f * sinf(a); p.hand[0].z += .12f * sinf(a); p.hand[1].z -= .12f * sinf(a); p.turn[1] = Down({ .15f * sinf(a), -.45f, .8f }); g_y = .6f * sinf(i * .02f); g_p = .3f * sinf(i * .013f); SetPose(p); Frame(); const float o = Over(right_); const V3 k = Seen(At(R + 3)); if (i > 60) { jump = max(jump, fabsf(o - was)); hand = max(hand, Length(k - h)); least = min(least, o); } was = o; h = k; }
      printf("   blade never under %.0f deg, most %.1f deg and %.1f cm from one frame to the next\n", least, jump, hand * 100); Ck(least > 34 && jump < 3 && hand < .02f, "it stays up and moves smoothly"); g_camSpeed = 0; g_y = g_p = 0; }
    printf("== a big sword on his shoulder\n"); { Pose p = stand; p.turn[1] = Down({ .1f, .9f, -.4f }); SetPose(p); Run(3); const float a = Over(right_); const V3 w = Blade(right_); SetWeaponTilt(-30); Run(2); printf("   %.0f deg (%.2f %.2f %.2f), without it %.0f\n", a, w.x, w.y, w.z, Over(right_)); Ck(fabsf(a - Over(right_)) < .5f, "it points behind him: left as it is"); SetWeaponTilt(40); }
    printf("== a swing\n"); { SetPose(stand); Run(3); g_actionFree = false; Run(1); const float a = Over(right_); SetWeaponTilt(-30); Run(1); Ck(fabsf(a - Over(right_)) < .5f, "an attack is as it was animated"); SetWeaponTilt(40); g_actionFree = true; Run(3); }
    printf("== both hands on one sword\n"); { withL = false; Pose p = stand; p.hand[0] = { .08f, 1.0f, .24f }; p.hand[1] = { .12f, 1.08f, .10f }; p.elbow[0] = { -.24f, 1.18f, .08f }; p.elbow[1] = { .30f, 1.2f, -.12f }; SetPose(p); const float d = Length(*(V3*)(posed + (R + 3) * 12) - *(V3*)(posed + (L + 3) * 12)); Run(3); Print("both hands"); Ck(Over(right_) > 38, "it points up"); Ck(fabsf(Length(At(R + 3) - At(L + 3)) - d) < .01f, "and both hands stay on it"); withL = true; }
    printf("== looking down at himself\n"); { SetPose(stand); g_p = -1.2f; Run(3); const float a = At(NECK).y; Ck(Length(g_torsoStep) < .001f, "his body is where it was"); (void)a; g_p = 0; Run(2); }
    printf("== a sword and a shield in the same hand's slots\n"); { Items(1000000, 11000000, 0, 1500000, 0); right_.self[0x30] = 1; SetPose(stand); Run(2); const Q4 q = *(Q4*)(bones + (L + 3) * 12 + 4); Ck(fabsf(q.x * shield.x + q.y * shield.y + q.z * shield.z + q.w * shield.w) > .999f, "not known which: it is left alone"); Items(1000000, 11000000, 0, 1500000, 3); Run(2); Print("left sword used"); Ck(Over(left_) > 38, "once used it is a sword, and points up"); Items(1000000, 11000000); }
    printf("== a bow\n"); { Items(4200000, 0); withR = false; chr[0x2E8] = 0; SetPose(stand); Run(3); Print("between shots"); { const V3 l = Seen(At(L + 3)); Ck(l.x > -.16f && l.x < 0, "between shots the bow is in front of him"); }
      g_actionFree = false; g_aimView = false; Pose p = stand; p.twist = .5f; p.hand[0] = { -.10f, 1.40f, .60f }; p.elbow[0] = { -.14f, 1.39f, .25f }; p.hand[1] = { .12f, 1.42f, .02f }; p.elbow[1] = { .40f, 1.38f, -.12f }; SetPose(p); Run(2); Print("drawn"); const V3 l = Seen(At(L + 3)), r = Seen(At(R + 3)), w = l - r; printf("   the arrow %.1f deg off the view, the bow %.1f deg to the right of the middle\n", atan2f(sqrtf(w.x * w.x + w.y * w.y), w.z) * DEG, atan2f(l.x, l.z) * DEG);
      Ck(atan2f(sqrtf(w.x * w.x + w.y * w.y), w.z) * DEG < 1.5f, "the arrow points where he looks"); Ck(l.x > .03f && l.x < .09f, "and the bow is just right of the middle"); Ck(Off(L) + Off(R) < .006f, "his arms keep their length"); g_actionFree = true; }
    printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad; }
