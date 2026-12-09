#pragma once

#include <memory>
#include <nlohmann/json.hpp>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "cbxp_types.hpp"
#include "control_blocks/control_block_metadata.hpp"

namespace CBXP {

// A control block is identified by its address alone: one address holds one
// control block.  Its type name is kept in
// TraversalContext::control_block_names.
//
// Result JSON per enqueued address: false = in progress (cycle break),
// null = empty/unreachable, object/array = fully resolved.
using VisitKey    = const void*;
using VisitedMap  = std::unordered_map<VisitKey, nlohmann::json>;
using VisitKeySet = std::unordered_set<VisitKey>;
using VisitKeyMap = std::unordered_map<VisitKey, VisitKey>;

class ControlBlock;

// One item in the BFS work-queue.
struct PendingNode {
  const void* p_address;
  std::string control_block_name;
  cbxp_options_t options;
  // True for nodes seeded by run() (roots), false for children; traverse uses
  // it to decide whether missing filters make the reachability check refuse.
  bool is_root = false;
  // Roots only: the node run() built while validating options, reused by
  // traverse().  Null for children.
  std::shared_ptr<ControlBlock> prepared = nullptr;
};

// All shared, mutable traversal state.  Passed by reference into every
// ControlBlock so nodes never own traversal state themselves.
struct TraversalContext {
  const std::unordered_map<std::string, ControlBlockMetadata>&
      control_block_metadata_map;
  bool skip_buffer_length_check;
  VisitedMap visited;
  // Control block name of every address in `visited`; set when the address is
  // first inserted there.
  std::unordered_map<VisitKey, std::string> control_block_names;
  // Options of the first path to reach each address; later paths to the same
  // address are skipped, so this is only used to log when theirs differ.
  std::unordered_map<VisitKey, cbxp_options_t> first_options;
  std::queue<PendingNode> queue;
  // Nodes rejected by their own filters (visited holds null); lets a parent
  // tell this apart from inaccessible / eyecatcher mismatch.
  VisitKeySet filter_rejected;
  // Included child name -> whether it has filters (can reject its parent);
  // used by TraversalEngine::resolvePlaceholders.
  std::unordered_map<VisitKey, std::unordered_map<std::string, bool>>
      child_filtered;
};

}  // namespace CBXP

