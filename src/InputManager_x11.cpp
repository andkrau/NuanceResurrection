// InputManager implementation for Linux: the keyboard through X11 key events,
// game controllers through the kernel's evdev interface (no SDL2 dependency)
#ifndef _WIN32

#include "InputManager.h"
#include "joystick.h"
#include "NuonEnvironment.h"
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/input.h>

extern NuonEnvironment nuonEnv;

InputManager::~InputManager() {}

static constexpr const char* INPUT_DIR = "/dev/input";
static constexpr int NUM_AXES = 8;
static constexpr int NUM_POVS = 4;
static constexpr int AXIS_DEADZONE = 10;  // of 128: worn sticks do not rest exactly in the middle
static constexpr int AXIS_HELD = 64;      // an axis acts as a button past half travel

// The axes in the order JOYAXIS_<idx> numbers them, the same as DirectInput's
static const uint16 kAxisCode[NUM_AXES] = { ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_THROTTLE, ABS_RUDDER };

static constexpr size_t BITS_PER_LONG = 8 * sizeof(unsigned long);
static constexpr size_t BitLongs(const size_t bits) { return (bits + BITS_PER_LONG - 1) / BITS_PER_LONG; }
static bool TestBit(const unsigned long* bits, const unsigned int bit)
{
  return (bits[bit / BITS_PER_LONG] >> (bit % BITS_PER_LONG)) & 1;
}

struct PadState
{
  std::vector<bool> buttons;
  int axes[NUM_AXES] = {};        // -128..127, right and down positive
  bool povs[NUM_POVS][4] = {};    // up, right, down, left
};

// An opened controller
struct Pad
{
  int fd = -1;
  std::string node;               // "event<n>"
  Joystick info = {};
  std::vector<uint16> buttonCodes; // JOYBUT_<idx> is the idx-th button the controller has
  bool hasAxis[NUM_AXES] = {};
  bool isTrigger[NUM_AXES] = {};  // rests at its minimum
  bool hasPov[NUM_POVS] = {};
  bool hasDpadButtons = false;    // the d-pad is four buttons, shown as POV 0
  ControllerButtonMapping defaults[16]; // the standard layout on this controller

  int ButtonIndex(const uint16 code) const {
    for (size_t i = 0; i < buttonCodes.size(); i++)
      if (buttonCodes[i] == code) return (int)i;
    return INT_MAX;
  }

  void SetDefaults(const input_id& id) {
    // Bottom, right, left and top face button, shoulders, back and start
    int south, east, west, north, l, r, back, start;

    // Logitech's F310, F510 and F710 with the switch on their back at D, and most other pads that
    // number their buttons rather than name them. (At X, they are Xbox pads.)
    const bool isLogitechD = (id.vendor == 0x046d) && ((id.product == 0xc216) || (id.product == 0xc218) || (id.product == 0xc219));
    if (isLogitechD || (buttonCodes[0] < BTN_GAMEPAD)) {
      west = 0; south = 1; east = 2; north = 3; l = 4; r = 5; back = 8; start = 9;
    } else {
      south = ButtonIndex(BTN_A); east = ButtonIndex(BTN_B); west = ButtonIndex(BTN_X); north = ButtonIndex(BTN_Y);
      l = ButtonIndex(BTN_TL); r = ButtonIndex(BTN_TR); back = ButtonIndex(BTN_SELECT); start = ButtonIndex(BTN_START);
    }
    // The right stick is RX/RY, or Z/RZ on pads without those
    const bool hasR = hasAxis[3] && hasAxis[4];

    const auto button = [](int idx) { return ControllerButtonMapping(InputManager::JOYBUT, idx, 0); };
    for (ControllerButtonMapping& m : defaults) m = button(INT_MAX);
    defaults[CTRLR_BITNUM_BUTTON_B] = button(south);
    defaults[CTRLR_BITNUM_BUTTON_A] = button(east);
    defaults[CTRLR_BITNUM_BUTTON_C_LEFT] = button(west);
    defaults[CTRLR_BITNUM_BUTTON_C_UP] = button(north);
    defaults[CTRLR_BITNUM_BUTTON_L] = button(l);
    defaults[CTRLR_BITNUM_BUTTON_R] = button(r);
    defaults[CTRLR_BITNUM_BUTTON_NUON] = button(back);
    defaults[CTRLR_BITNUM_BUTTON_START] = button(start);
    defaults[CTRLR_BITNUM_BUTTON_C_RIGHT] = ControllerButtonMapping(InputManager::JOYAXIS, hasR ? 3 : 2, 1);
    defaults[CTRLR_BITNUM_BUTTON_C_DOWN] = ControllerButtonMapping(InputManager::JOYAXIS, hasR ? 4 : 5, 1);
    defaults[CTRLR_BITNUM_DPAD_UP] = ControllerButtonMapping(InputManager::JOYPOV, 0, 0);
    defaults[CTRLR_BITNUM_DPAD_RIGHT] = ControllerButtonMapping(InputManager::JOYPOV, 0, 1);
    defaults[CTRLR_BITNUM_DPAD_DOWN] = ControllerButtonMapping(InputManager::JOYPOV, 0, 2);
    defaults[CTRLR_BITNUM_DPAD_LEFT] = ControllerButtonMapping(InputManager::JOYPOV, 0, 3);
  }

  // Takes an opened device. False if it is not a game controller.
  bool Identify() {
    unsigned long keys[BitLongs(KEY_CNT)] = {};
    unsigned long abs[BitLongs(ABS_CNT)] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0) return false;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) < 0) return false;

    // Tablets and touchscreens have absolute axes and buttons too
    if (!TestBit(abs, ABS_X) || !TestBit(abs, ABS_Y) || TestBit(keys, BTN_TOUCH) || TestBit(keys, BTN_TOOL_PEN)) return false;

    for (unsigned int code = BTN_JOYSTICK; code < BTN_DIGI; code++)
      if (TestBit(keys, code)) buttonCodes.push_back((uint16)code);
    if (buttonCodes.empty()) return false;
    for (unsigned int code = BTN_TRIGGER_HAPPY1; code <= BTN_TRIGGER_HAPPY40; code++)
      if (TestBit(keys, code)) buttonCodes.push_back((uint16)code);

    for (int i = 0; i < NUM_AXES; i++) hasAxis[i] = TestBit(abs, kAxisCode[i]);
    // With the right stick on RX/RY, Z and RZ are the analog triggers
    isTrigger[2] = isTrigger[5] = hasAxis[3] && hasAxis[4];
    for (int i = 0; i < NUM_POVS; i++) hasPov[i] = TestBit(abs, ABS_HAT0X + 2 * i) && TestBit(abs, ABS_HAT0Y + 2 * i);
    hasDpadButtons = !hasPov[0] && TestBit(keys, BTN_DPAD_UP);

    input_id id = {};
    ioctl(fd, EVIOCGID, &id);
    // Made from what the controller says it is, so that it is found again in any USB port.
    // Data4[7] tells apart several of the same kind (see OpenPad).
    info.guid.Data1 = ((uint32)id.vendor << 16) | id.product;
    info.guid.Data2 = id.bustype;
    info.guid.Data3 = id.version;
    info.guid.Data4[0] = 1; // never the all-zero GUID, which means no joystick

    if (ioctl(fd, EVIOCGNAME(sizeof(info.tszName) - 1), info.tszName) < 0)
      snprintf(info.tszName, sizeof(info.tszName), "Controller %04x:%04x", id.vendor, id.product);

    SetDefaults(id);
    return true;
  }

  // Reads what is held now. False if the controller is gone.
  bool Read(PadState& state) const {
    unsigned long keys[BitLongs(KEY_CNT)] = {};
    if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0) return false;

    state.buttons.resize(buttonCodes.size());
    for (size_t i = 0; i < buttonCodes.size(); i++) state.buttons[i] = TestBit(keys, buttonCodes[i]);

    for (int i = 0; i < NUM_AXES; i++) {
      state.axes[i] = 0;
      if (!hasAxis[i]) continue;
      input_absinfo a = {};
      if (ioctl(fd, EVIOCGABS(kAxisCode[i]), &a) < 0) return false;
      if (a.maximum <= a.minimum) continue;
      const int64_t range = (int64_t)a.maximum - a.minimum;
      const int64_t travel = (int64_t)a.value - a.minimum;
      int64_t v = isTrigger[i] ? (travel * 127 / range) : (travel * 255 / range - 128);
      if (v > -AXIS_DEADZONE && v < AXIS_DEADZONE) v = 0;
      state.axes[i] = (int)(v < -128 ? -128 : v > 127 ? 127 : v);
    }

    for (int i = 0; i < NUM_POVS; i++) {
      bool* const dirs = state.povs[i];
      dirs[0] = dirs[1] = dirs[2] = dirs[3] = false;
      if (hasPov[i]) {
        input_absinfo x = {}, y = {};
        if ((ioctl(fd, EVIOCGABS(ABS_HAT0X + 2 * i), &x) < 0) || (ioctl(fd, EVIOCGABS(ABS_HAT0Y + 2 * i), &y) < 0)) return false;
        dirs[0] = y.value < 0;
        dirs[1] = x.value > 0;
        dirs[2] = y.value > 0;
        dirs[3] = x.value < 0;
      }
    }
    if (hasDpadButtons) {
      state.povs[0][0] = TestBit(keys, BTN_DPAD_UP);
      state.povs[0][1] = TestBit(keys, BTN_DPAD_RIGHT);
      state.povs[0][2] = TestBit(keys, BTN_DPAD_DOWN);
      state.povs[0][3] = TestBit(keys, BTN_DPAD_LEFT);
    }
    return true;
  }
};

// Is the controller input a mapping names held?
static bool IsHeld(const PadState& s, const ControllerButtonMapping& m)
{
  switch (m.type) {
    case InputManager::JOYBUT:
      return (m.idx >= 0) && ((size_t)m.idx < s.buttons.size()) && s.buttons[m.idx];
    case InputManager::JOYAXIS:
      if ((m.idx < 0) || (m.idx >= NUM_AXES)) return false;
      return m.subIdx ? (s.axes[m.idx] >= AXIS_HELD) : (s.axes[m.idx] <= -AXIS_HELD);
    case InputManager::JOYPOV:
      return (m.idx >= 0) && (m.idx < NUM_POVS) && (m.subIdx >= 0) && (m.subIdx < 4) && s.povs[m.idx][m.subIdx];
    default:
      return false;
  }
}

// Every player has the keyboard, and a controller if one is assigned. Player 1 is always
// connected. Players 2-4 are connected only if they have a controller or at least one key set.
class InputManagerImpl : public InputManager
{
private:
  unsigned int player1Slot; // Z switches player 1 to the remote's slot (0) and back, unless a player has Z as a button
  uint16 keyButtons[MAX_PLAYERS];
  // Each player's controller as last read, for key events between reads
  uint16 joyButtons[MAX_PLAYERS];
  int8 joyAnalog[MAX_PLAYERS][2];

  std::vector<Pad> pads;
  std::vector<Joystick> joysticks; // the pads' info, for EnumJoysticks
  int playerPad[MAX_PLAYERS];      // index into pads, or -1
  int grabbedPad;                  // the one being bound in the Input Mapping panel, or -1
  PadState grabbedLast;            // what it showed when last read
  int inotifyFd;
  std::set<std::string> deniedNodes; // already warned about

  void Apply(CONTROLLER_CALLBACK applyState) const {
    for (unsigned int p = 1; p < MAX_PLAYERS; p++)
      ControllerSetConnected(PlayerSlot(p), (playerPad[p] >= 0) || nuonEnv.PlayerHasKeyMapping(p));
    if (!applyState) return;
    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      const uint32 slot = (p == 0) ? player1Slot : PlayerSlot(p);
      if ((p == 0) || ControllerIsConnected(slot))
        applyState(slot, keyButtons[p] | joyButtons[p], joyAnalog[p][0], joyAnalog[p][1]);
    }
  }

  // Returns whether any player has the key as a button
  bool SetKey(int16 vkey, bool down) {
    bool isMapped = false;
    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      const uint16 buttons = nuonEnv.GetCTRLRButtonsFromMapping(ControllerButtonMapping(KEY, vkey, 0), p);
      if (down) keyButtons[p] |= buttons;
      else keyButtons[p] &= (uint16)~buttons;
      isMapped |= (buttons != 0);
    }
    return isMapped;
  }

  // Gives every player the controller the config names, and player 1 the first free one if that is not there
  void AssignPads() {
    joysticks.clear();
    for (const Pad& pad : pads) joysticks.push_back(pad.info);

    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      playerPad[p] = -1;
      for (size_t i = 0; i < pads.size(); i++)
        if (pads[i].info.guid == nuonEnv.GetControllerJoystick(p)) playerPad[p] = (int)i;
      joyButtons[p] = 0;
      joyAnalog[p][0] = joyAnalog[p][1] = 0;
    }
    for (size_t i = 0; (i < pads.size()) && (playerPad[0] < 0); i++) {
      bool isUsed = false;
      for (unsigned int p = 1; p < MAX_PLAYERS; p++) isUsed |= (playerPad[p] == (int)i);
      if (!isUsed) playerPad[0] = (int)i;
    }
  }

  // The user is probably not in a local desktop session, which is what gives access to controllers
  void WarnDenied(const std::string& node) {
    // Only for game controllers: joydev gives those (and not keyboards) a js<n>
    const std::string sysDir = "/sys/class/input/" + node + "/device";
    DIR* dir = opendir(sysDir.c_str());
    if (!dir) return;
    bool isJoystick = false;
    while (const dirent* e = readdir(dir))
      isJoystick |= (strncmp(e->d_name, "js", 2) == 0);
    closedir(dir);
    if (isJoystick && deniedNodes.insert(node).second)
      fprintf(stderr, "[Input] No permission to read the controller at %s/%s\n", INPUT_DIR, node.c_str());
  }

  // Opens a device if it is a game controller that is not open yet
  bool OpenPad(const std::string& node) {
    if (node.compare(0, 5, "event") != 0) return false;
    for (const Pad& pad : pads)
      if (pad.node == node) return false;

    Pad pad;
    pad.node = node;
    pad.fd = open((std::string(INPUT_DIR) + "/" + node).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (pad.fd < 0) {
      if (errno == EACCES) WarnDenied(node);
      return false;
    }
    if (!pad.Identify()) {
      close(pad.fd);
      return false;
    }
    for (size_t i = 0; i < pads.size(); i++) {
      if (pads[i].info.guid == pad.info.guid) {
        pad.info.guid.Data4[7]++;
        i = (size_t)-1; // look again for the new number
      }
    }
    fprintf(stderr, "[Input] Controller connected: %s\n", pad.info.tszName);
    deniedNodes.erase(node);
    pads.push_back(pad);
    return true;
  }

  void ClosePad(const size_t i) {
    fprintf(stderr, "[Input] Controller disconnected: %s\n", pads[i].info.tszName);
    close(pads[i].fd);
    pads.erase(pads.begin() + i);
    if (grabbedPad == (int)i) grabbedPad = -1;
    else if (grabbedPad > (int)i) grabbedPad--;
    AssignPads();
  }

  // Opens controllers plugged in since the last call
  void CheckHotplug() {
    if (inotifyFd < 0) return;
    alignas(inotify_event) char buf[4096];
    bool isNew = false;
    ssize_t len;
    while ((len = read(inotifyFd, buf, sizeof(buf))) > 0) {
      for (ssize_t pos = 0; pos < len; ) {
        const inotify_event* e = (const inotify_event*)(buf + pos);
        // A new device is often not readable until udev has set its permissions (IN_ATTRIB)
        if (e->len) isNew |= OpenPad(e->name);
        pos += (ssize_t)(sizeof(inotify_event) + e->len);
      }
    }
    if (isNew) AssignPads();
  }

  // Does the player still have the built-in controller layout? It is numbered for an Xbox pad, so
  // the controller's own version of it is used instead.
  static bool HasStockMapping(const unsigned int player) {
    for (unsigned int bit = 0; bit < 16; bit++)
      if (!(nuonEnv.GetMappingForCTRLRBitnum(bit, player) == nuonEnv.GetDefaultMappingForCTRLRBitnum(bit, player))) return false;
    return true;
  }

  // The controller input for a player's button
  ControllerButtonMapping PadMapping(const unsigned int player, const unsigned int bit, const bool isStock) const {
    const ControllerButtonMapping& m = nuonEnv.GetMappingForCTRLRBitnum(bit, player);
    if ((playerPad[player] < 0) || (!isStock && (m.type != KEY))) return m;
    // A button set to a key works from the controller too, where the standard layout has it,
    // unless that input has been given to another button
    const ControllerButtonMapping& def = pads[playerPad[player]].defaults[bit];
    if (!isStock) {
      for (unsigned int other = 0; other < 16; other++)
        if (nuonEnv.GetMappingForCTRLRBitnum(other, player) == def) return ControllerButtonMapping(JOYBUT, INT_MAX, INT_MAX);
    }
    return def;
  }

  // Calls anyPressed (when given) with the first input pressed since the last call
  void ReportAnyPressed(const PadState& s, ANYPRESSED_CALLBACK anyPressed, void* anyCtx) {
    const PadState last = grabbedLast;
    grabbedLast = s;
    if (!anyPressed) return;

    const auto report = [&](InputType type, int idx, int subIdx) {
      const ControllerButtonMapping m(type, idx, subIdx);
      if (!IsHeld(s, m) || IsHeld(last, m)) return false;
      anyPressed(anyCtx, type, idx, subIdx);
      return true;
    };
    for (int i = 0; i < NUM_POVS; i++) {
      // A diagonal is not clear enough to bind
      if (s.povs[i][0] + s.povs[i][1] + s.povs[i][2] + s.povs[i][3] != 1) continue;
      for (int dir = 0; dir < 4; dir++)
        if (report(JOYPOV, i, dir)) return;
    }
    // Buttons before axes: some triggers are both
    for (int i = 0; i < (int)s.buttons.size(); i++)
      if (report(JOYBUT, i, 0)) return;
    for (int i = 0; i < NUM_AXES; i++)
      if (report(JOYAXIS, i, 0) || report(JOYAXIS, i, 1)) return;
  }

public:
  InputManagerImpl() : InputManager(), player1Slot(1), keyButtons{}, joyButtons{}, joyAnalog{},
    playerPad{ -1, -1, -1, -1 }, grabbedPad(-1), inotifyFd(-1) {}

  ~InputManagerImpl() {
    for (const Pad& pad : pads) close(pad.fd);
    if (inotifyFd >= 0) close(inotifyFd);
  }

  bool Init(HWND) override {
    // Watch before looking, so that nothing is missed in between
    inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotifyFd >= 0) inotify_add_watch(inotifyFd, INPUT_DIR, IN_CREATE | IN_ATTRIB);

    // In the order they were connected
    std::set<std::pair<int, std::string>> nodes;
    if (DIR* dir = opendir(INPUT_DIR)) {
      while (const dirent* e = readdir(dir))
        if (strncmp(e->d_name, "event", 5) == 0) nodes.insert({ atoi(e->d_name + 5), e->d_name });
      closedir(dir);
    }
    for (const auto& node : nodes) OpenPad(node.second);
    AssignPads();

    Apply(nullptr);
    return true;
  }

  void Activate() override {}

  bool SetJoystick(unsigned int player, int idx) override {
    if ((player >= MAX_PLAYERS) || (idx >= (int)pads.size())) return false;
    playerPad[player] = (idx >= 0) ? idx : -1;
    joyButtons[player] = 0;
    joyAnalog[player][0] = joyAnalog[player][1] = 0;
    Apply(nullptr);
    return true;
  }

  int GetJoystick(unsigned int player) const override { return (player < MAX_PLAYERS) ? playerPad[player] : -1; }

  bool GetPadMapping(unsigned int player, unsigned int bitnum, InputType* type, int* idx, int* subIdx) const override {
    if ((player >= MAX_PLAYERS) || (bitnum >= 16) || (playerPad[player] < 0)) return false;
    const ControllerButtonMapping m = PadMapping(player, bitnum, HasStockMapping(player));
    if ((m.type == KEY) || (m.idx == INT_MAX)) return false;
    *type = m.type;
    *idx = m.idx;
    *subIdx = m.subIdx;
    return true;
  }

  void UpdateState(CONTROLLER_CALLBACK applyState, ANYPRESSED_CALLBACK anyPressed, void* anyCtx) override {
    // Binding an input in the Input Mapping panel: only the grabbed controller
    if (anyPressed) {
      PadState s;
      if ((grabbedPad >= 0) && pads[grabbedPad].Read(s)) ReportAnyPressed(s, anyPressed, anyCtx);
      return;
    }

    CheckHotplug();

    std::vector<PadState> states(pads.size());
    for (size_t i = pads.size(); i-- > 0; ) {
      if (!pads[i].Read(states[i])) {
        states.erase(states.begin() + i);
        ClosePad(i);
      }
    }

    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      joyButtons[p] = 0;
      joyAnalog[p][0] = joyAnalog[p][1] = 0;
      // The same controller can serve more than one player; one being bound serves none
      if ((playerPad[p] < 0) || (playerPad[p] == grabbedPad)) continue;
      const PadState& s = states[playerPad[p]];

      const bool isStock = HasStockMapping(p);
      for (unsigned int bit = 0; bit < 16; bit++)
        if (IsHeld(s, PadMapping(p, bit, isStock))) joyButtons[p] |= (uint16)(1u << bit);

      // Right and up are positive for the NUON. A mapping to an axis's minimum negates it.
      for (unsigned int a = 0; a < 2; a++) {
        const ControllerButtonMapping& m = nuonEnv.GetAnalogMapping(a, p);
        if ((m.idx < 0) || (m.idx >= NUM_AXES)) continue;
        const int v = m.subIdx ? s.axes[m.idx] : -s.axes[m.idx];
        joyAnalog[p][a] = (int8)(v > 127 ? 127 : v);
      }
    }

    Apply(applyState);
  }

  void keyDown(CONTROLLER_CALLBACK applyState, int16 vkey) override {
    SetKey(vkey, true);
    Apply(applyState);
  }

  void keyUp(CONTROLLER_CALLBACK applyState, int16 vkey) override {
    const bool isMapped = SetKey(vkey, false);
    // Z is the remote switch only while no player uses it as a button
    if (vkey == 'Z' && !isMapped) player1Slot = 1 - player1Slot;
    Apply(applyState);
  }

  bool GrabJoystick(HWND, size_t i) override {
    if ((grabbedPad >= 0) || (i >= pads.size())) return false;
    PadState s;
    if (!pads[i].Read(s)) return false;
    grabbedPad = (int)i;
    // Whatever is held as the grab starts is not a new press
    ReportAnyPressed(s, nullptr, nullptr);
    return true;
  }

  void UngrabJoystick() override { grabbedPad = -1; }

  const Joystick* EnumJoysticks(size_t* pNumJoysticks) override {
    *pNumJoysticks = joysticks.size();
    return joysticks.data();
  }
};

InputManager* InputManager::Create() { return new InputManagerImpl(); }

bool InputManager::StrToInputType(const char* str, InputType* type)
{
  if (!strcasecmp("KEY", str)) { *type = KEY; return true; }
  if (!strcasecmp("JOYPOV", str)) { *type = JOYPOV; return true; }
  if (!strcasecmp("JOYAXIS", str)) { *type = JOYAXIS; return true; }
  if (!strcasecmp("JOYBUT", str)) { *type = JOYBUT; return true; }
  return false;
}

const char* InputManager::InputTypeToStr(InputType type)
{
  switch (type) {
    case KEY: return "KEY";
    case JOYPOV: return "JOYPOV";
    case JOYAXIS: return "JOYAXIS";
    case JOYBUT: return "JOYBUT";
    default: return "<unknown>";
  }
}

#endif
