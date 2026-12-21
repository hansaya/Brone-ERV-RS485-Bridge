#include "broan_bridge.h"

#include <cinttypes>

#include "esphome/core/log.h"
#include "esphome/core/hal.h"

namespace esphome {
namespace broan_bridge {

static const char *const TAG = "broan_bridge";

// Bytes are timestamped when the loop reads them, not when they arrived, so a stalled
// loop (WiFi, API) looks like a gap. Only a partial frame this stale is dropped; the
// start/align/checksum/end checks catch real garbage.
static const uint32_t STALE_PARTIAL_FRAME_MS = 1000;
static const uint32_t STATS_INTERVAL_MS = 10000;

static std::string hex_(const std::vector<uint8_t> &data) {
  char buf[format_hex_pretty_size(FRAME_MAX_PAYLOAD + 7) + 1];
  return format_hex_pretty_to(buf, data, ' ');
}

// ---------------------------------------------------------------- Frame

uint8_t Frame::checksum(uint8_t target, uint8_t sender, const std::vector<uint8_t> &payload) {
  // Same sum as the broan component: two's complement of (sum of header + payload - 1).
  uint8_t total = FRAME_START + sender + target + FRAME_ALIGN + static_cast<uint8_t>(payload.size());
  for (uint8_t b : payload)
    total += b;
  return static_cast<uint8_t>(0 - (total - 1));
}

std::vector<uint8_t> Frame::encode() const {
  std::vector<uint8_t> out;
  out.reserve(this->payload.size() + 7);
  out.push_back(FRAME_START);
  out.push_back(this->target);
  out.push_back(this->sender);
  out.push_back(FRAME_ALIGN);
  out.push_back(static_cast<uint8_t>(this->payload.size()));
  out.insert(out.end(), this->payload.begin(), this->payload.end());
  out.push_back(checksum(this->target, this->sender, this->payload));
  out.push_back(FRAME_END);
  return out;
}

// ---------------------------------------------------------------- FrameParser

bool FrameParser::feed(uint8_t byte, uint32_t now, Frame &out) {
  if (!this->buf_.empty() && now - this->last_byte_ms_ > STALE_PARTIAL_FRAME_MS) {
    this->errors_++;
    this->buf_.clear();
  }
  this->last_byte_ms_ = now;
  this->buf_.push_back(byte);
  return this->try_parse_(out);
}

void FrameParser::resync_() {
  // Drop the first byte and everything up to the next possible start byte.
  size_t i = 1;
  while (i < this->buf_.size() && this->buf_[i] != FRAME_START)
    i++;
  this->buf_.erase(this->buf_.begin(), this->buf_.begin() + i);
}

bool FrameParser::try_parse_(Frame &out) {
  while (!this->buf_.empty()) {
    if (this->buf_[0] != FRAME_START) {
      this->errors_++;
      this->resync_();
      continue;
    }
    if (this->buf_.size() < 5)
      return false;
    if (this->buf_[3] != FRAME_ALIGN || this->buf_[4] > FRAME_MAX_PAYLOAD) {
      this->errors_++;
      this->resync_();
      continue;
    }
    size_t len = this->buf_[4];
    size_t need = 5 + len + 2;
    if (this->buf_.size() < need)
      return false;

    std::vector<uint8_t> payload(this->buf_.begin() + 5, this->buf_.begin() + 5 + len);
    uint8_t ck = this->buf_[5 + len];
    uint8_t end = this->buf_[6 + len];
    if (end != FRAME_END || ck != Frame::checksum(this->buf_[1], this->buf_[2], payload)) {
      this->errors_++;
      this->resync_();
      continue;
    }

    out.target = this->buf_[1];
    out.sender = this->buf_[2];
    out.payload = std::move(payload);
    this->buf_.erase(this->buf_.begin(), this->buf_.begin() + need);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- VirtualUART

void VirtualUART::write_array(const uint8_t *data, size_t len) {
  if (this->bridge_ != nullptr)
    this->bridge_->on_controller_bytes(data, len);
}

bool VirtualUART::peek_byte(uint8_t *data) {
  if (this->rx_.empty())
    return false;
  *data = this->rx_.front();
  return true;
}

bool VirtualUART::read_array(uint8_t *data, size_t len) {
  if (this->rx_.size() < len)
    return false;
  for (size_t i = 0; i < len; i++) {
    data[i] = this->rx_.front();
    this->rx_.pop_front();
  }
  return true;
}

// ---------------------------------------------------------------- BroanBridge

void BroanBridge::setup() {
  // Store-and-forward adds a loop iteration of latency per frame; keep it short.
  this->high_freq_.start();
  this->last_stats_ms_ = millis();
  this->boot_ms_ = this->last_stats_ms_;
}

void BroanBridge::dump_config() {
  ESP_LOGCONFIG(TAG, "Broan ERV bridge:");
  ESP_LOGCONFIG(TAG, "  ERV address: 0x%02X", this->erv_address_);
  if (this->panel_address_ == 0) {
    ESP_LOGCONFIG(TAG, "  Panel address: learn from bus");
  } else {
    ESP_LOGCONFIG(TAG, "  Panel address: 0x%02X", this->panel_address_);
  }
  ESP_LOGCONFIG(TAG, "  Controller address (virtual): 0x%02X", this->controller_address_);
  ESP_LOGCONFIG(TAG, "  Controller gets every %" PRIu32 " token grant(s)", this->controller_every_);
  ESP_LOGCONFIG(TAG, "  Panel timeout: %" PRIu32 " ms", this->panel_timeout_ms_);
  ESP_LOGCONFIG(TAG, "  Controller hold timeout: %" PRIu32 " ms", this->controller_hold_timeout_ms_);
}

bool BroanBridge::panel_online_(uint32_t now) const {
  return this->panel_ever_seen_ && this->panel_address_ != 0 &&
         now - this->panel_last_seen_ms_ < this->panel_timeout_ms_;
}

bool BroanBridge::standalone_(uint32_t now) const {
  // During the first panel_timeout after boot the panel gets the chance to (re)claim the ERV;
  // the controller stays quiet so it cannot win the ERV's handshake first.
  return !this->panel_online_(now) && now - this->boot_ms_ > this->panel_timeout_ms_;
}

uint8_t BroanBridge::client_address_() const {
  // The controller speaks as the panel once its address is known, else under its own address.
  return this->panel_address_ != 0 ? this->panel_address_ : this->controller_address_;
}

const char *BroanBridge::owner_str_() const {
  switch (this->owner_) {
    case Owner::PANEL:
      return "panel";
    case Owner::CONTROLLER:
      return "controller";
    default:
      return "none";
  }
}

void BroanBridge::loop() {
  this->pump_(this->erv_uart_, this->erv_parser_, &BroanBridge::handle_erv_frame_);
  this->pump_(this->panel_uart_, this->panel_parser_, &BroanBridge::handle_panel_frame_);

  uint32_t now = millis();

  // The controller must give the token back; if it does not, take it back for it.
  if (this->owner_ == Owner::CONTROLLER && now - this->owner_since_ms_ > this->controller_hold_timeout_ms_) {
    ESP_LOGW(TAG, "Controller held the bus token for over %" PRIu32 " ms, taking it back", this->controller_hold_timeout_ms_);
    if (this->panel_online_(now)) {
      this->hand_token_to_panel_();
    } else {
      this->owner_ = Owner::NONE;
      this->release_token_();
    }
  }

  if (this->owner_ == Owner::PANEL && !this->panel_answered_grant_ && now - this->owner_since_ms_ > PANEL_GRANT_ACK_MS)
    this->panel_missed_grant_(now);

  bool online = this->panel_online_(now);
  if (online != this->last_panel_online_) {
    this->last_panel_online_ = online;
    if (online) {
      ESP_LOGI(TAG, "Panel 0x%02X is on the bus; sharing the ERV with it", this->panel_address_);
    } else {
      ESP_LOGW(TAG, "Panel is not answering; controller now answers the ERV alone and keeps offering the panel a turn");
    }
#ifdef USE_BINARY_SENSOR
    if (this->panel_connected_sensor_ != nullptr)
      this->panel_connected_sensor_->publish_state(online);
#endif
  }

  if (now - this->last_stats_ms_ > STATS_INTERVAL_MS) {
    this->last_stats_ms_ = now;
    this->publish_stats_();
  }
}

void BroanBridge::publish_stats_() {
#ifdef USE_SENSOR
  if (this->erv_frames_sensor_ != nullptr)
    this->erv_frames_sensor_->publish_state(this->erv_frames_);
  if (this->panel_frames_sensor_ != nullptr)
    this->panel_frames_sensor_->publish_state(this->panel_frames_);
  if (this->controller_frames_sensor_ != nullptr)
    this->controller_frames_sensor_->publish_state(this->controller_frames_);
  if (this->errors_sensor_ != nullptr)
    this->errors_sensor_->publish_state(this->erv_parser_.errors() + this->panel_parser_.errors() +
                                        this->controller_parser_.errors());
  if (this->erv_errors_sensor_ != nullptr)
    this->erv_errors_sensor_->publish_state(this->erv_parser_.errors());
  if (this->panel_errors_sensor_ != nullptr)
    this->panel_errors_sensor_->publish_state(this->panel_parser_.errors());
#endif
#ifdef USE_BINARY_SENSOR
  if (this->panel_connected_sensor_ != nullptr)
    this->panel_connected_sensor_->publish_state(this->last_panel_online_);
#endif
}

void BroanBridge::pump_(uart::UARTComponent *u, FrameParser &parser, void (BroanBridge::*handler)(const Frame &)) {
  if (u == nullptr)
    return;
  uint8_t chunk[64];
  Frame frame;
  size_t avail;
  while ((avail = u->available()) > 0) {
    size_t n = std::min(avail, sizeof(chunk));
    if (!u->read_array(chunk, n))
      break;
    uint32_t now = millis();
    for (size_t i = 0; i < n; i++) {
      if (parser.feed(chunk[i], now, frame))
        (this->*handler)(frame);
    }
  }
}

void BroanBridge::send_(uart::UARTComponent *u, const Frame &f, const char *dir) {
  if (u == nullptr)
    return;
  std::vector<uint8_t> bytes = f.encode();
  if (this->log_frames_)
    ESP_LOGD(TAG, "%-16s [%s] %s", dir, this->owner_str_(), hex_(bytes).c_str());
  u->write_array(bytes.data(), bytes.size());
}

void BroanBridge::to_controller_(Frame f) {
  // The broan component only accepts frames addressed to its own address.
  f.target = this->controller_address_;
  std::vector<uint8_t> bytes = f.encode();
  if (this->log_frames_)
    ESP_LOGD(TAG, "%-16s [%s] %s", "erv->controller", this->owner_str_(), hex_(bytes).c_str());
  this->controller_uart_->push_rx(bytes);
}

void BroanBridge::panel_missed_grant_(uint32_t now) {
  this->panel_answered_grant_ = true;
  this->owner_ = Owner::NONE;
  if (this->drop_next_panel_ack_) {
    // This grant came from the bridge: the ERV still thinks its client has the token, so give it back.
    this->drop_next_panel_ack_ = false;
    this->release_token_();
  }
  if (this->panel_online_(now) && ++this->panel_missed_grants_ >= PANEL_MAX_MISSED_GRANTS) {
    ESP_LOGW(TAG, "Panel missed %u bus token grants in a row; treating it as disconnected", this->panel_missed_grants_);
    this->panel_missed_grants_ = 0;
    this->panel_last_seen_ms_ = now - this->panel_timeout_ms_ - 1;
  }
}

void BroanBridge::release_token_() {
  this->drop_next_erv_ack_ = true;  // the panel did not send this release, so the ERV's ack is not for it
  Frame release;
  release.target = this->erv_address_;
  release.sender = this->client_address_();
  release.payload = {MSG_TOKEN};
  this->send_(this->erv_uart_, release, "bridge->erv");
}

void BroanBridge::hand_token_to_panel_() {
  this->owner_ = Owner::PANEL;
  this->owner_since_ms_ = millis();
  // The ERV already got a token ack from the controller or the bridge; the panel's would be a second one.
  this->drop_next_panel_ack_ = true;
  this->panel_answered_grant_ = false;

  Frame grant;
  grant.target = this->panel_address_;
  grant.sender = this->erv_address_;
  grant.payload = {MSG_TOKEN};
  this->send_(this->panel_uart_, grant, "bridge->panel");

  for (const Frame &f : this->panel_backlog_)
    this->send_(this->erv_uart_, f, "panel->erv (q)");
  this->panel_backlog_.clear();
}

void BroanBridge::handle_erv_frame_(const Frame &f) {
  this->erv_frames_++;
  uint32_t now = millis();
  bool online = this->panel_online_(now);
  bool alone = this->standalone_(now);
  uint8_t client = this->client_address_();

  // The ERV's discovery ping (02 'PING') goes to 0x01 at power-up until a controller answers 03 'PING'.
  bool ping = f.type() == MSG_PING && (f.target == PING_ADDRESS || f.target == client);
  // Not for the shared client, or no controller yet (startup grace): pass through untouched.
  if ((f.target != client && !ping) || f.sender != this->erv_address_ || (!online && !alone)) {
    if (f.target == client && f.sender == this->erv_address_ && f.type() == MSG_TOKEN)
      this->owner_ = Owner::PANEL;
    this->send_(this->panel_uart_, f, "erv->panel");
    return;
  }

  switch (f.type()) {
    case MSG_TOKEN: {
      this->grant_count_++;
      bool controller_turn = this->controller_every_ != 0 && this->grant_count_ % this->controller_every_ == 0;
      this->drop_next_erv_ack_ = false;
      if (this->owner_ == Owner::PANEL && !this->panel_answered_grant_) {
        // The ERV gave up on the panel first. Its late answer may be on the wire: do not talk over it.
        this->drop_next_panel_ack_ = false;
        this->panel_missed_grant_(now);
        controller_turn = true;
      }
      this->owner_since_ms_ = now;
      if (alone || controller_turn) {
        this->owner_ = Owner::CONTROLLER;
        this->to_controller_(f);
      } else {
        // Ack for the panel, which may be slow to, so the ERV does not give up and grant again meanwhile.
        Frame ack;
        ack.target = this->erv_address_;
        ack.sender = client;
        ack.payload = {MSG_TOKEN_ACK};
        this->send_(this->erv_uart_, ack, "bridge->erv");
        this->hand_token_to_panel_();
      }
      return;
    }
    case MSG_PING:
      // Only one device may answer a ping; the panel if it is there.
      this->ping_to_controller_ = alone;
      if (alone) {
        this->to_controller_(f);
      } else {
        this->send_(this->panel_uart_, f, "erv->panel");
      }
      return;
    default:
      if (f.type() == MSG_TOKEN_ACK && this->drop_next_erv_ack_) {
        this->drop_next_erv_ack_ = false;
        return;
      }
      // Replies (0x21 read, 0x41 write, 0x05 token ack) go to whoever holds the token.
      if (this->owner_ == Owner::CONTROLLER || alone) {
        this->to_controller_(f);
      } else {
        this->send_(this->panel_uart_, f, "erv->panel");
      }
      return;
  }
}

void BroanBridge::handle_panel_frame_(const Frame &f) {
  this->panel_frames_++;
  uint32_t now = millis();

  // The controller's address only exists on the virtual link, so the panel may use the same one (VTSPEEDW: 0x12).
  if (this->panel_address_ == 0 && f.sender != this->erv_address_ && f.sender != PING_ADDRESS && f.sender != 0) {
    this->panel_address_ = f.sender;
    ESP_LOGI(TAG, "Learned panel address 0x%02X", this->panel_address_);
  }
  if (f.sender != this->panel_address_ || f.target != this->erv_address_) {
    this->send_(this->erv_uart_, f, "panel->erv");
    return;
  }

  this->panel_last_seen_ms_ = now;
  this->panel_ever_seen_ = true;
  this->panel_answered_grant_ = true;
  this->panel_missed_grants_ = 0;

  uint8_t type = f.type();
  // Button presses and settings; the 4-byte one is the 10 s heartbeat.
  if (type == MSG_WRITE && f.payload.size() > 4)
    ESP_LOGD(TAG, "Panel writes %s", hex_(f.payload).c_str());
  if (this->drop_next_panel_ack_) {
    this->drop_next_panel_ack_ = false;
    if (type == MSG_TOKEN_ACK) {
      if (this->log_frames_)
        ESP_LOGD(TAG, "panel token ack dropped (already acked)");
      return;
    }
  }

  if (this->owner_ != Owner::PANEL && type != MSG_PONG) {
    // Out of turn, e.g. a late answer to a grant the bridge gave up on. Hold requests (a button press is
    // one) until the panel's turn; a stale ack or release would only confuse the ERV.
    if (type != MSG_TOKEN && type != MSG_TOKEN_ACK && this->panel_backlog_.size() < 8)
      this->panel_backlog_.push_back(f);
    return;
  }

  if (type == MSG_TOKEN)
    this->owner_ = Owner::NONE;  // panel releases the token to the ERV
  this->send_(this->erv_uart_, f, "panel->erv");
}

void BroanBridge::on_controller_bytes(const uint8_t *data, size_t len) {
  uint32_t now = millis();
  Frame frame;
  for (size_t i = 0; i < len; i++) {
    if (this->controller_parser_.feed(data[i], now, frame))
      this->handle_controller_frame_(frame);
  }
}

void BroanBridge::handle_controller_frame_(const Frame &in) {
  this->controller_frames_++;
  uint32_t now = millis();
  bool online = this->panel_online_(now);
  bool alone = this->standalone_(now);

  Frame f = in;
  f.sender = this->client_address_();
  f.target = this->erv_address_;

  switch (f.type()) {
    case MSG_PONG:
      if (this->ping_to_controller_) {
        this->ping_to_controller_ = false;
        this->send_(this->erv_uart_, f, "controller->erv");
      }
      return;
    case MSG_TOKEN:
      // Controller is done. The panel gets its turn on the same grant; the ERV never sees the switch.
      // A silent panel is offered a turn now and then: it only talks when granted, so it could never come back.
      if (this->owner_ == Owner::CONTROLLER && this->panel_address_ != 0 &&
          (online || now - this->last_panel_probe_ms_ > PANEL_PROBE_INTERVAL_MS)) {
        this->last_panel_probe_ms_ = now;
        this->hand_token_to_panel_();
        return;
      }
      if (this->owner_ == Owner::CONTROLLER || alone) {
        this->owner_ = Owner::NONE;
        this->send_(this->erv_uart_, f, "controller->erv");
      }
      return;
    default:
      if (this->owner_ == Owner::CONTROLLER || alone) {
        this->send_(this->erv_uart_, f, "controller->erv");
      } else if (this->log_frames_) {
        ESP_LOGD(TAG, "controller frame dropped, it does not hold the token: %s", hex_(f.encode()).c_str());
      }
      return;
  }
}

}  // namespace broan_bridge
}  // namespace esphome
