#include "control_blocks/control_block.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>

#include "control_block_error.hpp"
#include "util/address_util.hpp"
#include "util/logger.hpp"

namespace CBXP {

ControlBlock::ControlBlock(TraversalContext& ctx, const cbxp_options_t& options,
                           const std::string& control_block_name,
                           const void* p_address, size_t buffer_length)
    : ctx_(ctx),
      control_block_metadata_(
          ctx.control_block_metadata_map.at(control_block_name)),
      p_address_(p_address),
      buffer_length_(buffer_length) {
  // Resolve include patterns into child_options_ for this node.
  child_options_ = IncludeResolver::resolve(options.include_patterns,
                                            control_block_metadata_,
                                            ctx_.control_block_metadata_map);
  // Parse filter strings; child filters are pushed into child_options_.
  filter_set_.parse(options.filters, child_options_, control_block_name);
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------

NodeParseResult ControlBlock::parse() {
  NodeParseResult result;
  result.filter_passed = true;
  result.json          = nullptr;

  // Verify the whole block fits in the caller's buffer before reading anything;
  // no-op when skip_buffer_length_check is true (live memory).
  ControlBlock::checkDataLength(ControlBlock::getReadableLength());

  if (!ControlBlock::eyecatcherMatches()) {
    return result;  // json stays null
  }

  result.json = ControlBlock::parseFields();

  if (!filter_set_.match(result.json)) {
    result.filter_passed = false;
    Logger::getInstance().debug(
        "Filters rejected '" + control_block_metadata_.getName() +
        "' at address " + addressToString(p_address_) + ": discarding " +
        std::to_string(pending_children_.size()) + " pending child(ren)");
    pending_children_.clear();  // rejected: do not load children
    return result;
  }

  ControlBlock::enqueuePendingChildren();

  for (const auto& [name, child_opt] : child_options_) {
    result.child_filtered[name] = !child_opt.filters.empty();
  }

  return result;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

bool ControlBlock::eyecatcherMatches() const {
  const eyecatcher_field_t& ec = control_block_metadata_.getEyecatcherField();
  if (ec.expected.empty()) {
    return true;
  }
  const char* p_raw = static_cast<const char*>(p_address_) + ec.offset;
  std::string actual =
      ControlBlockFieldFormatter::getString(p_raw, static_cast<int>(ec.length));
  std::string expected = ec.expected;
  expected.erase(expected.find_last_not_of(" \t\0", std::string::npos, 3) + 1);
  if (actual != expected) {
    Logger::getInstance().debug("Eyecatcher mismatch for '" +
                                control_block_metadata_.getName() + "' at " +
                                [&]() {
                                  std::ostringstream oss;
                                  oss << p_address_;
                                  return oss.str();
                                }() +
                                ": expected '" + expected + "', got '" +
                                actual + "' - skipping");
    return false;
  }
  return true;
}

void ControlBlock::checkDataLength(ptrdiff_t offset) const {
  if (ctx_.skip_buffer_length_check) {
    return;
  }
  if (offset < 0) {
    return;
  }
  Logger::getInstance().debug(
      "Checking if specified buffer (" + std::to_string(buffer_length_) +
      " bytes) too small to contain the '" + control_block_metadata_.getName() +
      "' control block (requires at least " + std::to_string(offset) +
      " bytes)...");
  if (static_cast<size_t>(offset) > buffer_length_) {
    throw DataLengthError();
  }
}

ptrdiff_t ControlBlock::getReadableLength() const {
  return control_block_metadata_.getName() == "psa"
             ? (control_block_metadata_.getMaxOffset() - 8) / 2
             : control_block_metadata_.getMaxOffset();
}

nlohmann::json ControlBlock::fieldToJson(const control_block_field_t& field,
                                         ptrdiff_t extra_offset) {
  ptrdiff_t offset = field.offset + extra_offset;
  ControlBlock::checkDataLength(offset);

  nlohmann::json field_json;
  const char* p_base = static_cast<const char*>(p_address_);

  try {
    switch (field.type) {
      case STRING:
        field_json = control_block_metadata_.formatter_.getString(
            p_base + offset, field.length);
        break;
      case UNSIGNED_INT:
        if (field.length == 8) {
          field_json = control_block_metadata_.formatter_.uint<uint64_t>(
              p_base + offset);
        } else if (field.length == 2) {
          field_json = control_block_metadata_.formatter_.uint<uint16_t>(
              p_base + offset);
        } else if (field.length == 1) {
          field_json =
              control_block_metadata_.formatter_.uint<uint8_t>(p_base + offset);
        } else {
          field_json = control_block_metadata_.formatter_.uint<uint32_t>(
              p_base + offset);
        }
        break;
      case SIGNED_INT:
        if (field.length == 8) {
          field_json =
              control_block_metadata_.formatter_.sint<int64_t>(p_base + offset);
        } else if (field.length == 2) {
          field_json =
              control_block_metadata_.formatter_.sint<int16_t>(p_base + offset);
        } else if (field.length == 1) {
          field_json =
              control_block_metadata_.formatter_.sint<int8_t>(p_base + offset);
        } else {
          field_json =
              control_block_metadata_.formatter_.sint<int32_t>(p_base + offset);
        }
        break;
      case BITSTRING:
        if (field.length == 8) {
          field_json = control_block_metadata_.formatter_.getBitmap<uint64_t>(
              p_base + offset);
        } else if (field.length == 2) {
          field_json = control_block_metadata_.formatter_.getBitmap<uint16_t>(
              p_base + offset);
        } else if (field.length == 1) {
          field_json = control_block_metadata_.formatter_.getBitmap<uint8_t>(
              p_base + offset);
        } else {
          field_json = control_block_metadata_.formatter_.getBitmap<uint32_t>(
              p_base + offset);
        }
        break;
      case HEX:
      case ADDRESS:
        if (field.type == HEX && field.length != 4 && field.length != 8) {
          field_json = control_block_metadata_.formatter_.getHexBytes(
              p_base + offset, field.length);
        } else if (field.length == 8) {
          field_json = control_block_metadata_.formatter_.getHex<uint64_t>(
              p_base + offset);
        } else {
          field_json = control_block_metadata_.formatter_.getHex<uint32_t>(
              p_base + offset);
        }
        break;
    }
  } catch (const std::exception& e) {
    Logger::getInstance().debug(
        "Unexpected error reading field '" + field.name + "' (type " +
        std::to_string(static_cast<int>(field.type)) + ", offset " +
        std::to_string(offset) + ") of '" + control_block_metadata_.getName() +
        "' at address " + addressToString(p_address_) + ": " + e.what());
    throw CbxpBlockUnreachableError();
  }

  // For an included child pointer field: enqueue the target and return the raw
  // pointer hex as a placeholder, which the engine resolves after traversal.
  if (!field.points_to.empty() &&
      child_options_.find(field.points_to) != child_options_.end()) {
    const std::string& child_name = field.points_to;
    const void* p_child_addr =
        ControlBlockFieldFormatter::pointer(p_base + offset, field.length);

    // Reject guard page addresses before enqueueing: the 0C4 fires
    // before any C++ catch, so a try/catch can't handle it.
    if (isGuardPageAddress(p_child_addr)) {
      Logger::getInstance().debug(
          "Skipping enqueue of '" + child_name +
          "' - address falls in PSA fetch-protected range " + kGuardPageRange);
      return field_json;  // leave raw hex placeholder in place
    }

    // Defer enqueueing until this node's filters are evaluated, so children of
    // rejected nodes are never loaded.
    pending_children_.push_back({p_child_addr, child_name,
                                 child_options_[child_name],
                                 /*is_root=*/false});
    // Return the raw hex as a placeholder regardless - the engine will
    // patch it to the real child JSON once that node finishes processing.
  }

  return field_json;
}

void ControlBlock::enqueuePendingChildren() {
  size_t enqueued = 0;
  for (const PendingNode& child : pending_children_) {
    const VisitKey visit_key = child.p_address;
    std::string addr_str     = addressToString(child.p_address);
    if (ctx_.visited.find(visit_key) == ctx_.visited.end()) {
      // Mark in-progress before enqueueing so two parents at the same BFS level
      // can't double-enqueue the same child address.
      ctx_.visited[visit_key]             = false;  // sentinel
      ctx_.control_block_names[visit_key] = child.control_block_name;
      ctx_.first_options[visit_key]       = child.options;
      ctx_.queue.push(child);
      ++enqueued;
      Logger::getInstance().debug("Enqueued '" + child.control_block_name +
                                  "' at address " + addr_str);
    } else {
      Logger::getInstance().debug("Already visited/enqueued '" +
                                  child.control_block_name + "' at address " +
                                  addr_str);
      // The first path to an address decides its include/filter options; warn
      // when this path asked for something different, as it is ignored.
      const cbxp_options_t& first = ctx_.first_options.at(visit_key);
      if (first.include_patterns != child.options.include_patterns ||
          first.filters != child.options.filters) {
        Logger::getInstance().debug(
            "Include/filter options for '" + child.control_block_name +
            "' at address " + addr_str + " reached via '" +
            control_block_metadata_.getName() + "' at address " +
            addressToString(p_address_) +
            " differ from those of the first path that reached it; the first "
            "path's options apply and these are ignored");
      }
    }
  }
  if (!pending_children_.empty()) {
    Logger::getInstance().debug(
        "'" + control_block_metadata_.getName() + "' at address " +
        addressToString(p_address_) + ": enqueued " + std::to_string(enqueued) +
        " of " + std::to_string(pending_children_.size()) +
        " pending child(ren)");
  }
  pending_children_.clear();
}

nlohmann::json ControlBlock::parseFields() {
  nlohmann::json control_block_json = {};
  std::unordered_map<std::string, control_block_field_t> repeated_fields;
  size_t psa_fields_skipped = 0;

  for (const auto& [field_name, field_data] :
       control_block_metadata_.getMap()) {
    if (field_data.end_of_control_block) {
      continue;
    }
    if (control_block_metadata_.getName() == "psa" &&
        field_data.offset >= ControlBlock::getReadableLength() &&
        field_data.offset >= 0) {
      ++psa_fields_skipped;
      continue;
    }

    std::string lower_name = field_name;
    std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    if (field_data.repeated) {
      repeated_fields[lower_name] = field_data;
      continue;
    }

    control_block_json[lower_name] = ControlBlock::fieldToJson(field_data);
  }

  if (psa_fields_skipped > 0) {
    Logger::getInstance().debug("Skipped " +
                                std::to_string(psa_fields_skipped) +
                                " 'psa' field(s) beyond the readable range");
  }

  // --- repeated fields ---
  for (const auto& [field_name, field_data] : repeated_fields) {
    nlohmann::json field_json    = {};
    field_json[field_name + "s"] = {};

    const size_t count =
        control_block_metadata_.getRepeatCount(field_data, p_address_);
    Logger::getInstance().debug("Repeated field '" + field_name +
                                "': count_field='" + field_data.count +
                                "', count=" + std::to_string(count));

    size_t entries_ignored = 0;

    for (size_t i = 0; i < count; ++i) {
      // ignoreMask matches (e.g. unused slots) are dropped up front, so they
      // are neither emitted nor followed.  Child filters are applied later by
      // TraversalEngine::resolvePlaceholders.
      if (!field_data.ignore_mask.empty() && !field_data.points_to.empty() &&
          child_options_.find(field_data.points_to) != child_options_.end()) {
        ControlBlock::checkDataLength(
            field_data.offset + static_cast<ptrdiff_t>(i) * field_data.length);
        const char* p_entry_raw = static_cast<const char*>(p_address_) +
                                  field_data.offset + i * field_data.length;
        if (ControlBlockMetadata::isEntryIgnored(field_data, p_entry_raw)) {
          ++entries_ignored;
          continue;
        }
      }

      nlohmann::json entry = ControlBlock::fieldToJson(
          field_data, static_cast<ptrdiff_t>(i) * field_data.length);

      if (!entry.is_null()) {
        field_json[field_name + "s"].push_back(entry);
      }
    }

    if (entries_ignored > 0) {
      Logger::getInstance().debug(
          "Repeated field '" + field_name + "': ignored " +
          std::to_string(entries_ignored) + " of " + std::to_string(count) +
          " entries (ignoreMask)");
    }

    control_block_json.merge_patch(field_json);
  }

  return control_block_json;
}

}  // namespace CBXP
