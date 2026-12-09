#include "control_block_explorer.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>

#include "cbxp.h"
#include "control_block_error.hpp"
#include "control_blocks/control_block_metadata.hpp"
#include "traversal/traversal_engine.hpp"
#include "util/logger.hpp"

namespace CBXP {

std::unordered_map<std::string, ControlBlockMetadata>
ControlBlockExplorer::loadCustomControlBlockMetadata(
    const nlohmann::json_schema::json_validator& cbxp_schema_validator,
    const std::filesystem::path& path) {
  std::unordered_map<std::string, ControlBlockMetadata> new_maps = {};
  if (!std::filesystem::exists(path) || !std::filesystem::is_directory(path)) {
    throw CbxpPathError();
  }
  for (const auto& file : std::filesystem::directory_iterator(path)) {
    if (file.path().extension() != ".json") {
      continue;
    }
    try {
      std::ifstream ifs(file.path());
      nlohmann::json json_data = nlohmann::json::parse(ifs);
      // Validate before reading "name", as the schema guarantees it exists.
      cbxp_schema_validator.validate(json_data);
      // Control blocks are keyed by the "name" in the mapping, not the file
      // name.
      std::string name = json_data["name"].get<std::string>();
      if (new_maps.find(name) != new_maps.end()) {
        Logger::getInstance().debug(
            "Multiple control blocks named '" + name + "' found in '" +
            path.string() + "'; names must be unique within a directory.");
        throw CbxpJsonValueError();
      }
      Logger::getInstance().debug("Adding '" + name + "' control block from '" +
                                  file.path().string() + "'.");
      new_maps.emplace(name,
                       ControlBlockMetadata(cbxp_schema_validator, json_data));
    } catch (const CBXPError&) {
      throw;
    } catch (const nlohmann::json::parse_error& e) {
      // The file is not well formed JSON at all.
      Logger::getInstance().debug("Could not parse '" + file.path().string() +
                                  "': " + std::string(e.what()));
      throw CbxpJsonParseError();
    } catch (const std::invalid_argument& e) {
      // The validator throws std::invalid_argument when the JSON does not
      // conform to the schema.
      Logger::getInstance().debug("Could not validate '" +
                                  file.path().string() +
                                  "': " + std::string(e.what()));
      throw CbxpSchemaValidationError();
    }
  }
  return new_maps;
}

std::vector<std::string> ControlBlockExplorer::splitCbxpPath(
    const std::string& cbxp_path) {
  std::vector<std::string> paths;
  std::stringstream stream(cbxp_path);
  std::string path;
  while (std::getline(stream, path, ':')) {
    if (!path.empty()) {
      paths.push_back(path);
    }
  }
  return paths;
}

void ControlBlockExplorer::validateControlBlockReferences(
    const std::unordered_map<std::string, ControlBlockMetadata>&
        control_block_metadata_map) {
  auto to_lower = [](std::string str) {
    std::transform(str.begin(), str.end(), str.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return str;
  };
  for (const auto& [name, control_block_metadata] :
       control_block_metadata_map) {
    const auto& parents = control_block_metadata.getPointedToBy();
    auto unknown_parent = std::find_if(
        parents.begin(), parents.end(), [&](const std::string& parent) {
          return control_block_metadata_map.find(parent) ==
                 control_block_metadata_map.end();
        });
    if (unknown_parent != parents.end()) {
      Logger::getInstance().debug("The '" + name + "' control block is " +
                                  "pointed to by unknown control block '" +
                                  *unknown_parent + "'.");
      throw CbxpJsonValueError();
    }
    for (const auto& [field_name, field] : control_block_metadata.getMap()) {
      if (!field.repeated) {
        continue;
      }
      const std::string count = to_lower(field.count);
      const bool count_exists = std::any_of(
          control_block_metadata.getMap().begin(),
          control_block_metadata.getMap().end(),
          [&](const auto& entry) { return to_lower(entry.first) == count; });
      if (!count_exists) {
        Logger::getInstance().debug(
            "The repeated field '" + field_name + "' of the '" + name +
            "' control block has an unknown count field '" + field.count +
            "'.");
        throw CbxpJsonValueError();
      }
    }
  }
}

std::string ControlBlockExplorer::mapToString(
    const std::unordered_map<std::string, ControlBlockMetadata>& map) {
  std::string map_as_string = "";
  if (map.empty()) {
    return map_as_string;
  }
  map_as_string    = "[";

  bool first_entry = true;
  for (const auto& [key, value] : map) {
    if (!first_entry) {
      map_as_string += ", ";
    } else {
      first_entry = false;
    }
    map_as_string += key;
  }

  map_as_string += "]";
  return map_as_string;
}

const std::unordered_map<std::string, ControlBlockMetadata>&
ControlBlockExplorer::getControlBlockMetadata() {
  nlohmann::json_schema::json_validator cbxp_schema_validator;
  cbxp_schema_validator.set_root_schema(
      nlohmann::json::parse(CBXP_SCHEMA_JSON));

  // Magic static: initialized on first call, after main() and the logger are
  // ready, so any parse/construction errors are visible in debug output.
  static std::unordered_map<std::string, ControlBlockMetadata>
      control_block_metadata_map = [&]() {
        std::unordered_map<std::string, ControlBlockMetadata> map;
        try {
          map = {
              { "psa", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(PSA_JSON)) },
              { "cvt", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(CVT_JSON)) },
              {"ecvt", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(ECVT_JSON))},
              {"asvt", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(ASVT_JSON))},
              {"ascb", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(ASCB_JSON))},
              {"assb", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(ASSB_JSON))},
              {"oucb", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(OUCB_JSON))},
              {"ldax", ControlBlockMetadata(cbxp_schema_validator,
               nlohmann::json::parse(LDAX_JSON))},
          };
        } catch (const std::exception& e) {
          Logger::getInstance().debug(
              "Initialization of JSON mappings failed: " +
              std::string(e.what()));
          return map;
        }

        // Load custom control blocks
        const char* p_cbxp_path_env = std::getenv("CBXPPATH");
        if (p_cbxp_path_env == nullptr) {
          return map;
        }
        std::string env_p(p_cbxp_path_env);
        if (env_p.empty()) {
          return map;
        }
        // CBXPPATH is a colon separated list of directories. Custom mappings
        // overwrite any control block of the same name that was already loaded.
        // Directories are loaded last to first so that earlier directories take
        // precedence, as with PATH.
        const std::vector<std::string> paths =
            ControlBlockExplorer::splitCbxpPath(env_p);
        for (auto it = paths.rbegin(); it != paths.rend(); ++it) {
          const std::string& path = *it;
          std::unordered_map<std::string, ControlBlockMetadata>
              custom_control_block_metadata_map =
                  ControlBlockExplorer::loadCustomControlBlockMetadata(
                      cbxp_schema_validator, path);
          if (!custom_control_block_metadata_map.empty()) {
            Logger::getInstance().debug(
                "Added the following custom control blocks from path '" + path +
                "': " +
                ControlBlockExplorer::mapToString(
                    custom_control_block_metadata_map));
            for (auto& [name, control_block_metadata] :
                 custom_control_block_metadata_map) {
              map.insert_or_assign(name, std::move(control_block_metadata));
            }
          }
        }
        ControlBlockExplorer::validateControlBlockReferences(map);
        return map;
      }();

  return control_block_metadata_map;
}

std::vector<std::string> ControlBlockExplorer::createOptionsList(
    const std::string& comma_separated_string) {
  if (comma_separated_string == "") {
    return {};
  }

  std::vector<std::string> options_list = {};

  Logger::getInstance().debug(
      "Creating options list from the provided comma-separated list string: " +
      comma_separated_string);

  const std::string del = ",";
  std::string entry;
  size_t index = 0;

  auto pos     = comma_separated_string.find(del);

  while (pos != std::string::npos) {
    entry = comma_separated_string.substr(index, pos);
    options_list.push_back(entry);
    index += pos + 1;
    pos = comma_separated_string.substr(index, std::string::npos).find(del);
  }
  entry = comma_separated_string.substr(index, pos);
  options_list.push_back(entry);
  Logger::getInstance().debug("Options list created");

  return options_list;
}

void ControlBlockExplorer::extractControlBlock(
    const std::string& control_block_name, const std::string& includes_string,
    const std::string& filters_string) {
  cbxp_options_ = {ControlBlockExplorer::createOptionsList(includes_string),
                   ControlBlockExplorer::createOptionsList(filters_string)};
  skip_buffer_length_check_ = true;

  control_block_operation_  = "Extract";

  ControlBlockExplorer::processControlBlock(control_block_name);

  return;
}

void ControlBlockExplorer::formatControlBlock(
    const std::string& control_block_name, const void* p_data,
    const size_t data_length) {
  if (p_data == nullptr) {
    // C/C++ callers who invoke this directly could pass null pointer(s) in
    // which should halt processing
    p_result_->return_code = Error::NullDataPtr;
    return;
  }
  p_control_block_           = p_data;
  control_block_data_length_ = data_length;

  control_block_operation_   = "Format";

  ControlBlockExplorer::processControlBlock(control_block_name);

  return;
}

void ControlBlockExplorer::processControlBlock(
    const std::string& control_block_name) {
  Logger::getInstance().debug(control_block_operation_ + "ing '" +
                              control_block_name + "' control block data...");

  nlohmann::json control_block_json = {};

  try {
    const auto& control_block_metadata_map =
        ControlBlockExplorer::getControlBlockMetadata();
    if (control_block_metadata_map.empty()) {
      // We would only have this if incompatible control blocks overwrote our
      // core control blocks
      throw CbxpJsonValueError();
    }
    if (control_block_metadata_map.find(control_block_name) !=
        control_block_metadata_map.end()) {
      TraversalEngine engine(control_block_metadata_map,
                             skip_buffer_length_check_);
      control_block_json =
          engine.run(control_block_name, cbxp_options_, p_control_block_,
                     control_block_data_length_);
    } else {
      throw ControlBlockError();
    }
  } catch (const CBXPError& e) {
    p_result_->return_code = e.getErrorCode();
    return;
  }

  std::string control_block_json_string = control_block_json.dump(
      -1, ' ', false, nlohmann::json::error_handler_t::replace);

  Logger::getInstance().debug(control_block_operation_ + "ed '" +
                              control_block_name + "' control block data");

  Logger::getInstance().debug("Control Block JSON: " +
                              control_block_json_string);

  p_result_->result_json_length = control_block_json_string.length();
  p_result_->result_json        = new char[p_result_->result_json_length + 1];
  Logger::getInstance().debugAllocate(p_result_->result_json, 64,
                                      p_result_->result_json_length + 1);

  std::memcpy(p_result_->result_json, control_block_json_string.c_str(),
              p_result_->result_json_length);

  p_result_->result_json[p_result_->result_json_length] = 0;

  return;
}

}  // namespace CBXP
