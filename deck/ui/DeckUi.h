#pragma once

// The T-Deck's screens: chats, people heard, settings. Taken over from the K.I.S.S. Messenger for
// MeshCore (examples/companion_radio/ui-deck in thatSFguy/meshcore-extras), look and drawing
// unchanged. Behind it is a Messenger instead of MeshCore, so channels and the exchange of keys
// are gone: in Reticulum an announce carries the key, and whoever announced can be written to.

#include <Arduino.h>
#include "DeckHal.h"
#include "Messenger.h"

#define DECK_MAX_CHATS      32
#define DECK_MAX_MSGS       96
#define DECK_MAX_PEOPLE     64
#define DECK_MAX_HITS       48
#define DECK_COMPOSE_MAX    240

struct DChat {
  uint8_t  addr[MSGR_ADDR];
  char     name[MSGR_NAME];       // as the screen can draw it; the short address if they sent none
  uint8_t  unread;
  uint32_t last;                  // counts up with every message: sorts the list
};

enum DMsgStatus : uint8_t { MSG_IN, MSG_OUT_PENDING, MSG_OUT_DELIVERED, MSG_OUT_FAILED };

struct DMsg {
  uint16_t id;                    // 0 = empty slot
  int8_t   chat;                  // index into _chats; -1 = its chat is gone
  uint8_t  status;                // DMsgStatus
  uint8_t  attempt;               // from 1; 0 = not on the air yet
  uint32_t ticket;                // the messenger's, while it may still report
  uint32_t ts;                    // our clock when sent or received; 0 = not known then
  char     text[MSGR_TEXT + 1];
};

// Kept in the file "ui". Only ever add at the end.
struct DeckPrefs {
  int8_t  tz_halfhours = 0;       // UTC offset for message times
  uint8_t timeout_idx = 1;        // index into the screen timeout options
  uint8_t keep_msgs = 1;          // save messages and load them at the start
  uint8_t quiet = 0;              // no sounds
};

enum class DScreen : uint8_t { CHATS, PEOPLE, SETTINGS, CHAT, ACTIONS, NAME, ABOUT, PROMPT };
enum class DPrompt : uint8_t { NONE, REMOVE_CHAT, CLEAR_MESSAGES, KEEP_OFF };
enum DAction : uint8_t { ACT_REPLY, ACT_RESEND, ACT_CANCEL };

// Touch targets, registered while drawing (so they always match the screen).
enum DHitType : uint8_t { HIT_TAB = 1, HIT_BACK, HIT_SEND, HIT_CHAT_ROW, HIT_PERSON_ROW, HIT_MSG, HIT_ACTION,
                          HIT_YES, HIT_NO, HIT_SET_ROW, HIT_REPLY_CANCEL };
struct DHit { int16_t x, y, w, h; uint8_t type; uint8_t index; };

class DeckUi : public MessengerEvents {
  DeckHal&   _hal;
  Messenger& _net;
  DeckPrefs  _ui;
  DHit _hits[DECK_MAX_HITS];
  int  _num_hits = 0;
  int  _drag_acc = 0;             // touch drag not yet turned into moves
  bool _touch_scrolled = false;   // a list was dragged: show where the finger left it, not the highlight

  DChat    _chats[DECK_MAX_CHATS];
  int      _num_chats = 0;
  DMsg*    _msgs = NULL;          // DECK_MAX_MSGS
  int      _msg_head = 0;         // next slot to write
  uint16_t _next_msg_id = 1;
  uint32_t _seq = 0;
  Person*  _people = NULL;        // DECK_MAX_PEOPLE, newest first, as last drawn
  int      _num_people = 0;

  DScreen _screen = DScreen::CHATS;
  DScreen _prompt_return = DScreen::CHATS;
  DPrompt _prompt = DPrompt::NONE;
  bool    _prompt_yes = true;     // highlighted button
  uint8_t _prompt_addr[MSGR_ADDR];
  char    _prompt_name[MSGR_NAME];

  int  _list_sel = 0, _list_top = 0;
  int  _ppl_sel = 0, _ppl_top = 0;
  uint8_t _ppl_addr[MSGR_ADDR];   // whom the highlight is on: the list reorders itself
  int  _set_sel = 1, _set_top = 0;
  bool _set_edit = false;         // adjusting a value with the trackball
  int  _chat = -1;                // open chat
  int  _sel_msg = -1;             // highlighted message slot in the open chat, -1 = none
  int  _scroll_px = 0;            // open chat scrolled up by touch, pixels
  bool _setup = false;            // first start: pick a name
  uint8_t _actions[4];
  int  _num_actions = 0, _action_sel = 0;

  char _compose[DECK_COMPOSE_MAX + 1];
  int  _compose_len = 0;
  char _reply_prefix[80];         // "> quote\n", sent before the compose text; "" = not replying
  char _reply_label[64];          // shown above the composer

  char _alert[96];
  unsigned long _alert_until = 0;
  bool _dirty = true;
  bool _store_dirty = false;      // messages changed since the last save
  unsigned long _store_due = 0, _next_refresh = 0, _auto_off = 0, _next_rebuild = 0;

  void loadUiPrefs();
  void saveUiPrefs();
  void loadMessages();
  void saveMessages();
  void messagesChanged();
  void clearMessages();
  unsigned long timeoutMillis() const;

  // chats + messages
  void rebuildChats();
  void rebuildPeople();
  int  findChat(const uint8_t* addr) const;
  DMsg* addMsg(int chat, uint8_t status, const char* text);
  DMsg* lastMsg(int chat);
  void markActivity(int chat, bool incoming);
  int  chatMessages(int chat, int* slots, int max);
  int  sortedChats(int* order);
  int  totalUnread() const;
  void openPerson(int row);
  void removeChat();

  // sending
  int  composeLimit() const;
  void sendCompose();
  bool sendText(const char* text);
  void startReply(const DMsg& m);

  // input
  void handleKey(int key);
  void keyChats(int key);
  void keyPeople(int key);
  void keySettings(int key);
  void keyChat(int key);
  void keyActions(int key);
  void keyName(int key);
  void keyPrompt(int key);
  bool composeKey(int key);
  void clearCompose();
  void goTab(int tab);
  void openChat(int idx);
  void openActions();
  void runAction(uint8_t act);
  void activateSetting(int item);
  void adjustSetting(int item, int dir);
  void showPrompt(DPrompt p);
  void showAlert(const char* text, int millis);
  void tapAt(int x, int y);
  void dragBy(int dy);
  void addHit(int x, int y, int w, int h, uint8_t type, uint8_t index);
  void wake();
  enum Sound { S_MESSAGE, S_DELIVERED };
  void sound(Sound s);

  // drawing
  void render();
  void drawAppBar(const char* title, const char* subtitle, bool back, int avatar_chat);
  void drawNav();
  void listWindow(int n, int rows, int& sel, int& top);
  void drawChats();
  void drawPeople();
  void drawSettings();
  void drawChat();
  void drawActions();
  void drawName();
  void drawAbout();
  void drawPrompt();
  void drawCompose(const char* placeholder);
  void drawToast();
  void drawBattery(int right_x, int y);
  void drawAvatar(const uint8_t* addr, const char* name, int cx, int cy, int r);
  int  messageHeight(const DMsg& m);
  void drawMessage(const DMsg& m, int y_bottom, bool selected);
  void describeMessage(const DMsg& m, char* body, int body_size);
  void formatTime(uint32_t ts, char* out, bool clock_only);
  long localDay(uint32_t ts) const;

public:
  DeckUi(DeckHal& hal, Messenger& net) : _hal(hal), _net(net) {}
  ~DeckUi() { free(_msgs); free(_people); }
  void begin();
  void loop();
  // input, from the device or a test
  void key(int key);
  void tap(int x, int y);
  void drag(int dy);

  void onMessage(const uint8_t* addr, const char* text) override;
  void onDelivery(uint32_t ticket, Delivery d, uint8_t attempt) override;
};
