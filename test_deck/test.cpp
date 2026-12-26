// The T-Deck's screens on a PC: works through them as a person would and checks what is on them.
// Usage: test <part> [folder] : 1 = the walk-throughs, 2 to 4 = random input; with a folder, every shot() is saved
// there as a .ppm.
//
// What is on the screen is read back from the text drawn (DeckUi draws everything through
// GFXcanvas16::print), collected by the canvas below.

#include <map>
#include <string>
#include <vector>
#include "../deck/ui/DeckUi.h"
#include "../deck/demo/DemoMessenger.h"

unsigned long fake_ms = 1000;
static std::string g_dir;
static int g_fail = 0, g_checks = 0;

class Canvas : public GFXcanvas16 {
public:
  std::string text;
  Canvas() : GFXcanvas16(DECK_W, DECK_H) {}
  size_t write(uint8_t c) override { text += (char)c; return GFXcanvas16::write(c); }
  void fillScreen(uint16_t c) override { text.clear(); GFXcanvas16::fillScreen(c); }
};

static std::map<std::string, std::vector<uint8_t>> g_files;   // outlives a "restart"

class Hal : public DeckHal {
public:
  Canvas canvas;
  bool on = false;
  int pushes = 0, notes = 0;
  uint16_t mv = 3950;
  GFXcanvas16* gfx() override { return &canvas; }
  void push() override { pushes++; }
  bool screenOn() const override { return on; }
  void setScreen(bool v) override { on = v; }
  void play(const DeckNote*, int n) override { notes += n; }
  uint16_t batteryMv() override { return mv; }
  bool keyboardPresent() const override { return true; }
  size_t load(const char* n, uint8_t* b, size_t cap) override {
    auto& f = g_files[n]; size_t k = f.size() < cap ? f.size() : cap;
    if (k) memcpy(b, f.data(), k);
    return k;
  }
  bool save(const char* n, const uint8_t* b, size_t len) override { if (full && len) return false; g_files[n].assign(b, b + len); return true; }
  void remove(const char* n) override { g_files.erase(n); }
  bool full = false;
};

struct Rig {
  Hal hal; DemoMessenger net; DeckUi ui;
  Rig() : ui(hal, net) { ui.begin(); run(20); }
  void run(unsigned long ms) { for (unsigned long t = 0; t < ms; t += 10) { fake_ms += 10; ui.loop(); } }
  void key(int k) { ui.key(k); run(20); }
  void type(const char* s) { for (; *s; s++) ui.key(*s); run(20); }
  void tap(int x, int y) { ui.tap(x, y); run(20); }
  bool sees(const char* s) { return hal.canvas.text.find(s) != std::string::npos; }
  void shot(const char* name) {
    if (g_dir.empty()) return;
    FILE* f = fopen((g_dir + "/" + name + ".ppm").c_str(), "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", DECK_W, DECK_H);
    for (int i = 0; i < DECK_W * DECK_H; i++) {
      const uint16_t c = hal.canvas.getBuffer()[i];
      const uint8_t p[3] = { (uint8_t)((c >> 11) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
      fwrite(p, 1, 3, f);
    }
    fclose(f);
  }
};
static std::vector<uint8_t> file(const char* name) {
  std::vector<uint8_t> d; FILE* f = fopen((std::string("test_deck/") + name).c_str(), "rb");
  if (!f) { printf("run it from the repo's folder: %s\n", name); exit(1); }
  d.resize(1 << 20); d.resize(fread(d.data(), 1, d.size(), f)); fclose(f);
  return d;
}
static int pics() { int n = 0; for (auto& f : g_files) n += f.first.compare(0, 3, "pic") == 0; return n; }
static MsgIn msg(const uint8_t* addr, const char* text, const std::vector<uint8_t>* image = nullptr, const char* type = "jpg") {
  static uint8_t id[MSGR_ID]; static uint32_t count = 0; count++; memcpy(id, &count, 4); id[4] = 7;
  id[31] = 9; MsgIn m = {}; m.addr = addr; m.id = id; m.text = text; m.signal = { -97, -4.5f, true, 3, 1 }; m.link = true; m.verified = true; m.written = 1798221500;
  if (image) { m.image = image->data(); m.image_len = image->size(); m.image_type = type; }
  return m;
}
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("  FAILED line %d: %s\n", __LINE__, #c); } } while (0)

// goes to the person whose name contains `who`, from the People tab
static void pick(Rig& r, const char* who) {
  r.tap(160, 225);
  for (int i = 0; i < 12; i++) r.key(KEY_UP);
  for (int i = 0; i < 12; i++) {
    r.key(KEY_ENTER);
    if (r.hal.canvas.text.find(std::string(who)) != std::string::npos && r.sees("Message...")) return;
    r.key(KEY_LEFT);
    r.tap(160, 225);
    r.key(KEY_DOWN);
  }
}
static void named(Rig& r) { r.type("Rob"); r.key(KEY_ENTER); }

static void first_start() {
  Rig r;
  CHECK(r.sees("Welcome!"));
  r.shot("01-welcome");
  r.key(KEY_ENTER);                     // no name yet: stays
  CHECK(r.sees("Welcome!"));
  named(r);
  CHECK(!strcmp(r.net.name(), "Rob"));
  CHECK(r.sees("People"));
  r.run(13000);
  CHECK(r.sees("Zoe") && r.sees("Weather station"));
  r.shot("02-people");
  r.tap(50, 225);
  CHECK(r.sees("No conversations yet."));
  r.shot("03-no-chats");
}

static void people_are_sorted_and_the_highlight_stays() {
  Rig r; named(r);
  r.run(5000);
  for (int i = 0; i < 8; i++) r.key(KEY_UP);
  r.key(KEY_DOWN);                      // on the second row: Dave
  r.run(9000);                          // others arrive above
  r.key(KEY_ENTER);
  CHECK(r.sees("Dave"));                // still the same person
}

static void a_message_is_delivered_and_answered() {
  Rig r; named(r); r.run(3000);
  pick(r, "Alice");
  CHECK(r.sees("No messages yet"));
  r.type("Hello Alice, how is the signal?");
  r.shot("04-typing");
  r.key(KEY_ENTER);
  CHECK(r.sees("Hello Alice"));
  CHECK(r.sees("..."));
  r.run(6000);
  CHECK(r.sees("Got it"));
  r.type("Second"); r.key(KEY_ENTER); r.run(6000);
  r.type("Third");  r.key(KEY_ENTER); r.run(6000);
  CHECK(r.sees("walking up to the relay"));
  r.shot("05-chat");
  r.ui.drag(400); r.run(20);            // to the oldest
  CHECK(r.sees("Today"));
  r.shot("06-scrolled-up");
}

static void a_failed_message_can_be_sent_again() {
  Rig r; named(r); r.run(3000);
  pick(r, "Carol");
  r.type("Are you there?"); r.key(KEY_ENTER);
  r.run(3000);
  CHECK(r.sees("try 2"));
  r.run(4000);
  CHECK(r.sees("not delivered"));
  r.shot("07-not-delivered");
  r.key(KEY_UP); r.key(KEY_ENTER);
  CHECK(r.sees("Send again"));
  r.shot("08-options");
  r.key(KEY_ENTER);
  CHECK(!r.sees("not delivered"));
  CHECK(r.sees("Are you there?"));
}

static void a_reply_quotes() {
  Rig r; named(r); r.run(3000);
  pick(r, "Alice");
  r.type("How is the signal at the ridge today?"); r.key(KEY_ENTER); r.run(6000);
  r.key(KEY_UP); r.key(KEY_ENTER); r.key(KEY_ENTER);
  CHECK(r.sees("Replying to Alice"));
  r.shot("09-reply");
  r.type("Thanks"); r.key(KEY_ENTER);
  CHECK(r.sees("] Thanks"));
  CHECK(!r.sees("Replying to"));
  // a full quote leaves room for less text, never none
  r.key(KEY_UP); r.key(KEY_ENTER); r.key(KEY_ENTER);
  for (int i = 0; i < 400; i++) r.ui.key('x');
  r.key(KEY_ENTER);
  CHECK(r.sees("xxx"));
}

static void someone_writes_first() {
  Rig r; named(r);
  r.run(31000);
  CHECK(r.sees("Message from Dave"));
  r.tap(50, 225);
  CHECK(r.sees("Dave") && r.sees("Hi, saw your announce."));
  r.shot("10-unread");
  r.tap(150, 45);                       // the first chat
  CHECK(r.sees("Message..."));
  r.key(KEY_LEFT);
  CHECK(r.sees("Chats") && r.sees("Dave"));
  r.key(KEY_BACKSPACE);
  CHECK(r.sees("Remove the chat with Dave?"));
  r.shot("11-remove");
  r.key('n');
  CHECK(r.sees("Dave"));
  r.key(KEY_BACKSPACE); r.key('y');
  CHECK(r.sees("No conversations yet."));
}

static void screen_sleeps_and_wakes() {
  Rig r; named(r); r.run(2000);
  pick(r, "Alice");
  r.run(61000);
  CHECK(r.hal.on);                      // Dave's message at 30 s started the minute again
  r.run(40000);
  CHECK(!r.hal.on);
  r.type("z");                          // only wakes it
  CHECK(r.hal.on && !r.sees("z"));
  r.key(KEY_LONG_PRESS);
  CHECK(!r.hal.on);
  r.ui.tap(160, 225); r.run(20);
  CHECK(r.hal.on && r.sees("Message..."));       // the tap did not press anything
}

static void settings() {
  Rig r; named(r);
  r.tap(270, 225);
  CHECK(r.sees("Announce yourself") && r.sees("906.625 MHz"));
  r.shot("12-settings");
  r.key(KEY_DOWN); r.key(KEY_ENTER);
  CHECK(r.sees("Announced"));
  for (int i = 0; i < 12; i++) r.key(KEY_DOWN);
  r.shot("13-settings-end");
  r.key(KEY_ENTER);
  CHECK(r.sees("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"));   // the whole address
  CHECK(r.sees("BW62.5, SF7, CR5"));
  r.shot("14-about");
  r.key(KEY_LEFT);
  r.key(KEY_UP); r.key(KEY_UP); r.key(KEY_ENTER);      // time zone
  r.key(KEY_DOWN); r.key(KEY_DOWN); r.key(KEY_ENTER);
  CHECK(r.sees("UTC-1"));
  r.key(KEY_UP);                                        // sound
  r.run(5000);
  r.key(KEY_ENTER);
  const int before = r.hal.notes;
  r.run(35000);                         // Dave writes: silent
  CHECK(r.hal.notes == before);
}

static void messages_survive_a_restart() {
  g_files.clear();
  uint8_t alice[MSGR_ADDR];
  {
    Rig r; named(r); r.run(3000);
    pick(r, "Alice");
    r.type("Remember this"); r.key(KEY_ENTER);
    r.run(20000);
    Person p; r.net.contact(0, p); memcpy(alice, p.addr, MSGR_ADDR);
    r.net.setName("Rob");
  }
  {
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice);
    ui.begin(); fake_ms += 10; ui.loop();
    CHECK(hal.canvas.text.find("Alice") != std::string::npos);
    CHECK(hal.canvas.text.find("Got it") != std::string::npos);
  }
  // a damaged file is read as far as it goes
  for (size_t cut : { (size_t)3, (size_t)10, g_files["msgs"].size() - 5 }) {
    auto keep = g_files["msgs"];
    g_files["msgs"].resize(cut);
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice);
    ui.begin(); fake_ms += 10; ui.loop();
    CHECK(hal.canvas.text.find("Alice") != std::string::npos);
    g_files["msgs"] = keep;
  }
  g_files["msgs"].assign(5000, 0xFF);
  { Rig r; CHECK(r.sees("Welcome!")); }
  g_files.clear();
}

static void signal_and_details() {
  Rig r; named(r); r.run(3000);
  CHECK(r.sees("-58 dBm  1 mesh hop  1 hop"));          // People: Alice
  pick(r, "Alice");
  CHECK(r.sees("-58 dBm  1 mesh hop  1 hop"));
  r.type("Hi"); r.key(KEY_ENTER); r.run(6000);
  CHECK(r.sees("18:04  -58 dBm  1 mesh hop  1 hop"));
  r.shot("15-signal");
  r.key(KEY_UP); r.key(KEY_ENTER); r.key(KEY_DOWN); r.key(KEY_DOWN);
  CHECK(r.sees("Details") && r.sees("React"));
  r.key(KEY_ENTER);
  CHECK(r.sees("Message details") && r.sees("9.5 dB") && r.sees("single packet") && r.sees("verified") && r.sees("Written"));
  r.shot("16-details-in");
  r.key(KEY_LEFT);
  CHECK(r.sees("Message..."));
  r.key(KEY_UP); r.key(KEY_UP); r.key(KEY_ENTER); r.key(KEY_DOWN); r.key(KEY_DOWN); r.key(KEY_ENTER);
  CHECK(r.sees("delivered") && r.sees("Attempts") && r.sees("Receipt RSSI"));
  r.shot("17-details-out");
  r.tap(10, 10); r.tap(120, 10);
  CHECK(r.sees("Last announce") && r.sees("1 received, 1 sent, 1 delivered"));
  r.shot("18-person");
  r.tap(10, 10);
  Person p; r.net.contact(0, p);
  MsgIn m = msg(p.addr, "Who am I?"); m.verified = false; r.ui.onMessage(m); r.run(20);
  CHECK(r.sees("sender not verified"));
}

static void replies_and_reactions() {
  Rig r; named(r); r.run(3000); pick(r, "Alice");
  Person p; r.net.contact(0, p);
  r.type("Meet at the bridge"); r.key(KEY_ENTER); r.run(100);
  uint8_t mine[MSGR_ID]; memcpy(mine, r.net.messageId(1), MSGR_ID);
  MsgIn m = msg(p.addr, "Which one?"); m.reply_to = mine; r.ui.onMessage(m);
  m = msg(p.addr, ""); m.reaction_to = mine; m.reaction = "\xF0\x9F\x91\x8D"; r.ui.onMessage(m); r.run(20);
  CHECK(r.sees("[Meet at the bridge] Which"));
  r.shot("19-reaction");
  const auto text = r.hal.canvas.text;
  m = msg(p.addr, ""); m.reaction_to = m.id; m.reaction = "x"; r.ui.onMessage(m); r.run(20);   // to something unknown
  CHECK(r.hal.canvas.text.size() == text.size());
  std::string longer; for (int i = 0; i < 180; i++) longer += "word" + std::to_string(i) + " ";
  r.ui.onMessage(msg(p.addr, longer.c_str())); r.run(20);
  CHECK(r.sees("word179"));
  r.ui.drag(500); r.run(20);
  CHECK(!r.sees("word179") && r.sees("word100"));
}

// The emoji the last reaction() sent.
static bool sent(Rig& r, const char* emoji) { return !strcmp(r.net.reacted, emoji); }
static void reacting() {
  uint8_t alice[MSGR_ADDR];
  {
    Rig r; named(r); r.run(3000); pick(r, "Alice");
    Person p; r.net.contact(0, p); memcpy(alice, p.addr, MSGR_ADDR);
    MsgIn m = msg(p.addr, "Shall we meet at the bridge"); uint8_t id[MSGR_ID]; memcpy(id, m.id, MSGR_ID); r.ui.onMessage(m); r.run(20);
    auto open = [&] { r.key(KEY_UP); r.key(KEY_ENTER); CHECK(r.sees("React")); r.key(KEY_DOWN); r.key(KEY_ENTER); CHECK(r.sees("React") && !r.sees("Message...")); };
    open(); r.shot("23-react");
    r.key(KEY_ENTER);                                           // the first of the quick row
    CHECK(sent(r, "\xF0\x9F\x91\x8D") && !memcmp(r.net.reacted_to, id, MSGR_ID));
    CHECK(r.sees("Message...") && r.sees("you") && r.sees("you..."));
    r.run(4000);
    CHECK(r.sees("you") && !r.sees("you..."));                  // delivered, and Alice had nothing to answer
    m = msg(p.addr, ""); m.reaction_to = id; m.reaction = "\xF0\x9F\x98\xAE"; r.ui.onMessage(m); r.run(20);
    CHECK(!r.sees("?"));                                        // theirs beside it, and there is a picture for it
    r.shot("24-both-reacted");
    r.key(KEY_ENTER);                                           // nothing highlighted any more: no menu
    CHECK(r.sees("Message..."));
    open(); r.tap(3 * 53 + 20, 45);                             // touch, the fourth of the quick row
    CHECK(sent(r, "\xF0\x9F\x98\xAE"));
    open(); r.key(KEY_ENTER); CHECK(sent(r, "\xF0\x9F\x98\xAE"));   // now the first
    open(); r.key(KEY_RIGHT); r.key(KEY_ENTER); CHECK(sent(r, "\xF0\x9F\x91\x8D"));
    open(); r.tap(3 * 32 + 5, 75); CHECK(sent(r, "\xF0\x9F\x8E\x89"));  // the grid's fourth
    open(); r.key(KEY_DOWN); r.key(KEY_DOWN); r.key(KEY_UP); r.key(KEY_RIGHT); r.key(KEY_ENTER); CHECK(sent(r, "\xE2\x9D\xA4\xEF\xB8\x8F"));
    open(); for (int i = 0; i < 40; i++) r.key(KEY_DOWN);
    r.shot("25-react-end");
    for (int i = 0; i < 12; i++) r.key(KEY_RIGHT);
    r.key(KEY_ENTER); CHECK(sent(r, "\xE2\x98\xA0\xEF\xB8\x8F"));   // the very last
    open(); r.ui.drag(-2000); r.run(20); r.tap(7 * 32 + 5, 70 + 5 * 28 + 5); CHECK(sent(r, "\xE2\x98\xA0\xEF\xB8\x8F"));
    open(); r.ui.drag(-2000); r.run(20); r.tap(9 * 32 + 5, 70 + 5 * 28 + 5); CHECK(r.sees("React") || r.sees("Message..."));   // the empty end
    if (!r.sees("Message...")) r.key(KEY_BACKSPACE);
    CHECK(r.sees("Message..."));
    open(); r.tap(10, 10); CHECK(r.sees("Message..."));         // the arrow goes back, wherever the highlight is
    open(); r.key(KEY_LEFT); CHECK(r.sees("Message..."));
    r.run(20000);
  }
  {   // ours and the whole id are still there after a restart
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice); ui.begin();
    auto go = [&](int k) { ui.key(k); fake_ms += 10; ui.loop(); };
    go(KEY_ENTER); CHECK(hal.canvas.text.find("you") != std::string::npos);
    go(KEY_UP); go(KEY_ENTER); CHECK(hal.canvas.text.find("React") != std::string::npos);
  }
  {   // Carol is out of range; and what did not get there cannot be reacted to
    Rig r; named(r); r.run(3000); pick(r, "Carol");
    Person p; for (int i = 0; i < r.net.contactCount(); i++) if (r.net.contact(i, p) && !strcmp(p.name, "Carol")) break;
    r.ui.onMessage(msg(p.addr, "Hi")); r.run(20);
    r.key(KEY_UP); r.key(KEY_ENTER); r.key(KEY_DOWN); r.key(KEY_ENTER); r.key(KEY_ENTER); r.run(8000);
    CHECK(r.sees("not delivered")); r.shot("26-reaction-failed");
    r.type("Hello?"); r.key(KEY_ENTER); r.run(8000);
    r.key(KEY_UP); r.key(KEY_ENTER); CHECK(r.sees("Send again") && !r.sees("React"));
  }
  {   // messages saved by the version before: read, with only the start of their ids
    std::string old("ALM2", 4); old.append((char*)alice, MSGR_ADDR); old += '\0'; old.append(4, '\1'); old += '\3'; old += '\0';
    std::string more(4 + 8 + 2 + 2 + 1 + 3 + 1 + 4 + 4 + 24, '\0'); more[4] = 5; old += more + "old"; g_files["msgs"].assign(old.begin(), old.end());
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice); ui.begin();
    auto go = [&](int k) { ui.key(k); fake_ms += 10; ui.loop(); };
    go(KEY_ENTER); CHECK(hal.canvas.text.find("old") != std::string::npos);
    go(KEY_UP); go(KEY_ENTER); CHECK(hal.canvas.text.find("Reply") != std::string::npos && hal.canvas.text.find("React") == std::string::npos);
  }
}

static void pictures() {
  const auto pic = file("picture.jpg");
  uint8_t alice[MSGR_ADDR];
  auto spot = [](Rig& r, int x, int y) { return r.hal.canvas.getBuffer()[y * DECK_W + x]; };
  {
    Rig r; named(r); r.run(3000); pick(r, "Alice");
    Person p; r.net.contact(0, p); memcpy(alice, p.addr, MSGR_ADDR);
    r.ui.onTransfer(4000, 12000); r.run(20);
    CHECK(r.sees("Receiving: 4 of 12 KB"));
    r.shot("20-receiving");
    r.ui.onTransfer(0, 0); r.run(20);
    CHECK(!r.sees("Receiving"));
    r.ui.onMessage(msg(p.addr, "The view from the ridge", &pic)); r.run(20);
    CHECK(r.sees("picture..."));
    r.run(2000);
    CHECK(!r.sees("picture...") && r.sees("The view from the ridge"));
    r.shot("21-picture");
    r.tap(100, 100);
    CHECK(!r.sees("Message..."));
    r.run(3000);
    CHECK(!r.sees("Opening"));
    const uint16_t sky = spot(r, 160, 20), grass = spot(r, 160, 225);
    CHECK((sky & 31) > 18 && (grass >> 5 & 63) > (grass >> 11) * 2);     // blue above, green below
    r.shot("22-full-screen");
    r.tap(100, 100);
    CHECK(r.sees("Message..."));
    r.key(KEY_UP); r.key(KEY_ENTER);
    CHECK(r.sees("View picture"));
    r.key(KEY_DOWN); r.key(KEY_DOWN); r.key(KEY_DOWN); r.key(KEY_ENTER);
    CHECK(r.sees("400 x 300"));
    r.key(KEY_LEFT); r.tap(10, 10);
    CHECK(r.sees("[picture] The view"));
    std::vector<uint8_t> webp = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P' };
    webp.resize(3000);
    r.ui.onMessage(msg(p.addr, "", &webp, "webp")); r.run(20);
    CHECK(r.sees("[a picture this device"));
    CHECK(pics() == 1);
    r.run(20000);
  }
  {   // still there after a restart, and files nobody needs are not
    g_files["pic7"] = pic;
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice);
    ui.begin();
    CHECK(pics() == 1);
    ui.key(KEY_ENTER); for (int i = 0; i < 200; i++) { fake_ms += 10; ui.loop(); }
    CHECK(hal.canvas.text.find("The view from the ridge") != std::string::npos && hal.canvas.text.find("picture...") == std::string::npos);
    CHECK(hal.canvas.text.find("-97 dBm  3 mesh hops  1 hop") != std::string::npos);
    // many: the oldest make room, by number and by size
    for (int i = 0; i < 30; i++) ui.onMessage(msg(alice, "one more", &pic));
    CHECK(pics() == DECK_PICS);
    auto large = pic; large.resize(600000);
    for (int i = 0; i < 6; i++) ui.onMessage(msg(alice, "large", &large));
    size_t sum = 0; for (auto& f : g_files) if (!f.first.compare(0, 3, "pic")) sum += f.second.size();
    CHECK(sum <= DECK_PIC_BYTES && sum > DECK_PIC_BYTES / 2);
    hal.full = true;
    ui.onMessage(msg(alice, "no room", &pic)); fake_ms += 10; ui.loop();
    CHECK(hal.canvas.text.find("there is no") != std::string::npos);
    hal.full = false;
    for (int i = 0; i < DECK_MAX_MSGS; i++) ui.onMessage(msg(alice, "text"));
    CHECK(pics() == 0);
  }
  {   // not kept: in memory only, until that is turned on
    g_files.clear();
    Rig r; named(r); r.run(3000); pick(r, "Alice");
    DeckPrefs off; off.keep_msgs = 0; g_files["ui"].assign((uint8_t*)&off, (uint8_t*)&off + sizeof(off));
    Hal hal; DemoMessenger net; DeckUi ui(hal, net);
    net.begin(nullptr); net.setName("Rob"); net.addContact(alice);
    ui.begin();
    ui.onMessage(msg(alice, "secret", &pic));
    ui.key(KEY_ENTER); for (int i = 0; i < 200; i++) { fake_ms += 10; ui.loop(); }
    CHECK(pics() == 0 && hal.canvas.text.find("secret") != std::string::npos && hal.canvas.text.find("picture...") == std::string::npos);
    ui.key(KEY_LEFT); ui.key(KEY_RIGHT); ui.key(KEY_RIGHT);
    for (int i = 0; i < 3; i++) ui.key(KEY_DOWN);
    ui.key(KEY_ENTER); fake_ms += 10; ui.loop();
    CHECK(hal.canvas.text.find("saved on this device") != std::string::npos);
    CHECK(pics() == 1);
  }
}

// More messages than there is room for, odd texts, every key and tap on every screen.
static void rough_handling(uint32_t seed) {
  const auto pic = file("picture.jpg");
  Rig r; named(r); r.run(3000);
  Person p; r.net.heard(0, p);
  char big[700]; memset(big, 'W', sizeof(big) - 1); big[sizeof(big) - 1] = 0;
  const char* odd[] = { "", "\n\n\n", "> ", "> only a quote", big, "\xF0\x9F\x91", "\xFF\xFE\x80", "\x01\x80\x80", "a\tb\rc", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD\xF0\x9F\x91\x8D" };
  for (int i = 0; i < 250; i++) { r.ui.onMessage(msg(p.addr, odd[i % 10], i % 7 ? nullptr : &pic)); r.run(10); }
  auto rnd = [&](int n) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) % n); };
  static const int KEYS[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_CLICK, KEY_ENTER, KEY_BACKSPACE, 'a', 'y', 'n', ' ' };
  for (int i = 0; i < 10000; i++) {
    const int what = rnd(20);
    if (what < 11) r.ui.key(KEYS[rnd(11)]);
    else if (what < 16) r.ui.tap(rnd(DECK_W), rnd(DECK_H));
    else if (what < 18) r.ui.drag(rnd(121) - 60);
    else if (what < 19) { MsgIn m = msg(p.addr, odd[rnd(10)], rnd(4) ? nullptr : &pic); if (!rnd(5)) { m.reaction_to = m.id; m.reaction = odd[rnd(10)]; } if (!rnd(5)) m.reply_to = m.id; m.verified = rnd(2); r.ui.onMessage(m); r.ui.onTransfer(rnd(3) * 500, rnd(2) * 1000); }
    fake_ms += rnd(400);
    r.ui.loop();
  }
  CHECK(r.hal.pushes > 300);
}

int main(int argc, char** argv) {
  const int part = argc > 1 ? atoi(argv[1]) : 0;
  if (argc > 2) g_dir = argv[2];
#define RUN(p, t) do { if (part && part != p) break; g_files.clear(); printf("%s\n", #t); t(); } while (0)
  RUN(1, first_start);
  RUN(1, people_are_sorted_and_the_highlight_stays);
  RUN(1, a_message_is_delivered_and_answered);
  RUN(1, a_failed_message_can_be_sent_again);
  RUN(1, a_reply_quotes);
  RUN(1, someone_writes_first);
  RUN(1, screen_sleeps_and_wakes);
  RUN(1, settings);
  RUN(1, messages_survive_a_restart);
  RUN(1, signal_and_details);
  RUN(1, replies_and_reactions);
  RUN(1, reacting);
  RUN(1, pictures);
  if (part != 1) { printf("rough_handling\n"); rough_handling(part * 7 + 1); }
  printf("%d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
