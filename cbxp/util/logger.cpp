#define _POSIX_SOURCE

#include "util/logger.hpp"

#include <unistd.h>

#include <cctype>
#include <csignal>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>

#include "util/safe_read.hpp"

namespace CBXP {
Logger::Logger() { debug_ = false; }

Logger& Logger::getInstance() {
  static Logger instance;
  return instance;
}

void Logger::setDebug(bool debug) { debug_ = debug; }

void Logger::debug(const std::string& message, const std::string& body) const {
  if (!debug_) {
    return;
  }
  std::string cbxp_header = "cbxp:";
  if (isatty(fileno(stdout))) {
    cbxp_header = ansi_bright_yellow_ + cbxp_header + ansi_reset_;
  }
  std::cout << cbxp_header << " " << message << std::endl;
  if (body != "") {
    char max_line_length = 80;
    std::cout << std::endl;
    for (size_t i = 0; i < body.length(); i += max_line_length) {
      std::cout << body.substr(i, max_line_length) << std::endl;
    }
    std::cout << std::endl;
  }
}

void Logger::debugAllocate(const void* p_memory, int rmode,
                           int byte_count) const {
  if (!debug_) {
    return;
  }
  std::ostringstream oss;
  oss << "Allocated " << byte_count << " bytes in " << rmode
      << "-bit memory at address " << p_memory;
  Logger::debug(oss.str());
}

void Logger::debugFree(const void* p_memory) const {
  if (!debug_) {
    return;
  }
  std::ostringstream oss;
  oss << "Freeing memory at address " << p_memory << " ...";
  Logger::debug(oss.str());
}

void Logger::hexDump(const char* p_buffer, int length, bool intended_nullptr,
                     ptrdiff_t base_offset) const {
  if (!debug_) {
    return;
  }

  if ((p_buffer == nullptr) && (!intended_nullptr)) {
    std::cout << std::endl << "N/A" << std::endl << std::endl;
    return;
  }

  // Copy the storage once (guarded, so --debug cannot abend on an unreadable
  // address); everything below reads from the copies, never from p_buffer.
  // raw buffer is used to preserve raw values post e2a conversion later.
  auto raw_unique_ptr = std::make_unique<char[]>(length);
  if (!safeCopy(raw_unique_ptr.get(), p_buffer, length)) {
    std::cout << std::endl << "<unreadable storage>" << std::endl << std::endl;
    return;
  }
  auto decoded_unique_ptr = std::make_unique<char[]>(length);
  std::memcpy(decoded_unique_ptr.get(), raw_unique_ptr.get(), length);
  __e2a_l(decoded_unique_ptr.get(), length);

  std::string hex_dump = "\n";
  std::ostringstream hex_stream;
  std::ostringstream decoded_stream;
  int line_bytes = 0;
  for (int i = 0; i < length; i++) {
    const ptrdiff_t offset = base_offset + i;
    // Lines break where the offset is a multiple of 16, so a dump that starts
    // at a negative offset has a short first line and offset 0 starts a line.
    if (i == 0 || offset % 16 == 0) {
      std::string hex_string = hex_stream.str();
      if (isatty(fileno(stdout))) {
        hex_string.resize(195, ' ');
      } else {
        hex_string.resize(51, ' ');
      }
      if (i != 0) {
        hex_dump += hex_string + decoded_stream.str() + "\n";
      }
      hex_stream.str("");
      hex_stream.clear();
      decoded_stream.str("");
      decoded_stream.clear();
      line_bytes = 0;
      // Same 8 character label width for positive and negative offsets.
      if (offset < 0) {
        hex_stream << "-" << std::hex << std::setw(7) << std::setfill('0')
                   << -offset << ":";
      } else {
        hex_stream << std::hex << std::setw(8) << std::setfill('0') << offset
                   << ":";
      }
    }
    if (offset % 2 == 0) {
      hex_stream << " ";
    }
    line_bytes++;
    if (std::isprint(static_cast<unsigned char>(decoded_unique_ptr.get()[i]))) {
      if (isatty(fileno(stdout))) {
        hex_stream << ansi_bright_green_;
        decoded_stream << ansi_bright_green_ << decoded_unique_ptr.get()[i]
                       << ansi_reset_;
      } else {
        decoded_stream << decoded_unique_ptr.get()[i];
      }
    } else {
      if (isatty(fileno(stdout))) {
        if (decoded_unique_ptr.get()[i] == '\t' or
            decoded_unique_ptr.get()[i] == '\r' or
            decoded_unique_ptr.get()[i] == '\n') {
          hex_stream << ansi_bright_yellow_;
          decoded_stream << ansi_bright_yellow_ << '.' << ansi_reset_;
        } else {
          hex_stream << ansi_bright_red_;
          decoded_stream << ansi_bright_red_ << '.' << ansi_reset_;
        }
      } else {
        decoded_stream << '.';
      }
    }
    hex_stream << std::hex << std::setw(2) << std::setfill('0')
               << (static_cast<int>(raw_unique_ptr.get()[i]) & 0xff);
    if (isatty(fileno(stdout))) {
      hex_stream << ansi_reset_;
    }
  }

  std::string hex_string = hex_stream.str();
  if (isatty(fileno(stdout))) {
    if (line_bytes == 16) {
      hex_string.resize(195, ' ');
    } else {
      hex_string.resize(51 + (line_bytes * 5) + (line_bytes * 4), ' ');
    }
  } else {
    hex_string.resize(51, ' ');
  }
  hex_dump += hex_string + decoded_stream.str() + "\n";

  std::cout << hex_dump << std::endl;
}
};  // namespace CBXP
