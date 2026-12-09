#pragma once

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include "control_block_field_formatter.hpp"

namespace CBXP {

enum FieldType { STRING, SIGNED_INT, UNSIGNED_INT, HEX, ADDRESS, BITSTRING };

typedef struct {
  std::string name;
  ptrdiff_t offset;
  size_t length;
  FieldType type;
  std::string points_to;
  bool repeated;
  std::string count;
  std::string ignore_mask;
  bool end_of_control_block;
} control_block_field_t;

typedef struct {
  ptrdiff_t offset;
  size_t length;
  std::string expected;  // ASCII string; empty means no validation
} eyecatcher_field_t;

typedef struct {
  bool is_common;
  bool is_protected;
  unsigned char key;
} storage_attributes_t;

class ControlBlockMetadata {
 private:
  std::unordered_map<std::string, control_block_field_t> control_block_map_ =
      {};
  // Defaults; the constructor overrides them from the mapping and subpool.
  storage_attributes_t storage_attributes_ = {true, false, 8};
  std::string control_block_name_;
  std::vector<std::string> includables_   = {};
  std::vector<std::string> pointed_to_by_ = {};
  ptrdiff_t max_offset_                   = 0;
  ptrdiff_t min_offset_                   = 0;
  void* p_fixed_address_                  = nullptr;
  bool has_fixed_address_                 = false;
  eyecatcher_field_t eyecatcher_field_    = {0, 0, ""};
  static FieldType stringToType(const std::string& type_str);

 public:
  ControlBlockFieldFormatter formatter_;
  const std::unordered_map<std::string, control_block_field_t>& getMap() const {
    return control_block_map_;
  }
  const storage_attributes_t& getStorageAttributes() const {
    return storage_attributes_;
  }
  const std::string& getName() const { return control_block_name_; }
  const std::vector<std::string>& getIncludables() const {
    return includables_;
  }
  const std::vector<std::string>& getPointedToBy() const {
    return pointed_to_by_;
  }
  ptrdiff_t getMaxOffset() const { return max_offset_; }
  // Lowest field offset, 0 or negative (e.g. the CVT prefix).
  ptrdiff_t getMinOffset() const { return min_offset_; }
  const void* getFixedAddress() const;
  // The field whose pointsTo is `child_name`, or nullptr if there is none.
  const control_block_field_t* findPointerFieldTo(
      const std::string& child_name) const;
  // Number of entries of `field` in the control block at `p_block`: the value
  // of its count field for a repeated field, otherwise 1.
  size_t getRepeatCount(const control_block_field_t& field,
                        const void* p_block) const;
  // True if `field` has an ignoreMask and the entry at `p_entry` matches it
  // (e.g. an unused slot).
  static bool isEntryIgnored(const control_block_field_t& field,
                             const void* p_entry);
  const eyecatcher_field_t& getEyecatcherField() const {
    return eyecatcher_field_;
  }
  explicit ControlBlockMetadata(
      const nlohmann::json_schema::json_validator& cbxp_schema_validator,
      const nlohmann::json& control_block_map);
};

}  // namespace CBXP

