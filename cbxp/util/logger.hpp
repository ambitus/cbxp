#pragma once

#include <cstddef>
#include <iostream>
#include <string>

namespace CBXP {
class Logger {
 private:
  bool debug_;
  std::string ansi_bright_red_    = "\033[91m";
  std::string ansi_bright_green_  = "\033[92m";
  std::string ansi_bright_yellow_ = "\033[93m";
  std::string ansi_reset_         = "\033[0m";
  explicit Logger();

 public:
  explicit Logger(Logger const&) = delete;
  void operator=(Logger const&)  = delete;
  static Logger& getInstance();
  void setDebug(bool debug);
  void debug(const std::string& message, const std::string& body = "") const;
  void debugAllocate(const void* p_memory, int rmode, int byte_count) const;
  void debugFree(const void* p_memory) const;
  // base_offset is the offset of p_buffer[0] relative to the start of the
  // structure being dumped. A negative value labels the lines with negative
  // offsets, and lines are aligned so that offset 0 starts a line.
  void hexDump(const char* p_buffer, int length, bool intended_nullptr = false,
               ptrdiff_t base_offset = 0) const;
};
}  // namespace CBXP

