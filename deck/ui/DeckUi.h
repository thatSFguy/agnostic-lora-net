#pragma once

// The T-Deck's screens: chats, people heard, settings. Taken over from the K.I.S.S. Messenger for
// MeshCore (examples/companion_radio/ui-deck in thatSFguy/meshcore-extras), look and drawing
// unchanged. Behind it is a Messenger instead of MeshCore, so channels and the exchange of keys
// are gone: in Reticulum an announce carries the key, and whoever announced can be written to.

#include <Arduino.h>
#include "DeckHal.h"
#include "DeckJpeg.h"
#include "Messenger.h"

#define DECK_MAX_CHATS      32
#define DECK_MAX_MSGS       96
#define DECK_MAX_PEOPLE     64
#define DECK_MAX_HITS       48
#define DECK_COMPOSE_MAX    240
#define DECK_QUICK          6           // emoji in the top row when reacting
#define DECK_PICS           24          // pictures kept, and
#define DECK_PIC_BYTES      2000000UL   // together at most this large; the oldest make room
#define DECK_PIC_CACHE      10          // drawn ones held in memory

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
  uint32_t written;               // by the sender's clock, for one that came in
  uint8_t  mid[MSGR_ID];          // its id: replies and reactions name it. Older saved ones have only 8 bytes
  Signal   sig;                   // how it came in, or how its delivery proof did
  bool     link, unverified;
  uint8_t  pic;                   // its file is "pic<this - 1>"; 0 = no picture
  uint32_t pic_len;
  uint16_t pic_w, pic_h;
  uint8_t* pic_ram;               // the picture itself, when messages are not kept
  char     reaction[24];          // theirs
  char     mine[24];              // ours, and what became of it
  uint8_t  mine_status;           // DMsgStatus
  uint32_t mine_ticket;
  char     text[MSGR_TEXT + 1];
};

struct DPic {                     // a picture as drawn; px NULL = this place is free
  uint16_t  msg;
  bool      full;                 // for the whole screen, not for the chat
  int16_t   w, h;                 // 0 = it could not be drawn
  uint16_t* px;
  uint32_t  used;
};

// Kept in the file "ui". Only ever add at the end.
struct DeckPrefs {
  int8_t  tz_halfhours = 0;       // UTC offset for message times
  uint8_t timeout_idx = 1;        // index into the screen timeout options
  uint8_t keep_msgs = 1;          // save messages and load them at the start
  uint8_t quiet = 0;              // no sounds
  uint8_t recent[DECK_QUICK] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };   // emoji last reacted with, newest first
};

enum class DScreen : uint8_t { CHATS, PEOPLE, SETTINGS, CHAT, ACTIONS, NAME, ABOUT, PROMPT, PICTURE, DETAILS, REACT };
enum class DPrompt : uint8_t { NONE, REMOVE_CHAT, CLEAR_MESSAGES, KEEP_OFF };
enum DAction : uint8_t { ACT_REPLY, ACT_RESEND, ACT_CANCEL, ACT_PICTURE, ACT_DETAILS, ACT_REACT };

// Touch targets, registered while drawing (so they always match the screen).
enum DHitType : uint8_t { HIT_TAB = 1, HIT_BACK, HIT_SEND, HIT_CHAT_ROW, HIT_PERSON_ROW, HIT_MSG, HIT_ACTION,
                          HIT_YES, HIT_NO, HIT_SET_ROW, HIT_REPLY_CANCEL, HIT_PICTURE, HIT_PERSON, HIT_EMOJI };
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
  uint8_t _actions[5];
  int  _num_actions = 0, _action_sel = 0;

  uint16_t _look = 0;             // message whose picture or details are open, or reacted to; 0 = the person's details
  int  _emo_sel = 0, _emo_top = 0;   // the quick row, then the grid; first grid row shown
  uint8_t _emo_quick[DECK_QUICK];
  DPic     _pics[DECK_PIC_CACHE] = {};
  uint32_t _pic_use = 0;
  DeckJpeg* _jpeg = NULL;         // drawing _job's picture from _job_data
  uint8_t* _job_data = NULL;
  DPic     _job = {};
  size_t   _rx_done = 0, _rx_total = 0;   // something large arriving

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
  DMsg* msgById(uint16_t id);
  DMsg* msgByMid(const uint8_t* mid, int chat);
  void addNote(DMsg& m, const char* note);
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
  bool canReact(const DMsg& m) const;
  void startReaction(const DMsg& m);
  void sendReaction(int at);

  // pictures
  bool keepPicture(DMsg& m, const uint8_t* data, size_t len);
  void dropPicture(DMsg& m);
  bool storePicture(DMsg& m);
  const DPic* picture(const DMsg& m, bool full);
  void picStep();
  void picStop();

  // input
  void handleKey(int key);
  void keyChats(int key);
  void keyPeople(int key);
  void keySettings(int key);
  void keyChat(int key);
  void keyActions(int key);
  void keyReact(int key);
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
  void drawPicture();
  void drawDetails();
  void drawReact();
  int  mineWidth(const DMsg& m);
  void drawTransfer();
  void drawPixels(const DPic& p, int x, int y, int top, int bottom);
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
  ~DeckUi();
  void begin();
  void loop();
  // input, from the device or a test
  void key(int key);
  void tap(int x, int y);
  void drag(int dy);

  void onMessage(const MsgIn& m) override;
  void onDelivery(uint32_t ticket, Delivery d, uint8_t attempt, const Signal* receipt) override;
  void onTransfer(size_t done, size_t total) override;
};
