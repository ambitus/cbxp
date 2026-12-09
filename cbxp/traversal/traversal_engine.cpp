#include "traversal/traversal_engine.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "control_block_error.hpp"
#include "control_blocks/control_block.hpp"
#include "control_blocks/control_block_field_formatter.hpp"
#include "traversal/include_resolver.hpp"
#include "util/address_util.hpp"
#include "util/logger.hpp"

namespace CBXP {

TraversalEngine::TraversalEngine(
    const std::unordered_map<std::string, ControlBlockMetadata>&
        control_block_metadata_map,
    bool skip_buffer_length_check)
    : ctx_{control_block_metadata_map,
           skip_buffer_length_check,
           {},
           {},
           {},
           {}} {}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------

nlohmann::json TraversalEngine::run(const std::string& control_block_name,
                                    const cbxp_options_t& options,
                                    const void* p_address,
                                    size_t buffer_length) {
  const ControlBlockMetadata& control_block_metadata =
      ctx_.control_block_metadata_map.at(control_block_name);
  // Validate include/filter options against the root block before reading
  // storage.
  const ControlBlock validator(ctx_, options, control_block_name,
                               /*address=*/nullptr, buffer_length);
  Logger::getInstance().debug(
      "Traversing '" + control_block_name + "' (" +
      (p_address == nullptr ? "extract" : "format") +
      "): " + std::to_string(options.include_patterns.size()) +
      " include pattern(s), " + std::to_string(options.filters.size()) +
      " filter(s)");

  // Extract only (address == nullptr): child nodes skip this check because
  // their parent already passed it.
  if (p_address == nullptr) {
    TraversalEngine::checkReachability(control_block_metadata,
                                       !options.filters.empty());
  }

  // Resolve the set of root addresses for this traversal.
  std::vector<const void*> roots;
  if (p_address != nullptr) {
    roots = {p_address};
  } else {
    roots = TraversalEngine::findRootAddresses(control_block_metadata);
    // Deduplicate (e.g. ECVT is pointed to by both CVT and PSA).
    std::vector<const void*> unique_roots;
    for (const void* p : roots) {
      if (std::find(unique_roots.begin(), unique_roots.end(), p) ==
          unique_roots.end()) {
        unique_roots.push_back(p);
      }
    }
    if (unique_roots.size() != roots.size()) {
      Logger::getInstance().debug(
          "Dropped " + std::to_string(roots.size() - unique_roots.size()) +
          " duplicate root address(es) for '" + control_block_name + "'");
    }
    roots = std::move(unique_roots);
  }

  if (roots.empty()) {
    Logger::getInstance().debug("No pointers found for '" + control_block_name +
                                "' control block.");
    return {};
  }
  Logger::getInstance().debug("Found " + std::to_string(roots.size()) +
                              " root address(es) for '" + control_block_name +
                              "'");

  // Seed the queue with the roots; is_root=true makes traverse() apply the
  // full reachability check (incl. the no-filter guard) to them only.
  for (const void* p_root_addr : roots) {
    const VisitKey visit_key = p_root_addr;
    // try_emplace is a no-op when the key already exists, so this
    // atomically checks-and-inserts the in-progress sentinel.
    if (ctx_.visited.try_emplace(visit_key, false).second) {
      ctx_.control_block_names[visit_key] = control_block_name;
      ctx_.first_options[visit_key]       = options;
      ctx_.queue.push(
          {p_root_addr, control_block_name, options, /*is_root=*/true,
           std::make_shared<ControlBlock>(ctx_, options, control_block_name,
                                          p_root_addr, buffer_length)});
    } else {
      Logger::getInstance().debug(
          "Root '" + control_block_name + "' at address " +
          addressToString(p_root_addr) + " already queued, skipping");
    }
  }

  // Process the queue until empty - this is the BFS loop.
  TraversalEngine::traverse(/*fail_on_unreadable_root=*/p_address != nullptr);

  // Resolve placeholder hex strings to real child JSON.  A root is omitted
  // when it (or a filtered descendant) was rejected.  Returns true and fills
  // `resolved_root_json` with the root's fully stitched JSON, or returns false
  // if the root is omitted from the output.
  auto resolve_root = [&](const void* p_root_addr,
                          nlohmann::json& resolved_root_json) {
    const VisitKey root_key                = p_root_addr;
    const nlohmann::json& parsed_root_json = ctx_.visited.at(root_key);
    if (parsed_root_json.is_null() || parsed_root_json.is_boolean()) {
      Logger::getInstance().debug(
          "Root '" + control_block_name + "' at address " +
          addressToString(p_root_addr) +
          " omitted: unreachable or rejected by filters");
      return false;
    }
    resolved_root_json = parsed_root_json;
    VisitKeySet expanded_nodes;
    const VisitKeyMap node_owners = TraversalEngine::computeOwners(root_key);
    const bool root_accepted      = TraversalEngine::resolvePlaceholders(
        resolved_root_json, root_key, expanded_nodes, node_owners);
    Logger::getInstance().debug("Root '" + control_block_name +
                                "' at address " + addressToString(p_root_addr) +
                                (root_accepted
                                     ? " included in output"
                                     : " omitted: rejected by child filters"));
    return root_accepted;
  };

  // A single root yields its object (null if rejected); multiple roots yield
  // an array of the roots that were not rejected.
  nlohmann::json output;
  if (roots.size() == 1) {
    nlohmann::json resolved;
    if (resolve_root(roots[0], resolved)) {
      output = std::move(resolved);
    }
  } else {
    output = nlohmann::json::array();
    for (const void* p_root_addr : roots) {
      nlohmann::json resolved;
      if (resolve_root(p_root_addr, resolved)) {
        output.push_back(std::move(resolved));
      }
    }
  }

  return output;
}

// ---------------------------------------------------------------------------
// Private
// ---------------------------------------------------------------------------

void TraversalEngine::checkReachability(
    const ControlBlockMetadata& control_block_metadata, bool has_filters) {
  const storage_attributes_t& attr =
      control_block_metadata.getStorageAttributes();
  if (attr.key != 8 && attr.is_protected &&
      control_block_metadata.getName() != "psa") {
    Logger::getInstance().debug(
        "The '" + control_block_metadata.getName() +
        "' control block is key '" + std::to_string(attr.key) +
        "' and fetch protected, so cbxp cannot access it.");
    throw CbxpBlockUnreachableError();
  }
  if (!attr.is_common && !has_filters) {
    Logger::getInstance().debug(
        "The '" + control_block_metadata.getName() +
        "' control block is not in common storage and there are no filters "
        "enabled, so cbxp cannot guarantee accuracy.");
    throw CbxpBlockUnreachableError();
  }
}

std::vector<const void*> TraversalEngine::findRootAddresses(
    const ControlBlockMetadata& control_block_metadata) const {
  std::vector<const void*> result;
  const std::vector<std::string>& pointed_to_by =
      control_block_metadata.getPointedToBy();

  if (pointed_to_by.empty()) {
    return {control_block_metadata.getFixedAddress()};
  }

  for (const auto& parent_name : pointed_to_by) {
    const ControlBlockMetadata& parent_control_block_metadata =
        ctx_.control_block_metadata_map.at(parent_name);
    // Find the field in parent that points to control_block_metadata. A parent
    // listed in pointedToBy with no such field cannot lead us to the block.
    const control_block_field_t* p_pointer_field =
        parent_control_block_metadata.findPointerFieldTo(
            control_block_metadata.getName());
    if (p_pointer_field == nullptr) {
      Logger::getInstance().debug(
          "The '" + control_block_metadata.getName() +
          "' control block is pointed to by '" + parent_name + "', but '" +
          parent_name +
          "' has no field that points to it, so it is unreachable.");
      throw CbxpBlockUnreachableError();
    }

    const std::vector<const void*> parent_addrs =
        TraversalEngine::findRootAddresses(parent_control_block_metadata);

    for (const void* p_parent_addr : parent_addrs) {
      const size_t count = parent_control_block_metadata.getRepeatCount(
          *p_pointer_field, p_parent_addr);
      for (size_t i = 0; i < count; ++i) {
        const char* p_entry = static_cast<const char*>(p_parent_addr) +
                              p_pointer_field->offset +
                              i * p_pointer_field->length;
        if (ControlBlockMetadata::isEntryIgnored(*p_pointer_field, p_entry)) {
          Logger::getInstance().debug("Skipping '" +
                                      control_block_metadata.getName() +
                                      "' entry at index " + std::to_string(i) +
                                      " - ignoreMask bit set");
          continue;
        }
        const void* p_resolved = ControlBlockFieldFormatter::pointer(
            p_entry, p_pointer_field->length);
        Logger::getInstance().debug(
            "Resolved '" + control_block_metadata.getName() +
            "' pointer to address " + addressToString(p_resolved));
        result.push_back(p_resolved);
      }
    }
  }

  return result;
}

void TraversalEngine::traverse(bool fail_on_unreadable_root) {
  size_t processed = 0;
  while (!ctx_.queue.empty()) {
    PendingNode node = ctx_.queue.front();
    ctx_.queue.pop();
    ++processed;
    Logger::getInstance().debug(
        "Processing " + std::string(node.is_root ? "root" : "child") + " '" +
        node.control_block_name + "' at address " +
        addressToString(node.p_address) + " (" +
        std::to_string(ctx_.queue.size()) + " still queued)");

    const ControlBlockMetadata& control_block_metadata =
        ctx_.control_block_metadata_map.at(node.control_block_name);

    // Roots get the full reachability check (incl. refusing non-common storage
    // without filters); children only need the key/fetch-protection gate.
    const VisitKey visit_key = node.p_address;

    // Only CbxpBlockUnreachableError is handled per node (recorded as null, so
    // the placeholder stays raw hex); other CBXPErrors propagate out of run().
    //
    // reading_storage is set once the guard page and reachability checks pass,
    // so an unreachable error after that point means the storage itself could
    // not be read.
    bool reading_storage = false;
    try {
      if (isGuardPageAddress(node.p_address)) {
        Logger::getInstance().debug("Skipping '" + node.control_block_name +
                                    "' - address falls in Guard page range " +
                                    kGuardPageRange);
        throw CbxpBlockUnreachableError();
      }
      if (node.is_root) {
        TraversalEngine::checkReachability(control_block_metadata,
                                           !node.options.filters.empty());
      } else {
        TraversalEngine::checkReachability(control_block_metadata,
                                           /*has_filters=*/true);
      }

      reading_storage = true;

      // Fields with negative offsets (e.g. the CVT prefix) live before the
      // control block address, so the dump starts at the lowest offset.
      const ptrdiff_t dump_start = control_block_metadata.getMinOffset();
      const ptrdiff_t dump_end =
          control_block_metadata.getName() == "psa"
              ? (control_block_metadata.getMaxOffset() - 8) / 2
              : control_block_metadata.getMaxOffset();
      Logger::getInstance().debug(
          node.control_block_name + " hex dump: address=" +
          [&]() {
            std::ostringstream oss;
            oss << node.p_address;
            return oss.str();
          }() +
          " length=" + std::to_string(dump_end - dump_start) +
          (dump_start < 0
               ? " (starts at offset " + std::to_string(dump_start) + ")"
               : ""));
      Logger::getInstance().hexDump(
          reinterpret_cast<const char*>(node.p_address) + dump_start,
          static_cast<int>(dump_end - dump_start),
          control_block_metadata.getName() == "psa", dump_start);

      // Root nodes arrive with the node run() built while validating the
      // options; children are built here.
      std::shared_ptr<ControlBlock> control_block = node.prepared;
      if (!control_block) {
        control_block = std::make_shared<ControlBlock>(
            ctx_, node.options, node.control_block_name, node.p_address,
            0 /* buffer_length: 0 = live memory */);
      }
      NodeParseResult result = control_block->parse();

      if (result.json.is_null()) {
        ctx_.visited[visit_key] = nullptr;
      } else if (!result.filter_passed) {
        // Remember that this node was rejected by a filter so that its
        // parent can tell this apart from an inaccessible node.
        Logger::getInstance().debug(
            "Rejected '" + node.control_block_name + "' at address " +
            addressToString(node.p_address) + ": did not pass its filters");
        ctx_.visited[visit_key] = nullptr;
        ctx_.filter_rejected.insert(visit_key);
      } else {
        ctx_.visited[visit_key]        = result.json;
        ctx_.child_filtered[visit_key] = std::move(result.child_filtered);
        Logger::getInstance().debug(
            "Parsed '" + node.control_block_name + "' at address " +
            addressToString(node.p_address) + ": " +
            std::to_string(result.json.size()) + " JSON key(s)");
      }
    } catch (const CbxpBlockUnreachableError& e) {
      if (fail_on_unreadable_root && node.is_root && reading_storage) {
        Logger::getInstance().debug(
            "Root '" + node.control_block_name + "' at address " +
            addressToString(node.p_address) +
            " could not be read - failing instead of returning null");
        throw;
      }
      Logger::getInstance().debug(
          "Skipping '" + node.control_block_name + "' at address " +
          addressToString(node.p_address) + " - error code " +
          std::to_string(e.getErrorCode()));
      ctx_.visited[visit_key] = nullptr;
    }
  }
  Logger::getInstance().debug(
      "Traversal complete: " + std::to_string(processed) +
      " node(s) processed, " + std::to_string(ctx_.filter_rejected.size()) +
      " rejected by filters");
}

namespace {

enum class ChildState { Resolved, Rejected, Unavailable };

const void* hexStringToPointer(const std::string& hex_str,
                               size_t field_length) {
  if (field_length == 8) {
    return reinterpret_cast<const void*>(std::stoull(hex_str, nullptr, 0));
  }
  return reinterpret_cast<const void* __ptr32>(
      static_cast<uint32_t>(std::stoull(hex_str, nullptr, 0)));
}

struct ChildField {
  std::string name;
  size_t length    = 4;
  bool is_repeated = false;
};

// Returns whether JSON `key` of `cb` is a pointer field to an included child,
// matching the field name or its repeated form "<field>s".
bool findChildField(const ControlBlockMetadata& control_block_metadata,
                    const std::string& key,
                    const std::unordered_map<std::string, bool>& child_options,
                    ChildField& out) {
  for (const auto& [fname, fdata] : control_block_metadata.getMap()) {
    std::string lower_fname = fname;
    std::transform(lower_fname.begin(), lower_fname.end(), lower_fname.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    const bool exact_match    = (lower_fname == key);
    const bool repeated_match = (lower_fname + "s" == key) && fdata.repeated;
    if ((exact_match || repeated_match) && !fdata.points_to.empty() &&
        child_options.find(fdata.points_to) != child_options.end()) {
      out = {fdata.points_to, fdata.length, repeated_match};
      return true;
    }
  }
  return false;
}

bool isPtrKey(const std::string& key) {
  return key.size() > 4 && key.substr(key.size() - 4) == "_ptr";
}

}  // namespace

VisitKeyMap TraversalEngine::computeOwners(const VisitKey& root_key) const {
  VisitKeyMap owners;
  owners.emplace(root_key, root_key);
  std::queue<VisitKey> pending;
  pending.push(root_key);

  while (!pending.empty()) {
    const VisitKey node_key = pending.front();
    pending.pop();

    auto node_it = ctx_.visited.find(node_key);
    auto opts_it = ctx_.child_filtered.find(node_key);
    if (node_it == ctx_.visited.end() || opts_it == ctx_.child_filtered.end() ||
        !node_it->second.is_object()) {
      continue;
    }
    const ControlBlockMetadata& control_block_metadata =
        ctx_.control_block_metadata_map.at(
            ctx_.control_block_names.at(node_key));

    auto claim = [&](const nlohmann::json& placeholder, const ChildField& f) {
      if (!placeholder.is_string()) {
        return;
      }
      const VisitKey child_key =
          hexStringToPointer(placeholder.get<std::string>(), f.length);
      if (owners.emplace(child_key, node_key).second) {
        pending.push(child_key);
        Logger::getInstance().debug("Owner of '" + f.name + "' at address " +
                                    addressToString(child_key) + " is '" +
                                    ctx_.control_block_names.at(node_key) +
                                    "' at address " +
                                    addressToString(node_key));
      }
    };

    for (const auto& [key, value] : node_it->second.items()) {
      ChildField field;
      if (isPtrKey(key) || !findChildField(control_block_metadata, key,
                                           opts_it->second, field)) {
        continue;
      }
      if (field.is_repeated && value.is_array()) {
        for (const auto& elem : value) {
          claim(elem, field);
        }
      } else if (!field.is_repeated) {
        claim(value, field);
      }
    }
  }
  return owners;
}

// Stitches child JSON into `json`. Unfiltered children expand once, under their
// shallowest parent: keeps 'asvtenty' entries in place, stays linear on cyclic
// graphs ('**'). Filtered ones resolve first; filters lose a path segment per
// level, so this cannot cycle. Returns false if the node is rejected.
bool TraversalEngine::resolvePlaceholders(nlohmann::json& json,
                                          const VisitKey& node_key,
                                          VisitKeySet& expanded,
                                          const VisitKeyMap& owners) const {
  if (!json.is_object()) {
    return true;
  }

  expanded.insert(node_key);

  const std::string& control_block_name = ctx_.control_block_names.at(node_key);
  const ControlBlockMetadata& control_block_metadata =
      ctx_.control_block_metadata_map.at(control_block_name);
  // Included child name -> whether that child carries filters.
  const auto& child_options = ctx_.child_filtered.at(node_key);
  const std::string node_desc =
      "'" + control_block_name + "' at address " + addressToString(node_key);

  for (auto& [key, value] : json.items()) {
    // Skip the "_ptr" preservation keys.
    if (isPtrKey(key)) {
      continue;
    }

    // Determine whether this key maps to a pointer field with an included
    // child.
    ChildField child_field;
    if (!findChildField(control_block_metadata, key, child_options,
                        child_field)) {
      continue;
    }
    const std::string& child_name = child_field.name;
    const size_t field_length     = child_field.length;
    const bool is_repeated_key    = child_field.is_repeated;

    // Only children that carry filters can reject this node.
    const bool child_filtered = child_options.at(child_name);

    // Look up one child placeholder.  On Resolved, child_json holds the child
    // (for filtered children, with its own filtered descendants stitched in).
    auto resolve_child = [&](const std::string& hex_str,
                             nlohmann::json& child_json) {
      const void* p_child_addr = hexStringToPointer(hex_str, field_length);
      const VisitKey child_key = p_child_addr;

      if (!child_filtered) {
        // Expand only under the owner (shallowest parent); any other
        // reference stays as a pointer placeholder.
        auto leave_as_pointer = [&](const std::string& reason) {
          Logger::getInstance().debug(
              "Leaving '" + child_name + "' at address " +
              addressToString(p_child_addr) + " as a pointer under " +
              node_desc + ": " + reason);
          return ChildState::Unavailable;
        };
        auto owner_it = owners.find(child_key);
        if (owner_it == owners.end() || owner_it->second != node_key) {
          return leave_as_pointer("it is owned by a different parent");
        }
        auto it = ctx_.visited.find(child_key);
        if (it == ctx_.visited.end() || it->second.is_boolean() ||
            it->second.is_null()) {
          return leave_as_pointer("it is unreachable or was never parsed");
        }
        if (expanded.count(child_key) != 0) {
          return leave_as_pointer("it was already expanded");
        }
        child_json = it->second;
        TraversalEngine::resolvePlaceholders(child_json, child_key, expanded,
                                             owners);
        return ChildState::Resolved;
      }

      ChildState state = ChildState::Unavailable;
      if (ctx_.filter_rejected.count(child_key) != 0) {
        state = ChildState::Rejected;
      } else {
        auto it = ctx_.visited.find(child_key);
        if (it != ctx_.visited.end() && !it->second.is_boolean() &&
            !it->second.is_null()) {
          child_json = it->second;
          state = TraversalEngine::resolvePlaceholders(child_json, child_key,
                                                       expanded, owners)
                      ? ChildState::Resolved
                      : ChildState::Rejected;
        }
      }

      const char* p_verdict = state == ChildState::Resolved ? "passed"
                              : state == ChildState::Rejected
                                  ? "was REJECTED by a filter"
                                  : "is unavailable (treated as rejected)";
      Logger::getInstance().debug(
          "Parent " + node_desc + " evaluated filtered child '" + child_name +
          "' at address " + addressToString(p_child_addr) + ": " + p_verdict);
      return state;
    };

    if (!is_repeated_key) {
      if (!value.is_string()) {
        continue;
      }
      nlohmann::json child_json;
      ChildState state = resolve_child(value.get<std::string>(), child_json);
      if (state == ChildState::Resolved) {
        json[key + "_ptr"] = value;
        value              = child_json;
      } else if (child_filtered) {
        Logger::getInstance().debug("Rejecting " + node_desc + ": child via '" +
                                    key + "' did not pass its filters");
        return false;
      }
    } else if (value.is_array()) {
      nlohmann::json kept = nlohmann::json::array();
      size_t rejected     = 0;
      for (auto& elem : value) {
        if (!elem.is_string()) {
          kept.push_back(elem);
          continue;
        }
        nlohmann::json child_json;
        ChildState state = resolve_child(elem.get<std::string>(), child_json);
        if (state == ChildState::Resolved) {
          kept.push_back(child_json);
        } else if (child_filtered) {
          ++rejected;
        } else {
          kept.push_back(elem);
        }
      }
      if (rejected > 0) {
        Logger::getInstance().debug(
            "Parent " + node_desc + " dropped " + std::to_string(rejected) +
            " rejected entr" + (rejected == 1 ? "y" : "ies") + " from '" + key +
            "' (" + std::to_string(kept.size()) + " kept)");
      }
      if (rejected > 0 && kept.empty()) {
        Logger::getInstance().debug("Rejecting " + node_desc +
                                    ": every entry in '" + key +
                                    "' was rejected by child filters");
        return false;
      }
      value = std::move(kept);
    }
  }

  return true;
}

}  // namespace CBXP
