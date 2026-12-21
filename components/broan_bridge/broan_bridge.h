#pragma once

// Broan / VanEE / Venmar ERV RS485 man-in-the-middle bridge.
//
//   ERV (0x10) <==RS485 A==> [ bridge ] <==RS485 B==> wall panel (e.g. 0x11)
//                                |
//                         virtual UART  <==> nspitko "broan" component (0x12)
//
// The ERV only ever talks to one client, so the bridge makes the panel and the
// ESPHome controller share that one client address. Frames are forwarded whole,
// the panel keeps working as before, and when the ERV hands the client the bus
// token (0x04) the bridge sometimes keeps it for the controller first, then
// hands the panel a synthesized grant.

#include <deque>
#include <vector>

#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/uart/uart_component.h"

#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif

namespace esphome {
namespace broan_bridge {

static const uint8_t FRAME_START = 0x01;
static const uint8_t FRAME_ALIGN = 0x01;
static const uint8_t FRAME_END = 0x04;
static const size_t FRAME_MAX_PAYLOAD = 255;  // one length byte; panel reads get ~110-byte replies

static const uint8_t PING_ADDRESS = 0x01;  // ERV discovery pings are addressed here
static const uint8_t MSG_PING = 0x02;
static const uint8_t MSG_PONG = 0x03;
static const uint8_t MSG_TOKEN = 0x04;
static const uint8_t MSG_TOKEN_ACK = 0x05;
static const uint8_t MSG_WRITE = 0x40;
// A panel that does not answer a grant this fast missed it; this many misses in a row = gone.
// The VTTOUCHW touchscreen is slow to answer while it redraws; talking over its late ack garbles both.
static const uint32_t PANEL_GRANT_ACK_MS = 250;
static const uint8_t PANEL_MAX_MISSED_GRANTS = 10;
// How often a panel that is considered gone is offered the token.
static const uint32_t PANEL_PROBE_INTERVAL_MS = 2000;

struct Frame {
  uint8_t target{0};
  uint8_t sender{0};
  std::vector<uint8_t> payload;

  uint8_t type() const { return payload.empty() ? 0 : payload[0]; }
  std::vector<uint8_t> encode() const;
  static uint8_t checksum(uint8_t target, uint8_t sender, const std::vector<uint8_t> &payload);
};

// Incremental parser for 01 TT SS 01 LL <payload> CK 04 frames.
class FrameParser {
 public:
  // Returns true when a complete, valid frame is in out.
  bool feed(uint8_t byte, uint32_t now, Frame &out);
  uint32_t errors() const { return this->errors_; }

 protected:
  bool try_parse_(Frame &out);
  void resync_();

  std::vector<uint8_t> buf_;
  uint32_t last_byte_ms_{0};
  uint32_t errors_{0};
};

class BroanBridge;

// UART the broan component talks to. Bytes it writes go to the bridge; the
// bridge pushes bytes the ERV sends to the controller into its RX buffer.
class VirtualUART : public uart::UARTComponent {
 public:
  void set_bridge(BroanBridge *bridge) { this->bridge_ = bridge; }
  void push_rx(const std::vector<uint8_t> &data) { this->rx_.insert(this->rx_.end(), data.begin(), data.end()); }

  void write_array(const uint8_t *data, size_t len) override;
  bool peek_byte(uint8_t *data) override;
  bool read_array(uint8_t *data, size_t len) override;
  size_t available() override { return this->rx_.size(); }
  uart::UARTFlushResult flush() override { return uart::UARTFlushResult::UART_FLUSH_RESULT_SUCCESS; }
#ifdef USE_UART_LOAD_SETTINGS
  void load_settings(bool dump_config) override {}
#endif

 protected:
  void check_logger_conflict() override {}

  BroanBridge *bridge_{nullptr};
  std::deque<uint8_t> rx_;
};

class BroanBridge : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  // Before the broan component (BUS - 1) so it sees the ERV's frames in the same loop.
  float get_setup_priority() const override { return setup_priority::BUS; }

  void set_erv_uart(uart::UARTComponent *u) { this->erv_uart_ = u; }
  void set_panel_uart(uart::UARTComponent *u) { this->panel_uart_ = u; }
  void set_controller_uart(VirtualUART *u) {
    this->controller_uart_ = u;
    u->set_bridge(this);
  }
  void set_erv_address(uint8_t a) { this->erv_address_ = a; }
  void set_panel_address(uint8_t a) { this->panel_address_ = a; }
  void set_controller_address(uint8_t a) { this->controller_address_ = a; }
  void set_controller_every(uint32_t n) { this->controller_every_ = n; }
  void set_panel_timeout(uint32_t ms) { this->panel_timeout_ms_ = ms; }
  void set_controller_hold_timeout(uint32_t ms) { this->controller_hold_timeout_ms_ = ms; }
  void set_log_frames(bool v) { this->log_frames_ = v; }

#ifdef USE_SENSOR
  void set_erv_frames_sensor(sensor::Sensor *s) { this->erv_frames_sensor_ = s; }
  void set_panel_frames_sensor(sensor::Sensor *s) { this->panel_frames_sensor_ = s; }
  void set_controller_frames_sensor(sensor::Sensor *s) { this->controller_frames_sensor_ = s; }
  void set_errors_sensor(sensor::Sensor *s) { this->errors_sensor_ = s; }
  void set_erv_errors_sensor(sensor::Sensor *s) { this->erv_errors_sensor_ = s; }
  void set_panel_errors_sensor(sensor::Sensor *s) { this->panel_errors_sensor_ = s; }
#endif
#ifdef USE_BINARY_SENSOR
  void set_panel_connected_binary_sensor(binary_sensor::BinarySensor *s) { this->panel_connected_sensor_ = s; }
#endif

  uint32_t erv_errors() const { return this->erv_parser_.errors(); }
  uint32_t panel_errors() const { return this->panel_parser_.errors(); }

  // Called by VirtualUART when the broan component transmits.
  void on_controller_bytes(const uint8_t *data, size_t len);

 protected:
  enum class Owner : uint8_t { NONE, PANEL, CONTROLLER };

  void pump_(uart::UARTComponent *u, FrameParser &parser, void (BroanBridge::*handler)(const Frame &));
  void handle_erv_frame_(const Frame &f);
  void handle_panel_frame_(const Frame &f);
  void handle_controller_frame_(const Frame &f);

  void send_(uart::UARTComponent *u, const Frame &f, const char *dir);
  void to_controller_(Frame f);
  void hand_token_to_panel_();
  void release_token_();
  void panel_missed_grant_(uint32_t now);
  bool panel_online_(uint32_t now) const;
  // No panel for panel_timeout since boot (or since it went quiet): the controller is the ERV's only client.
  bool standalone_(uint32_t now) const;
  uint8_t client_address_() const;
  const char *owner_str_() const;
  void publish_stats_();

  uart::UARTComponent *erv_uart_{nullptr};
  uart::UARTComponent *panel_uart_{nullptr};
  VirtualUART *controller_uart_{nullptr};

  uint8_t erv_address_{0x10};
  uint8_t panel_address_{0x00};  // 0 = learn from the panel's first frame
  uint8_t controller_address_{0x12};
  uint32_t controller_every_{2};
  uint32_t panel_timeout_ms_{15000};
  uint32_t controller_hold_timeout_ms_{1500};
  bool log_frames_{false};

  FrameParser erv_parser_;
  FrameParser panel_parser_;
  FrameParser controller_parser_;

  Owner owner_{Owner::NONE};
  uint32_t owner_since_ms_{0};
  uint32_t boot_ms_{0};
  uint32_t grant_count_{0};
  uint32_t panel_last_seen_ms_{0};
  bool panel_ever_seen_{false};
  bool drop_next_panel_ack_{false};
  bool drop_next_erv_ack_{false};
  bool ping_to_controller_{false};
  bool panel_answered_grant_{true};
  uint8_t panel_missed_grants_{0};
  uint32_t last_panel_probe_ms_{0};
  std::vector<Frame> panel_backlog_;

  uint32_t erv_frames_{0};
  uint32_t panel_frames_{0};
  uint32_t controller_frames_{0};
  uint32_t last_stats_ms_{0};
  bool last_panel_online_{false};

  HighFrequencyLoopRequester high_freq_;

#ifdef USE_SENSOR
  sensor::Sensor *erv_frames_sensor_{nullptr};
  sensor::Sensor *panel_frames_sensor_{nullptr};
  sensor::Sensor *controller_frames_sensor_{nullptr};
  sensor::Sensor *errors_sensor_{nullptr};
  sensor::Sensor *erv_errors_sensor_{nullptr};
  sensor::Sensor *panel_errors_sensor_{nullptr};
#endif
#ifdef USE_BINARY_SENSOR
  binary_sensor::BinarySensor *panel_connected_sensor_{nullptr};
#endif
};

}  // namespace broan_bridge
}  // namespace esphome
