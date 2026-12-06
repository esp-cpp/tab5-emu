// USB host for HID input on the Tab5's USB-A jack: espp::UsbHost drives the
// USB Host library and the HID class driver; each device's report descriptor
// is read with the hid-rp runtime report map and its reports are decoded
// into keyboard / mouse / gamepad state for the HAL.
//
// The host runs the root port in full-speed-only mode so devices behind a
// hub work (IDF has no transaction translator), and its tasks' stacks live
// in PSRAM (internal RAM is what the emulators and DMA compete for).
//
// Two controller families need more than a HID report descriptor: a Switch
// Pro controller (HID, but silent until a host runs its handshake, and its
// full report is vendor-defined) goes to espp::SwitchProHost, and Xbox
// controllers (X-Input / GIP: not HID at all) to espp::XboxHost, a second USB
// Host Library client beside the HID driver. Both decode into gamepad_map's
// GamepadState, which publish_pad() hands to the HAL like a HID gamepad.
#include "tab5-emu.hpp"

#include <map>
#include <variant>

#include "hid-rp-report-map.hpp"
#include "switch_pro_host.hpp"
#include "timer.hpp"
#include "usb_host.hpp"
#include "xbox_host.hpp"

struct Tab5Emu::UsbHid {
  Tab5Emu *emu{nullptr};
  std::unique_ptr<espp::UsbHost> host;
  espp::Logger logger{{.tag = "UsbHid", .level = espp::Logger::Verbosity::DEBUG}}; // DEBUG while validating the hid-rp decoders

  // one decoder per opened device (keyed by the HidDevice pointer)
  using Decoder = std::variant<std::monostate, espp::hid_rp::GamepadDecoder, espp::hid_rp::KeyboardDecoder,
                               espp::hid_rp::MouseDecoder, std::shared_ptr<espp::SwitchProHost>>;
  std::unique_ptr<espp::XboxHost> xbox;
  // SwitchProHost resends a handshake step whose reply is late
  std::unique_ptr<espp::Timer> switch_pro_ticker;
  std::mutex mutex;
  std::map<const espp::UsbHost::HidDevice *, Decoder> decoders;
  // a keyboard can be several HID interfaces (boot + NKRO / media); each keeps
  // its own last report and the HAL sees the union
  std::map<const espp::UsbHost::HidDevice *, espp::hid_rp::KeyboardReport> keyboard_states;
  espp::hid_rp::GamepadReport last_gamepad{}; // for the mapping log
  // per gamepad: the fields of its d-pad (a hat switch and / or the d-pad
  // usages; the decoder folds them and the left stick into one d-pad, and
  // GamepadDetail keeps the d-pad apart) and whether its triggers have been
  // pressed
  struct PadInfo {
    std::vector<espp::hid_rp::ReportField> dpad_fields;
    bool dpad_updown_swapped{false};
    bool triggers_seen{false};
  };
  std::map<const espp::UsbHost::HidDevice *, PadInfo> pad_infos;
  espp::hid_rp::KeyboardReport last_keyboard{};

  void publish_keyboard() {
    espp::hid_rp::KeyboardReport merged{};
    for (const auto &[dev, st] : keyboard_states) {
      for (size_t i = 0; i < sizeof(merged.keys); i++) merged.keys[i] |= st.keys[i];
    }
    if (memcmp(merged.keys, last_keyboard.keys, sizeof(merged.keys)) != 0) {
      std::string usages;
      for (int u = 0; u < 256; u++) {
        if (merged.pressed(static_cast<uint8_t>(u))) usages += fmt::format("{:#x} ", u);
      }
      logger.debug("keyboard: [{}]", usages);
      last_keyboard = merged;
    }
    emu->on_hid_keyboard(merged);
  }

  // A Switch Pro / Xbox controller's GamepadState to the HAL, folded the way
  // the HID gamepad decoder folds a HID gamepad's (Nintendo positions for the
  // cores; the left stick past 40% also drives the d-pad; Capture is Home)
  void publish_pad(const espp::GamepadState &s) {
    using B = espp::GamepadState::Button;
    using A = espp::GamepadState::Axis;
    constexpr int16_t DEAD = 32767 * 2 / 5;
    const int16_t lx = s.axis(A::LeftX), ly = s.axis(A::LeftY);
    GamepadState state{};
    state.a = s.pressed(B::East);
    state.b = s.pressed(B::South);
    state.x = s.pressed(B::North);
    state.y = s.pressed(B::West);
    state.l = s.pressed(B::L1) || s.pressed(B::L2);
    state.r = s.pressed(B::R1) || s.pressed(B::R2);
    state.l2 = s.pressed(B::L2);
    state.r2 = s.pressed(B::R2);
    state.select = s.pressed(B::Select);
    state.start = s.pressed(B::Start);
    state.up = s.pressed(B::Up) || ly < -DEAD;
    state.down = s.pressed(B::Down) || ly > DEAD;
    state.left = s.pressed(B::Left) || lx < -DEAD;
    state.right = s.pressed(B::Right) || lx > DEAD;
    const bool menu = s.pressed(B::Home) || s.pressed(B::Capture) || (state.select && state.start);
    GamepadDetail detail{};
    detail.l1 = s.pressed(B::L1);
    detail.r1 = s.pressed(B::R1);
    detail.has_triggers = true;
    detail.dpad_known = true; // the d-pad alone
    detail.dpad_up = s.pressed(B::Up);
    detail.dpad_down = s.pressed(B::Down);
    detail.dpad_left = s.pressed(B::Left);
    detail.dpad_right = s.pressed(B::Right);
    emu->on_hid_gamepad_state(state, menu, GamepadAxes{lx, ly, s.axis(A::RightX), s.axis(A::RightY)}, detail);
  }

  // A Switch Pro controller: SwitchProHost runs its handshake over the HID
  // interface (Output reports via Set_Report) and decodes its reports
  void open_switch_pro(const std::shared_ptr<espp::UsbHost::HidDevice> &device) {
    std::weak_ptr<espp::UsbHost::HidDevice> weak = device;
    auto pro = std::make_shared<espp::SwitchProHost>(espp::SwitchProHost::Config{
        .send_report =
            [this, weak](uint8_t report_id, std::span<const uint8_t> payload) {
              auto d = weak.lock();
              if (!d) return false;
              std::error_code ec;
              const bool ok = d->send_output_report(report_id, payload, ec);
              if (!ok) logger.warn("Switch Pro: output report {:#04x} failed: {}", report_id, ec.message());
              return ok;
            },
        .on_state = [this](const espp::GamepadState &state) { publish_pad(state); },
        .on_ready = [this] { logger.info("Switch Pro controller ready"); },
        .player = 1,
        .log_level = espp::Logger::Verbosity::INFO,
    });
    {
      std::lock_guard<std::mutex> lk(mutex);
      decoders[device.get()] = pro;
    }
    emu->usb_gamepads_++;
    auto *dev = device.get();
    device->set_input_callback([this, dev](std::span<const uint8_t> data) { on_input(dev, data); });
    logger.info("HID Switch Pro controller connected ('{}'): starting its handshake", device->info().product);
    pro->start();
    if (switch_pro_ticker && !switch_pro_ticker->is_running()) switch_pro_ticker->start();
  }

  // the ticker's callback: true (stop) once no controller is mid-handshake
  bool tick_switch_pros() {
    std::vector<std::shared_ptr<espp::SwitchProHost>> pros;
    {
      std::lock_guard<std::mutex> lk(mutex);
      for (auto &[dev, d] : decoders) {
        if (auto *p = std::get_if<std::shared_ptr<espp::SwitchProHost>>(&d)) pros.push_back(*p);
      }
    }
    bool handshaking = false;
    for (auto &p : pros) {
      p->update();
      handshaking |= !p->running();
    }
    return !handshaking;
  }

  void on_connected(const std::shared_ptr<espp::UsbHost::HidDevice> &device) {
    const auto &info = device->info();
    if (info.vid == espp::SwitchProHost::vid && info.pid == espp::SwitchProHost::pid) {
      open_switch_pro(device);
      return;
    }
    const auto &params = device->params();
    auto map = espp::hid_rp::ReportMap::parse(device->report_descriptor());
    if (!map) {
      logger.info("HID {:04x}:{:04x} iface {}: no usable report descriptor; ignored", info.vid, info.pid,
                  params.interface_number);
      std::error_code ec;
      device->stop(ec);
      return;
    }
    Decoder decoder;
    const char *kind = "device";
    if (espp::hid_rp::KeyboardDecoder::looks_like_keyboard(*map)) {
      for (const auto &f : map->fields()) { // before the move below
        logger.debug("  field: report {} bits {}+{} page {:#x} usage {:#x}..{:#x} logical {}..{} {}", f.report_id,
                     f.bit_offset, f.bit_size, f.usage_page, f.usage, f.usage_max, f.logical_min, f.logical_max,
                     f.array ? "array" : "variable");
      }
      decoder = espp::hid_rp::KeyboardDecoder(std::move(*map));
      kind = "keyboard";
      emu->usb_keyboards_++;
    } else if (espp::hid_rp::MouseDecoder::looks_like_mouse(*map)) {
      decoder = espp::hid_rp::MouseDecoder(std::move(*map));
      kind = "mouse";
      emu->usb_mice_++;
    } else if (espp::hid_rp::GamepadDecoder::looks_like_gamepad(*map)) {
      espp::hid_rp::GamepadDecoder pad(std::move(*map));
      pad.apply_quirks(info.vid, info.pid);
      PadInfo pad_info;
      pad_info.dpad_updown_swapped = pad.quirks().dpad_updown_swapped;
      size_t hats = 0;
      for (const auto &f : pad.map().fields()) {
        if (f.usage_page != espp::hid_rp::usage::PAGE_GENERIC_DESKTOP || f.array) continue;
        if (f.usage == espp::hid_rp::usage::GD_HAT) {
          pad_info.dpad_fields.push_back(f);
          hats++;
        } else if (f.usage >= espp::hid_rp::usage::GD_DPAD_UP && f.usage <= espp::hid_rp::usage::GD_DPAD_LEFT) {
          pad_info.dpad_fields.push_back(f);
        }
      }
      logger.info("HID gamepad d-pad: {} hat switch(es), {} d-pad usage field(s){}", hats,
                  pad_info.dpad_fields.size() - hats,
                  pad_info.dpad_fields.empty() ? " (only as the merged direction with the left stick)" : "");
      {
        std::lock_guard<std::mutex> lk(mutex);
        pad_infos[device.get()] = pad_info;
      }
      logger.info("HID gamepad {:04x}:{:04x} '{}': {} fields, report ids {}, {} layout", info.vid, info.pid,
                  info.product, pad.map().fields().size(), pad.map().uses_report_ids() ? "yes" : "no",
                  pad.quirks().layout == espp::hid_rp::GamepadDecoder::Layout::Xbox ? "xbox-style" : "directinput");
      decoder = std::move(pad);
      kind = "gamepad";
      emu->usb_gamepads_++;
    } else {
      logger.info("HID {:04x}:{:04x} iface {} is neither keyboard, mouse nor gamepad; ignored", info.vid, info.pid,
                  params.interface_number);
      std::error_code ec;
      device->stop(ec);
      return;
    }
    logger.info("HID {} connected ({:04x}:{:04x} '{}' addr {} iface {})", kind, info.vid, info.pid, info.product,
                params.address, params.interface_number);
    {
      std::lock_guard<std::mutex> lk(mutex);
      decoders[device.get()] = std::move(decoder);
    }
    auto *dev = device.get();
    device->set_input_callback([this, dev](std::span<const uint8_t> data) { on_input(dev, data); });
  }

  void on_disconnected(const std::shared_ptr<espp::UsbHost::HidDevice> &device) {
    Decoder decoder;
    {
      std::lock_guard<std::mutex> lk(mutex);
      auto it = decoders.find(device.get());
      if (it == decoders.end()) {
        return; // one we ignored
      }
      decoder = std::move(it->second);
      decoders.erase(it);
      pad_infos.erase(device.get());
    }
    const char *kind = "device";
    if (std::holds_alternative<espp::hid_rp::KeyboardDecoder>(decoder)) {
      kind = "keyboard";
      emu->usb_keyboards_--;
      std::lock_guard<std::mutex> lk(mutex);
      keyboard_states.erase(device.get());
      publish_keyboard();
    } else if (std::holds_alternative<espp::hid_rp::MouseDecoder>(decoder)) {
      kind = "mouse";
      emu->usb_mice_--;
    } else if (std::holds_alternative<espp::hid_rp::GamepadDecoder>(decoder)) {
      kind = "gamepad";
      emu->usb_gamepads_--;
    } else if (std::holds_alternative<std::shared_ptr<espp::SwitchProHost>>(decoder)) {
      kind = "Switch Pro controller";
      emu->usb_gamepads_--;
    }
    logger.info("HID {} disconnected", kind);
    clear_state_of(decoder);
  }

  void clear_state_of(const Decoder &decoder) {
    if (std::holds_alternative<espp::hid_rp::KeyboardDecoder>(decoder)) {
      // handled per device (keyboard_states) by the callers
    } else if (std::holds_alternative<espp::hid_rp::MouseDecoder>(decoder)) {
      std::lock_guard<std::mutex> lk(emu->hid_mutex_);
      emu->mouse_.buttons = 0;
    } else if (std::holds_alternative<espp::hid_rp::GamepadDecoder>(decoder) ||
               std::holds_alternative<std::shared_ptr<espp::SwitchProHost>>(decoder)) {
      emu->on_hid_gamepad_state(GamepadState{}, false, GamepadAxes{});
    }
  }

  // dispatch task: decode and hand the state to the HAL
  void on_input(const espp::UsbHost::HidDevice *dev, std::span<const uint8_t> data) {
    std::shared_ptr<espp::SwitchProHost> pro;
    {
      std::lock_guard<std::mutex> lk(mutex);
      auto it = decoders.find(dev);
      if (it != decoders.end()) {
        if (auto *p = std::get_if<std::shared_ptr<espp::SwitchProHost>>(&it->second)) pro = *p;
      }
    }
    if (pro) {
      pro->on_input_report(data); // its on_state -> publish_pad()
      return;
    }
    std::lock_guard<std::mutex> lk(mutex);
    auto it = decoders.find(dev);
    if (it == decoders.end()) {
      return;
    }
    auto &decoder = it->second;
    if (auto *kb = std::get_if<espp::hid_rp::KeyboardDecoder>(&decoder)) {
      {
        std::string hex;
        for (size_t i = 0; i < data.size() && i < 24; i++) hex += fmt::format("{:02x} ", data[i]);
        logger.debug("keyboard iface {} raw [{}]", dev->params().interface_number, hex);
      }
      espp::hid_rp::KeyboardReport report;
      if (kb->decode(data, report)) {
        keyboard_states[dev] = report;
        publish_keyboard();
      }
    } else if (auto *mouse = std::get_if<espp::hid_rp::MouseDecoder>(&decoder)) {
      espp::hid_rp::MouseReport report;
      if (mouse->decode(data, report)) {
        emu->on_hid_mouse(report);
      }
    } else if (auto *pad = std::get_if<espp::hid_rp::GamepadDecoder>(&decoder)) {
      espp::hid_rp::GamepadReport report;
      if (pad->decode(data, report)) {
        // mapping diagnostics: the raw buttons / consumer controls on change
        if (report.buttons != last_gamepad.buttons ||
            memcmp(report.consumer, last_gamepad.consumer, sizeof(report.consumer)) != 0 ||
            report.hat != last_gamepad.hat) {
          std::string btns, cons;
          for (int n = 1; n < 64; n++) {
            if (report.buttons & (uint64_t{1} << n)) btns += fmt::format("{} ", n);
          }
          for (auto u : report.consumer) {
            if (u) cons += fmt::format("{:#x} ", u);
          }
          logger.debug("gamepad: buttons [{}] hat {} consumer [{}] sticks {} {} {} {}", btns, report.hat, cons,
                       report.lx, report.ly, report.rx, report.ry);
        }
        last_gamepad = report;
        // Nintendo-style positions for the emulators: A = east, B = south, X =
        // north, Y = west; shoulders and triggers both count as L / R
        GamepadState state{};
        state.a = report.east;
        state.b = report.south;
        state.x = report.north;
        state.y = report.west;
        state.l = report.l1 || report.l2;
        state.r = report.r1 || report.r2;
        state.l2 = report.l2; // the triggers on their own, for carts that tell them apart
        state.r2 = report.r2;
        state.select = report.select;
        state.start = report.start;
        state.up = report.up;
        state.down = report.down;
        state.left = report.left;
        state.right = report.right;
        const bool menu = report.home || (report.select && report.start);
        GamepadDetail detail{};
        detail.l1 = report.l1;
        detail.r1 = report.r1;
        auto &pad_info = pad_infos[dev];
        pad_info.triggers_seen |= report.l2 || report.r2;
        detail.has_triggers = pad_info.triggers_seen;
        if (!pad_info.dpad_fields.empty()) {
          // the d-pad alone, read from its own fields as the decoder reads them
          detail.dpad_known = true;
          const auto split = pad->map().split(data);
          for (const auto &f : pad_info.dpad_fields) {
            const auto v = espp::hid_rp::ReportMap::extract(f, split.report_id, split.payload);
            if (!v) continue;
            if (f.usage == espp::hid_rp::usage::GD_HAT) {
              const int32_t dir = *v - f.logical_min; // 0 = up, clockwise; out of range = centered
              if (*v >= f.logical_min && *v <= f.logical_max && dir >= 0 && dir < 8) {
                detail.dpad_up |= dir == 7 || dir == 0 || dir == 1;
                detail.dpad_right |= dir >= 1 && dir <= 3;
                detail.dpad_down |= dir >= 3 && dir <= 5;
                detail.dpad_left |= dir >= 5;
              }
            } else {
              const bool pressed = *v != 0;
              const bool swapped = pad_info.dpad_updown_swapped;
              if (f.usage == espp::hid_rp::usage::GD_DPAD_UP) (swapped ? detail.dpad_down : detail.dpad_up) |= pressed;
              if (f.usage == espp::hid_rp::usage::GD_DPAD_DOWN) (swapped ? detail.dpad_up : detail.dpad_down) |= pressed;
              if (f.usage == espp::hid_rp::usage::GD_DPAD_RIGHT) detail.dpad_right |= pressed;
              if (f.usage == espp::hid_rp::usage::GD_DPAD_LEFT) detail.dpad_left |= pressed;
            }
          }
        }
        emu->on_hid_gamepad_state(state, menu, GamepadAxes{report.lx, report.ly, report.rx, report.ry}, detail);
      }
    }
  }
};

bool Tab5Emu::initialize_usb_host() {
  if (usb_hid_) {
    return true;
  }
  auto *hid = new UsbHid();
  hid->emu = this;
  hid->host = std::make_unique<espp::UsbHost>(espp::UsbHost::Config{
      .on_device_connected = [hid](const auto &device) { hid->on_connected(device); },
      .on_device_disconnected = [hid](const auto &device) { hid->on_disconnected(device); },
      .auto_start = true,
      // controller 0: the high-speed OTG 2.0, wired to the USB-A jack (the
      // full-speed one is the composite device on the USB-C port)
      .port = 0,
      // above the games' main and video tasks (20), like the BSP's touch task
      // (CONFIG_M5STACK_TAB5_INTERRUPT_PRIORITY=21): at 5 a busy core (Jedi
      // Knight) starved the dispatch task, so a controller that reports at a
      // fixed rate (a Switch Pro) overflowed its queue and its input stopped.
      // The tasks only wake for USB events and each one takes microseconds.
      .task_priority = 21,
      // on core 1: the games' main threads are on core 0 (TPM, MGS), and core
      // 1's work (rasterizers, mixers) gives way to them more gracefully
      .task_core_id = 1,
      .dispatch_task_stack_size = 8 * 1024,
      .full_speed_only = true, // devices behind a hub: IDF has no transaction translator
      .task_stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
      .log_level = espp::Logger::Verbosity::WARN,
  });
  std::error_code ec;
  if (!hid->host->initialize(ec)) {
    logger_.error("USB host: {}", ec.message());
    delete hid;
    return false;
  }
  // Xbox controllers: a second USB Host Library client beside the HID driver
  hid->xbox = std::make_unique<espp::XboxHost>(espp::XboxHost::Config{
      .on_connected =
          [hid](const std::shared_ptr<espp::XboxHost::Controller> &c) {
            hid->emu->usb_gamepads_++;
            hid->logger.info("{} controller connected ({:04x}:{:04x} '{}')", espp::XboxHost::name(c->info().protocol),
                             c->info().vid, c->info().pid, c->info().product);
          },
      .on_disconnected =
          [hid](const std::shared_ptr<espp::XboxHost::Controller> &c) {
            hid->emu->usb_gamepads_--;
            hid->emu->on_hid_gamepad_state(GamepadState{}, false, GamepadAxes{});
            hid->logger.info("{} controller disconnected", espp::XboxHost::name(c->info().protocol));
          },
      .on_state = [hid](const std::shared_ptr<espp::XboxHost::Controller> &,
                        const espp::GamepadState &state) { hid->publish_pad(state); },
      .task_priority = 21, // (as the USB host's tasks above)
      .task_core_id = 1,
      .task_stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
      .log_level = espp::Logger::Verbosity::INFO,
  });
  if (!hid->xbox->initialize(ec)) {
    logger_.warn("Xbox controllers unavailable: {}", ec.message());
    hid->xbox.reset();
  }
  // runs only while a Switch Pro controller is mid-handshake (started when one
  // connects, stops itself once every one is running)
  hid->switch_pro_ticker = std::make_unique<espp::Timer>(espp::Timer::AdvancedConfig{
      .period = std::chrono::milliseconds(20),
      .callback = [hid]() { return hid->tick_switch_pros(); },
      .auto_start = false,
      .task_config = {.name = "switch_pro",
                      .stack_size_bytes = 4096,
                      .priority = 21,
                      .stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT},
      .log_level = espp::Logger::Verbosity::ERROR,
  });
  usb_hid_ = hid;
  logger_.info("USB host ready (HID keyboard / mouse / gamepad, Switch Pro and Xbox controllers, hubs at full speed)");
  return true;
}

void Tab5Emu::deinitialize_usb_host() {
  auto *hid = usb_hid_;
  if (!hid) {
    return;
  }
  logger_.info("stopping the USB host");
  std::error_code ec;
  hid->switch_pro_ticker.reset();
  if (hid->xbox && !hid->xbox->deinitialize(ec)) {
    logger_.error("Xbox host teardown failed: {}", ec.message());
  }
  hid->xbox.reset();
  if (!hid->host->deinitialize(ec)) {
    logger_.error("USB host teardown failed: {}; keeping it", ec.message());
    return;
  }
  delete hid;
  usb_hid_ = nullptr;
  usb_keyboards_ = 0;
  usb_mice_ = 0;
  usb_gamepads_ = 0;
  {
    std::lock_guard<std::mutex> lk(hid_mutex_);
    memset(keyboard_.keys, 0, sizeof(keyboard_.keys));
    mouse_.buttons = 0;
    usb_gamepad_ = GamepadState{};
    usb_gamepad_axes_ = GamepadAxes{};
    usb_gamepad_detail_ = GamepadDetail{};
  }
  logger_.info("USB host stopped");
}

void Tab5Emu::on_hid_keyboard(const espp::hid_rp::KeyboardReport &report) {
  static_assert(sizeof(report.keys) == sizeof(KeyboardState::keys));
  std::lock_guard<std::mutex> lk(hid_mutex_);
  memcpy(keyboard_.keys, report.keys, sizeof(keyboard_.keys));
}

void Tab5Emu::on_hid_mouse(const espp::hid_rp::MouseReport &report) {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  mouse_.buttons = static_cast<uint8_t>(report.buttons & 0x07);
  mouse_.dx += report.dx;
  mouse_.dy += report.dy;
  mouse_.wheel += report.wheel;
}

Tab5Emu::KeyboardState Tab5Emu::keyboard_state() const {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  return keyboard_;
}

Tab5Emu::MouseState Tab5Emu::mouse_state() const {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  return mouse_;
}

Tab5Emu::MouseState Tab5Emu::take_mouse_motion() {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  auto st = mouse_;
  mouse_.dx = mouse_.dy = mouse_.wheel = 0;
  return st;
}
