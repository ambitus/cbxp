#include "control_block_metadata.hpp"

#include <fnmatch.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <nlohmann/json.hpp>

#include "control_block_error.hpp"
#include "util/logger.hpp"
#include "zos_subpools.hpp"

namespace CBXP {

FieldType ControlBlockMetadata::stringToType(const std::string& type_str) {
  if (type_str == "string") {
    return STRING;
  }
  if (type_str == "signed-integer") {
    return SIGNED_INT;
  }
  if (type_str == "unsigned-integer") {
    return UNSIGNED_INT;
  }
  if (type_str == "hex") {
    return HEX;
  }
  if (type_str == "address") {
    return ADDRESS;
  }
  if (type_str == "bitstring") {
    return BITSTRING;
  }
  if (type_str == "triplet") {
    return HEX;
  }
  return UNSIGNED_INT;
}

ControlBlockMetadata::ControlBlockMetadata(
    const nlohmann::json_schema::json_validator& cbxp_schema_validator,
    const nlohmann::json& control_block_map) {
  // Validate before reading any attribute, as the schema guarantees the
  // fields read below exist and have the right type.
  try {
    cbxp_schema_validator.validate(control_block_map);
  } catch (const std::invalid_argument& e) {
    Logger::getInstance().debug("Control block failed validation: " +
                                std::string(e.what()));
    throw CbxpSchemaValidationError();
  }

  storage_attributes_.key =
      control_block_map["storageAttributes"]["key"].get<uint8_t>();
  control_block_name_ = control_block_map["name"].get<std::string>();

  for (auto it = control_block_map["storageAttributes"]["subpools"].begin();
       it != control_block_map["storageAttributes"]["subpools"].end(); ++it) {
    // Subpool entries may be integers or strings (e.g. "nucleus"); skip
    // strings.
    if (!(*it).is_number_integer()) {
      storage_attributes_.is_common    = true;
      storage_attributes_.is_protected = false;
      continue;
    }
    unsigned char subpool          = (*it).get<uint8_t>();
    const zos::SubpoolInfo* p_info = zos::getSubpoolInfo(subpool);
    if (p_info == nullptr) {
      // If subpool information isn't there, we try to get the control block
      storage_attributes_.is_common    = true;
      storage_attributes_.is_protected = false;
    } else {
      storage_attributes_.is_common    = zos::isCommon(p_info->location);
      storage_attributes_.is_protected = p_info->fetch_protected;
    }
  }

  for (auto it = control_block_map["pointedToBy"].begin();
       it != control_block_map["pointedToBy"].end(); ++it) {
    std::string pointed_to_by = (*it).get<std::string>();
    pointed_to_by_.push_back(pointed_to_by);
  }

  if (control_block_map.contains("fixedAddress")) {
    p_fixed_address_ = reinterpret_cast<void*>(
        control_block_map["fixedAddress"].get<uintptr_t>());
    has_fixed_address_ = true;
  }

  for (auto section_it = control_block_map["sections"].begin();
       section_it != control_block_map["sections"].end(); ++section_it) {
    for (auto it = (*section_it)["fields"].begin();
         it != (*section_it)["fields"].end(); ++it) {
      std::string name          = (*it)["name"].get<std::string>();
      ptrdiff_t offset          = (*it)["offset"].get<ptrdiff_t>();
      size_t length             = (*it)["length"].get<int>();
      bool end_of_control_block = (*it).contains("endOfControlBlock") &&
                                  (*it)["endOfControlBlock"].get<bool>();
      if (offset < min_offset_) {
        min_offset_ = offset;
      }
      // endOfControlBlock fields mark the boundary address only - do not
      // count their length toward the control block size.
      if (end_of_control_block) {
        if (offset > max_offset_) {
          max_offset_ = offset;
        }
      } else if (offset + static_cast<ptrdiff_t>(length) > max_offset_) {
        max_offset_ = offset + static_cast<ptrdiff_t>(length);
      }
      std::string points_to = "";
      if ((*it).contains("pointsTo")) {
        // Also build inclusion MAP
        points_to = (*it)["pointsTo"].get<std::string>();
        includables_.push_back(points_to);
      }
      std::string type_str    = (*it)["type"].get<std::string>();
      FieldType type          = ControlBlockMetadata::stringToType(type_str);
      bool repeated           = false;
      std::string count       = "";
      std::string ignore_mask = "";
      if ((*it).contains("repeated")) {
        repeated = (*it)["repeated"].get<bool>();
      }
      if (repeated and (*it).contains("count")) {
        count = (*it)["count"].get<std::string>();
      }
      if (repeated and (*it).contains("ignoreMask")) {
        ignore_mask = (*it)["ignoreMask"].get<std::string>();
      }
      if ((*it).contains("eyecatcher") && (*it)["eyecatcher"].get<bool>() &&
          (*it).contains("init")) {
        const auto& init_arr = (*it)["init"];
        auto str_item        = std::find_if(
            init_arr.begin(), init_arr.end(), [](const nlohmann::json& item) {
              return item["type"].get<std::string>() == "string";
            });
        if (str_item != init_arr.end()) {
          eyecatcher_field_ = {offset, length,
                               (*str_item)["value"].get<std::string>()};
        }
      }
      control_block_field_t field = {name,  offset,      length,
                                     type,  points_to,   repeated,
                                     count, ignore_mask, end_of_control_block};
      control_block_map_[name]    = field;
    }
  }
}

const void* ControlBlockMetadata::getFixedAddress() const {
  if (!has_fixed_address_) {
    Logger::getInstance().debug("The '" + control_block_name_ +
                                "' control block has no fixed address and no "
                                "parent control block, so it is unreachable.");
    throw CbxpBlockUnreachableError();
  }
  return p_fixed_address_;
}

const control_block_field_t* ControlBlockMetadata::findPointerFieldTo(
    const std::string& child_name) const {
  for (const auto& [name, field] : control_block_map_) {
    if (field.points_to == child_name) {
      return &field;
    }
  }
  return nullptr;
}

size_t ControlBlockMetadata::getRepeatCount(const control_block_field_t& field,
                                            const void* p_block) const {
  if (field.count.empty()) {
    return 1;
  }
  auto to_lower = [](std::string str) {
    std::transform(str.begin(), str.end(), str.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return str;
  };
  const std::string count_name = to_lower(field.count);
  for (const auto& [name, count_field] : control_block_map_) {
    if (to_lower(name) != count_name) {
      continue;
    }
    const char* p_count =
        static_cast<const char*>(p_block) + count_field.offset;
    int64_t count = 0;
    if (count_field.type == SIGNED_INT) {
      switch (count_field.length) {
        case 1:
          count = ControlBlockFieldFormatter::sint<int8_t>(p_count);
          break;
        case 2:
          count = ControlBlockFieldFormatter::sint<int16_t>(p_count);
          break;
        case 8:
          count = ControlBlockFieldFormatter::sint<int64_t>(p_count);
          break;
        default:
          count = ControlBlockFieldFormatter::sint<int32_t>(p_count);
      }
    } else {
      switch (count_field.length) {
        case 1:
          count = ControlBlockFieldFormatter::uint<uint8_t>(p_count);
          break;
        case 2:
          count = ControlBlockFieldFormatter::uint<uint16_t>(p_count);
          break;
        case 8:
          count = static_cast<int64_t>(
              ControlBlockFieldFormatter::uint<uint64_t>(p_count));
          break;
        default:
          count = ControlBlockFieldFormatter::uint<uint32_t>(p_count);
      }
    }
    return count > 0 ? static_cast<size_t>(count) : 0;
  }
  // validateControlBlockReferences guarantees the count field exists.
  throw CbxpJsonValueError();
}

bool ControlBlockMetadata::isEntryIgnored(const control_block_field_t& field,
                                          const void* p_entry) {
  if (field.ignore_mask.empty()) {
    return false;
  }
  const uint32_t mask =
      static_cast<uint32_t>(std::stoull(field.ignore_mask, nullptr, 16)) << 24;
  return (ControlBlockFieldFormatter::uint<uint32_t>(p_entry) & mask) != 0;
}
}  // namespace CBXP

