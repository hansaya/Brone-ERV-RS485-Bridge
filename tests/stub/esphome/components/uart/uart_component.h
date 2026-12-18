#pragma once
#include "esphome/core/component.h"
namespace esphome { namespace uart {
enum class UARTFlushResult { UART_FLUSH_RESULT_SUCCESS };
class UARTComponent { public:
  virtual ~UARTComponent() {}
  virtual void write_array(const uint8_t *data, size_t len) = 0;
  virtual bool peek_byte(uint8_t *data) = 0;
  virtual bool read_array(uint8_t *data, size_t len) = 0;
  virtual size_t available() = 0;
  virtual UARTFlushResult flush() = 0;
  void set_baud_rate(uint32_t) {} void set_data_bits(uint8_t) {} void set_stop_bits(uint8_t) {}
 protected: virtual void check_logger_conflict() = 0; };
}}
