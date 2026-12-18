#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>
namespace esphome {
uint32_t millis();
namespace setup_priority { static const float BUS = 1000.0f; }
class Component { public: virtual ~Component() {} virtual void setup() {} virtual void loop() {} virtual void dump_config() {} virtual float get_setup_priority() const { return 0; } };
class HighFrequencyLoopRequester { public: void start() {} };
constexpr size_t format_hex_pretty_size(size_t n) { return n * 3; }
template<size_t N> char *format_hex_pretty_to(char (&b)[N], const std::vector<uint8_t> &d, char sep) {
  size_t p = 0; b[0] = 0;
  for (auto x : d) { if (p + 4 > N) break; p += snprintf(b + p, N - p, "%02X%c", x, sep); }
  if (p) b[p - 1] = 0;
  return b;
}
}
#define ESP_LOGD(tag, ...) do { if (g_verbose) { printf("  D "); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define ESP_LOGI(tag, ...) do { printf("  I "); printf(__VA_ARGS__); printf("\n"); } while (0)
#define ESP_LOGW(tag, ...) do { printf("  W "); printf(__VA_ARGS__); printf("\n"); g_warnings++; } while (0)
#define ESP_LOGCONFIG ESP_LOGI
extern bool g_verbose; extern int g_warnings;
