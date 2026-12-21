// Host simulation: fake ERV + fake wall panel + fake broan controller around the real bridge.
#include <deque>
#include <cstring>
#include <cassert>
#include "broan_bridge.h"

bool g_verbose = false;
int g_warnings = 0;
static uint32_t g_now = 0;
namespace esphome { uint32_t millis() { return g_now; } }

using namespace esphome;
using namespace esphome::broan_bridge;

// One RS485 segment end as seen by the bridge: rx = bytes from the far device, tx -> far device.
struct Wire : uart::UARTComponent {
  std::deque<uint8_t> rx, tx, line;  // line: bytes still on the wire towards the bridge
  void tick() { for (int i = 0; i < 4 && !line.empty(); i++) { rx.push_back(line.front()); line.pop_front(); } }
  void write_array(const uint8_t *d, size_t n) override { tx.insert(tx.end(), d, d + n); }
  bool peek_byte(uint8_t *d) override { if (rx.empty()) return false; *d = rx.front(); return true; }
  bool read_array(uint8_t *d, size_t n) override {
    if (rx.size() < n) return false;
    for (size_t i = 0; i < n; i++) { d[i] = rx.front(); rx.pop_front(); }
    return true;
  }
  size_t available() override { return rx.size(); }
  uart::UARTFlushResult flush() override { return uart::UARTFlushResult::UART_FLUSH_RESULT_SUCCESS; }
 protected:
  void check_logger_conflict() override {}
};

static Frame mk(uint8_t target, uint8_t sender, std::vector<uint8_t> p) { Frame f; f.target = target; f.sender = sender; f.payload = p; return f; }
static void put(std::deque<uint8_t> &q, const Frame &f) { auto b = f.encode(); q.insert(q.end(), b.begin(), b.end()); }
static const std::vector<uint8_t> PINGP = {0x02, 'P', 'i', 'n', 'g'};

// Pulls frames out of a byte queue.
struct Reader {
  FrameParser p;
  bool next(std::deque<uint8_t> &q, Frame &f) {
    while (!q.empty()) { uint8_t b = q.front(); q.pop_front(); if (p.feed(b, g_now, f)) return true; }
    return false;
  }
};

struct FakeERV {
  uint8_t adopted = 0;
  bool token_out = false;
  uint32_t token_since = 0, next_grant = 0, next_ping = 0;
  bool acked = false;
  int grants = 0, timeouts = 0, foreign = 0, dup_acks = 0, reads = 0, writes = 0, unexpected = 0;
  Reader r;
  void step(Wire &w) {  // w.tx = from bridge, w.line = to bridge
    Frame f;
    while (r.next(w.tx, f)) {
      if (f.target != 0x10) { unexpected++; continue; }
      if (!adopted) {
        if (f.type() == 0x03) { adopted = f.sender; printf("  ERV adopted client 0x%02X at %u ms\n", adopted, g_now); }
        continue;
      }
      if (f.sender != adopted) { foreign++; continue; }
      if (!token_out) { unexpected++; continue; }
      switch (f.type()) {
        case 0x05: if (acked) dup_acks++; acked = true; break;
        case 0x20: { reads++; std::vector<uint8_t> p = {0x21};
          for (size_t i = 1; i + 1 < f.payload.size(); i += 2) { p.insert(p.end(), {f.payload[i], f.payload[i + 1], 4, 1, 2, 3, 4}); }
          put(w.line, mk(adopted, 0x10, p)); token_since = g_now; break; }
        case 0x40: { writes++; put(w.line, mk(adopted, 0x10, {0x41, f.payload[1], f.payload[2]})); token_since = g_now; break; }
        case 0x04: token_out = false; put(w.line, mk(adopted, 0x10, {0x05})); next_grant = g_now + 20; break;
        default: unexpected++;
      }
    }
    if (!adopted) {
      if (g_now >= next_ping) { put(w.line, mk(0x01, 0x10, PINGP)); next_ping = g_now + 200; }
      return;
    }
    if (token_out && g_now - token_since > (acked ? 1000u : 100u)) { timeouts++; token_out = false; next_grant = g_now + 20; }
    if (!token_out && g_now >= next_grant) {
      put(w.line, mk(adopted, 0x10, {0x04})); token_out = true; acked = false; token_since = g_now; grants++;
    }
  }
};

// Device behind a link: the wall panel on its wire, or the broan controller on the virtual UART.
static uint8_t g_big_reader = 0;
static uint32_t g_panel_max_delay = 0;  // the real touchscreen answers grants late while it redraws
static uint32_t rnd();
static int g_talked_over = 0;  // the bridge started sending while the panel was still sending
struct FakeClient {
  const char *name; uint8_t addr; bool answers_broadcast_ping;
  uint32_t read_every_ms;
  bool connected = true, have_token = false, waiting = false;
  uint32_t last_read = 0, wait_since = 0, last_token = 0;
  int grants = 0, replies = 0, reply_timeouts = 0, stray = 0;
  Reader r;
  uint32_t busy_until = 0;
  // in: bytes from bridge; out: bytes to bridge
  void step(std::deque<uint8_t> &in, std::deque<uint8_t> &out) {
    if (!connected) { in.clear(); return; }
    if (g_now < busy_until) return;
    if (g_panel_max_delay && addr == g_big_reader && read_every_ms == 300 && !in.empty() && !busy_until && rnd() % 5 == 0) {
      busy_until = g_now + rnd() % g_panel_max_delay; return;
    }
    busy_until = 0;
    Frame f;
    while (r.next(in, f)) {
      if (f.type() == 0x02 && (f.target == 0x01 || f.target == addr) && answers_broadcast_ping) {
        std::vector<uint8_t> p = f.payload; p[0] = 0x03; put(out, mk(0x10, addr, p)); continue;
      }
      if (f.target != addr) continue;
      switch (f.type()) {
        case 0x04:
          grants++; have_token = true; last_token = g_now; put(out, mk(0x10, addr, {0x05}));
          if (g_now - last_read >= read_every_ms) {
            last_read = g_now; waiting = true; wait_since = g_now;
            // The real wall panel reads ~15 registers at once (108-byte reply seen on the bus); the controller reads 2.
            std::vector<uint8_t> req = {0x20};
            int n = addr == g_big_reader ? 15 : 2;
            for (int i = 0; i < n; i++) { req.push_back(uint8_t(i)); req.push_back(0x20); }
            put(out, mk(0x10, addr, req));
          } else { have_token = false; put(out, mk(0x10, addr, {0x04})); }
          break;
        case 0x21: case 0x41:
          if (!waiting) { stray++; break; }
          replies++; waiting = false; have_token = false; put(out, mk(0x10, addr, {0x04})); break;
        case 0x05: break;
        default: stray++;
      }
    }
    if (waiting && g_now - wait_since > 200) { reply_timeouts++; waiting = false; have_token = false; }
  }
};

static uint8_t g_panel_addr = 0x11;
static uint32_t g_max_stall = 1, g_next_loop = 0, g_rng = 12345;
static uint32_t rnd() { g_rng = g_rng * 1103515245 + 12345; return (g_rng >> 16) & 0x7fff; }
struct Result { uint32_t erv_errs = 0, panel_errs = 0; FakeERV erv; FakeClient panel{"panel", g_panel_addr, true, 300}; FakeClient ctl{"controller", 0x12, true, 250}; int warnings; };

static uint32_t g_replug_at = 0;  // panel answers again from this time on (0 = never)
static int g_grants_at_replug = 0;
static size_t g_prev_tx = 0;
static void run(const char *title, bool panel_present, uint32_t unplug_at, uint32_t total_ms, Result &R) {
  printf("\n=== %s ===\n", title);
  g_now = 1; g_warnings = 0; g_next_loop = 0; g_prev_tx = 0; g_talked_over = 0;
  Wire erv_w, panel_w;
  VirtualUART vu;
  BroanBridge b;
  b.set_erv_uart(&erv_w); b.set_panel_uart(&panel_w); b.set_controller_uart(&vu);
  b.setup();
  R.panel.connected = panel_present;
  std::deque<uint8_t> ctl_out;
  for (; g_now < total_ms; g_now++) {
    if (unplug_at && g_now == unplug_at) { R.panel.connected = false; printf("  -- panel unplugged at %u ms\n", g_now); }
    if (g_replug_at && g_now == g_replug_at) { R.panel.connected = true; g_grants_at_replug = R.panel.grants; printf("  -- panel answering again at %u ms\n", g_now); }
    R.erv.step(erv_w);                       // ERV reads bridge->erv, writes erv_w.rx
    // the panel's wire: bridge writes panel_w.tx, panel answers into panel_w.rx
    size_t from_bridge = panel_w.tx.size();
    if (from_bridge > g_prev_tx && !panel_w.line.empty()) g_talked_over++;
    R.panel.step(panel_w.tx, panel_w.line);
    g_prev_tx = panel_w.tx.size();
    erv_w.tick(); panel_w.tick();
    if (g_now < g_next_loop) continue;
    g_next_loop = g_now + 1 + rnd() % g_max_stall;
    b.loop();
    // controller (broan) runs right after the bridge in the same loop
    std::deque<uint8_t> in;
    while (vu.available()) { uint8_t c; vu.read_array(&c, 1); in.push_back(c); }
    R.ctl.step(in, ctl_out);
    if (!ctl_out.empty()) { std::vector<uint8_t> v(ctl_out.begin(), ctl_out.end()); ctl_out.clear(); vu.write_array(v.data(), v.size()); }
  }
  R.warnings = g_warnings;
  R.erv_errs = b.erv_errors(); R.panel_errs = b.panel_errors();
  printf("  bridge parser errors: erv=%u panel=%u\n", R.erv_errs, R.panel_errs);
  printf("  ERV: adopted=0x%02X grants=%d reads=%d timeouts=%d foreign=%d dup_acks=%d unexpected=%d\n", R.erv.adopted, R.erv.grants,
         R.erv.reads, R.erv.timeouts, R.erv.foreign, R.erv.dup_acks, R.erv.unexpected);
  for (FakeClient *c : {&R.panel, &R.ctl})
    printf("  %-10s grants=%d replies=%d reply_timeouts=%d stray=%d\n", c->name, c->grants, c->replies, c->reply_timeouts, c->stray);
}

int main(int argc, char **argv) {
  g_verbose = argc > 1;
  int fails = 0;
  auto check = [&](bool ok, const char *what) { printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; };

  for (uint32_t stall : {1u, 25u})
  for (uint8_t pa : {0x11, 0x12}) {
  g_panel_addr = pa; g_max_stall = stall; g_next_loop = 0;
  g_big_reader = pa;  // the panel's reads (to its own address) are the big ones
  printf("\n##### panel address 0x%02X, main loop stalls up to %u ms #####\n", pa, stall);
  { Result R; run("panel present from power-up", true, 0, 60000, R);
    check(R.erv.adopted == pa, "ERV adopts the panel's address");
    check(R.erv.timeouts == 0 && R.erv.foreign == 0 && R.erv.dup_acks == 0 && R.erv.unexpected == 0, "ERV sees one clean client");
    check(R.erv_errs == 0 && R.panel_errs == 0, "bridge drops no frames");
    check(R.panel.replies > 150 && R.panel.reply_timeouts == 0 && R.panel.stray == 0, "panel gets all its replies");
    check(R.ctl.replies > 150 && R.ctl.reply_timeouts == 0 && R.ctl.stray == 0, "controller gets all its replies"); }

  { Result R; run("no panel at all", false, 0, 60000, R);
    check(R.erv.adopted == 0x12, "controller claims the ERV after the grace period");
    check(R.erv.timeouts == 0 && R.erv.foreign == 0 && R.erv.unexpected == 0, "ERV sees one clean client");
    check(R.ctl.replies > 150 && R.ctl.reply_timeouts == 0, "controller gets all its replies"); }

  { Result R; run("panel unplugged at 30 s", true, 30000, 90000, R);
    check(R.erv.adopted == pa, "ERV stays on the panel's address");
    check(R.erv.timeouts <= 1 && R.erv.foreign == 0 && R.erv.unexpected == 0, "ERV loses at most the turn the panel left in");
    check(R.ctl.replies > 280 && R.ctl.reply_timeouts == 0, "controller keeps working after the unplug"); }

  { Result R; g_panel_max_delay = 220; run("panel often takes up to 220 ms to answer", true, 0, 120000, R); g_panel_max_delay = 0;
    printf("  bridge talked over the panel: %d\n", g_talked_over);
    check(R.warnings == 0, "a slow panel is never declared gone");
    check(R.panel.replies > 200 && R.panel.reply_timeouts <= 2, "slow panel gets its replies");
    check(g_talked_over <= 2, "bridge does not talk over a late answer");
    check(R.erv.foreign == 0 && R.erv.unexpected == 0 && R.erv.dup_acks == 0, "ERV sees one clean client");
    check(R.ctl.replies > 250 && R.ctl.reply_timeouts == 0, "controller keeps working"); }

  // A panel only talks when it is handed the token, so the bridge has to keep offering it one.
  for (uint32_t gap : {400u, 40000u}) {
    Result R; g_replug_at = 30000 + gap;
    run(gap < 1000 ? "panel stalls for 0.4 s" : "panel silent for 40 s, then back", true, 30000, 120000, R);
    g_replug_at = 0;
    int back = R.panel.grants - g_grants_at_replug;
    printf("  panel grants after coming back: %d\n", back);
    check(back > 500, "panel gets its turns back");
    check(R.panel.reply_timeouts <= 1 && R.panel.stray <= 1, "panel gets its replies after coming back");
    check(R.erv.foreign == 0 && R.erv.unexpected == 0 && R.erv.dup_acks == 0, "ERV sees one clean client");
    check(R.ctl.replies > 350 && R.ctl.reply_timeouts == 0, "controller keeps working throughout");
  }
  }

  printf("\n%s (%d failure(s))\n", fails ? "FAILED" : "ALL PASSED", fails);
  return fails != 0;
}
