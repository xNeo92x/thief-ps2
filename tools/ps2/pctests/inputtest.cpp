// Input binder, old against new: same calls, same texts, same values.
#include <comtools.h>
#include <aggmemb.h>
#include <types.h>
#include <inpbnd_i.h>
#include <ibvarman.h>
#include <ibmapper.h>
#include <gamepadevent.h>
#include <kbcook.h>
#include <random>
#include <string>
#include <vector>
#include <chrono>
static bool g_log = true; static long g_calls; static unsigned long g_hash = 5381;
static void H(const char* s) { while (*s) g_hash = g_hash * 33 + (unsigned char)*s++; g_hash = g_hash * 33 + 1; }
static char* Cb(const char* n, const char* v, BOOL d) { ++g_calls; H(n); H(v ? v : "(null)"); H(d ? "1" : "0"); if (g_log) printf("  call %s = %s %d\n", n, v ? v : "(null)", d); return nullptr; }
static char* Master(const char* n, const char* v, BOOL d) { ++g_calls; H(n); if (g_log) printf("  general '%s' %s %d\n", n, v ? v : "(null)", d); return nullptr; }
struct cOuter : IUnknown { STDMETHOD(QueryInterface)(REFIID, void** pp) { *pp = nullptr; return E_NOINTERFACE; } STDMETHOD_(ULONG, AddRef)() { return 2; } STDMETHOD_(ULONG, Release)() { return 1; } };
extern "C" void LGAPI _AddToAggregate(IUnknown*, const sAggAddInfo* p, unsigned n) { while (n--) (p++)->pControl->AddRef(); }
static cOuter g_outer;
static const GUID IID_NULL_{};
extern "C" const GUID IID_IInputBinder; const GUID IID_IInputBinder{1,2,3,{4}};
// keys, mouse and pad buttons with the game's own layout: pressed and released in any order, several at once, also twice in a row
static void Buttons(IInputBinder* b, std::mt19937& rng) {
  tBindHandler h; b->GetHandler(&h);
  const char* binds[][2] = { {"w","+walkfast"}, {"s","+back"}, {"a","+moveleft"}, {"x","+jump"}, {"x+shift","crouch toggle"}, {"w+ctrl","+forward"}, {"a+alt","mode x"}, {"z","walk 2"}, {"mouse1","+use_weapon"}, {"mouse2","+forward 2"},
    {"mouse4","-forward"}, {"mouse_wheel","walk"}, {"joy_hatup","+forward"}, {"joy1","+back"}, {"pad_a","+jump"}, {"pad_b","crouch"}, {"pad_x","+use_item"}, {"pad_rt","+use_weapon"}, {"pad_lt","+block"}, {"pad_lb","+gamepad_lean"},
    {"pad_dpad_up","gamepad_cycle_weapon 1"}, {"pad_dpad_left","+moveleft"}, {"pad_dpad_right","-moveleft"}, {"pad_rightstick","gamepad_force_sneak"}, {"pad_view","automap"}, {"pad_y","walk 3 ; +forward ; crouch"} };
  for (auto& p : binds) { const BOOL r = b->Bind(p[0], p[1]); char t[128] = ""; b->QueryBind(p[0], t, 128); printf("bind %s: %d '%s'\n", p[0], (int)r, t); }
  const short scan[] = { 17, 31, 30, 45, 44, 17, 31, 30, 29, 157, 42, 54, 56, 184, 58 };   // w s a x z, twice the first ones, then ctrl, shift, alt, caps lock
  for (int i = 0; i < 30000; ++i) {
    union { uiEvent any; uiJoyEvent joy; uiMouseEvent mouse; } e; memset(&e, 0, sizeof(e)); const int what = rng() % 8, down = rng() & 1;
    if (what < 4) { e.any.type = UI_EVENT_JOY; e.joy.action = down ? 3 : 1; e.joy.joynum = (what ? GAMEPAD_UI_EVENT_MARKER : 0) | rng() % 28; }
    else if (what == 4) { e.any.type = UI_EVENT_KBD_RAW; e.any.subtype = scan[rng() % (sizeof(scan) / sizeof(*scan))]; e.any.data[0] = down; }
    else if (what == 5) { e.any.type = UI_EVENT_KBD_COOKED; e.any.subtype = "wsaxzWSAX1"[rng() % 10] | down << 8 | (rng() % 4 ? 0 : 0x1000); }
    else if (what == 6) { e.any.type = UI_EVENT_MOUSE; e.mouse.action = 1 << rng() % 8; if (rng() % 4 == 0) { e.mouse.action = 0x80; e.mouse.wheel = (int)(rng() % 5) - 2; } }
    else { e.any.type = UI_EVENT_JOY; e.joy.joynum = 2; e.joy.joypos.x = (int)(rng() % 3) - 1; e.joy.joypos.y = (int)(rng() % 3) - 1; }
    printf("event %d %d %d\n", what, e.any.subtype, e.any.type == UI_EVENT_JOY ? e.joy.joynum : (int)e.any.data[0]);
    const int r = h(&e.any); printf("  = %d\n", r);
    if (rng() % 50 == 0) for (auto* v : { "forward", "sidestep", "crouch", "walk", "jump" }) { char t[64]; b->GetVarValue(v, t, 64); printf("  %s '%s'\n", v, t); } }
  printf("buttons: %ld calls, checksum %lx\n", g_calls, g_hash);
}
int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOFBF, 1 << 20);
  for (const char* k = "w\021s\037a\036x\055z\054"; *k; k += 2) { kb_cnv_table[(int)k[1]][0] = k[0]; kb_cnv_table[(int)k[1]][1] = k[0] - 32; }   // key and scan code
  IInputBinder* b = nullptr; _CreateInputBinder(IID_NULL_, &b, &g_outer);
  static IB_var vars[] = { {"gamepad_forward","0",0,Cb,IBAddActiveAgg}, {"gamepad_sidestep","0",0,Cb,IBAddActiveAgg}, {"gamepad_turn","0",0,Cb,nullptr}, {"gamepad_look","0",0,Cb,nullptr},
    {"forward","0",0,Cb,IBAddActiveAgg}, {"freelook","1",0,Cb,nullptr}, {"crouch","0",0,Cb,nullptr}, {"walk","1.0",0,Cb,nullptr}, {"mode","a b;c",0,Cb,nullptr}, {"leer","",0,Cb,nullptr},
    {"sidestep","0",0,Cb,IBAddActiveAgg}, {"jump","0",0,Cb,nullptr}, {"gamepad_lean","0",0,Cb,nullptr}, {"gamepad_force_sneak","0",0,Cb,nullptr},
    {"+walkfast","+forward 4",IBFLAG_ALIAS,nullptr,nullptr}, {"-walkfast","-forward 4",IBFLAG_ALIAS,nullptr,nullptr}, {"+back","+forward -2",IBFLAG_ALIAS,nullptr,nullptr}, {"-back","-forward -2",IBFLAG_ALIAS,nullptr,nullptr},
    {"+moveleft","+sidestep -1",IBFLAG_ALIAS,nullptr,nullptr}, {"-moveleft","-sidestep -1",IBFLAG_ALIAS,nullptr,nullptr}, {"",""} };
  b->Init(vars, nullptr); b->SetMasterProcessCallback(Master); b->SetValidEvents(0xffffffff);
  auto cmd = [&](const char* c) { const char* r = b->ProcessCmd(c); if (g_log) printf("> %s\n  = %s\n", c, r ? r : "(nothing)"); H(r ? r : "-"); };
  for (auto* c : { "bind w +forward", "bind s +forward -1.0", "bind pad_left_x gamepad_sidestep", "bind pad_left_y gamepad_forward", "bind pad_right_x gamepad_turn", "bind pad_right_y \"gamepad_look\"",
      "bind pad_a \"use_weapon ; +crouch\"", "bind pad_b inv_select", "bind joy_axisx gamepad_turn", "bind x+shift \"crouch toggle\"", "alias lauf \"+forward\"", "ibset lauf2 1.5", "echo $lauf2", "echo $lauf", "echo $freelook", "echo $mode x",
      "echo $gibtsnicht", "echo hallo   welt", "echo \"in  Anfuehrung\" $freelook ; rest", "bind w", "bind pad_a", "bind pad_right_y", "bind", "unbind", "ibset", "ibset a b c d", "ibunset lauf2", "echo $lauf2", "freelook 0", "echo $freelook", "freelook toggle", "echo $freelook", "freelook delta 0.25", "echo $freelook",
      "FreeLook 1", "Echo $FREELOOK", "forward abs 2.0", "+forward", "-forward", "unbekannt eins zwei \"drei vier\"", "a=b", "x = y", "=", ";", "; kommentar", "   ", "\n", "\r\n", "", "lauf", "$lauf", "echo $", "$", "\"", "\"\"", "bind y \"echo $freelook\"", "bind y", "bind shift +crouch", "bind lshift", "bind rshift", "unbind shift", "bind lshift",
      "echo a b c d e f g h i j k l m n o p q r s t u v w x y z 1 2 3 4 5 6 7 8 9", "bind q \"echo a very long command with many words and even more of them here\"", "bind q" }) cmd(c);
  for (auto* v : { "freelook", "FREELOOK", "walk", "mode", "leer", "gibtsnicht", "lauf", "forward", "gamepad_look" }) for (int len : { 64, 5, 1 }) { char t[65]; memset(t, '#', 65); t[64] = 0; b->GetVarValue(v, t, len); printf("value %s (%d) '%s'\n", v, len, t); H(t); }
  for (auto* v : { "-0.5", "1e5", "0x10", "3.25000000", "walk", "+1", "1 2", "\"5\"", "7;8" }) { std::string c = std::string("freelook ") + v; b->ProcessCmd(c.c_str()); char t[64]; b->GetVarValue("freelook", t, 64); printf("freelook %s -> '%s'\n", v, t); H(t); }
  std::mt19937 rng(argc > 1 ? atoi(argv[1]) : 1);
  if (argc > 2 && !strcmp(argv[2], "buttons")) { Buttons(b, rng); fflush(stdout); b->Term(); return 0; }
  // fuzz: random commands of known pieces
  const char* bits[] = { "bind", "unbind", "ibset", "echo", "alias", "forward", "+forward", "-forward", "freelook", "walk", "$walk", "$freelook", "$mode", "$leer", "$nix", "toggle", "delta", "abs", "1.5", "-2", "0", "w", "e", "pad_a", "pad_b", "x+ctrl", "control:", ";", "=", "\"", "\"a b\"", "\"echo $walk\"", " ", "  ", "wort", "crouch", "lauf", "gamepad_turn", "joy1", "mouse1" };
  g_log = true;
  // wild = everything (only the new code survives that), else without what
  // the old code cannot take: endless aliases, "abs" without a value, fields
  // over 31 characters
  const bool wild = argc > 2;
  for (int i = 0; i < (wild ? 40000 : 12000); ++i) { std::string c, tok; int n = 1 + rng() % (wild ? 9 : 5);
    if (!wild && rng() % 12 == 0) { const char* safe[] = { "alias lauf \"+forward\"", "alias lauf walk", "ibset lauf2 7", "ibset lauf2 \"a b\"", "alias kurz \"walk 3\"", "ibunset lauf", "ibunset lauf2", "ibunset kurz" }; cmd(safe[rng() % 8]); continue; }
    for (int k = 0; k < n; ++k) { const char* t = bits[rng() % (sizeof(bits) / sizeof(*bits))];
      if (!wild && (!strcmp(t, "alias") || !strcmp(t, "ibset") || !strcmp(t, "\"") || !strcmp(t, "\"echo $walk\""))) t = "kurz";
      if (!wild && !strcmp(t, "abs")) t = "abs 1.5";
      c += t; tok += t; if (tok.size() > 14 || rng() % 8) { c += ' '; tok.clear(); } }
    if (!wild && c.size() > 58) continue;
    cmd(c.c_str()); }
  printf("after fuzzing: %ld calls, checksum %lx\n", g_calls, g_hash);
  // axes: every position of one stick axis, random ones for the others
  b->ProcessCmd("ibset freelook 1");
  for (auto* c : { "bind pad_left_x gamepad_sidestep", "bind pad_left_y gamepad_forward", "bind pad_right_x gamepad_turn", "bind pad_right_y \"gamepad_look\"" }) b->ProcessCmd(c);
  tBindHandler h; b->GetHandler(&h); g_log = false; long c0 = g_calls;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = -32768; i <= 32767; ++i) { uiJoyEvent e{}; e.type = UI_EVENT_JOY; e.action = 0; e.joynum = GAMEPAD_UI_EVENT_MARKER | (i & 1); e.joypos.x = (short)i; e.joypos.y = (short)(rng() & 0xffff); h((uiEvent*)&e);
    e.joynum ^= 1; e.joypos.x = (short)i; e.joypos.y = (short)(rng() & 0xffff); h((uiEvent*)&e); }
  double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  printf("axes: %ld calls, checksum %lx\n", g_calls - c0, g_hash);
  fprintf(stderr, "%.2f us per axis value\n", us / (4 * 65536));
  g_log = true;
  for (int v : { 0, 1, -1, 32767, -32768, 16384, -16384, 256, -256, 12345, -64, 64 }) { uiJoyEvent e{}; e.type = UI_EVENT_JOY; e.joynum = GAMEPAD_UI_EVENT_MARKER; e.joypos.x = v; e.joypos.y = -v; h((uiEvent*)&e); }
  fflush(stdout); b->Term(); return 0; }
