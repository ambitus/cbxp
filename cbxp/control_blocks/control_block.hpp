#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "cbxp_types.hpp"
#include "control_blocks/control_block_metadata.hpp"
#include "traversal/filter_set.hpp"
#include "traversal/include_resolver.hpp"
#include "traversal/traversal_context.hpp"

namespace CBXP {

// Result returned by ControlBlock::parse().
struct NodeParseResult {
  // The parsed JSON for this node, or null if the eyecatcher mismatched.
  nlohmann::json json;
  // True when this node's own filter matched (or there were no filters).
  // False when the filter rejected the node.
  bool filter_passed;
  // Included child control block name -> true if that child has filters.
  // Only populated when the node's own filters passed.
  std::unordered_map<std::string, bool> child_filtered;
};

// Parses one control block at a known address; included pointer targets are
// queued on ctx.queue as hex placeholders.  Never modifies ctx.visited.
class ControlBlock {
 public:
  ControlBlock(TraversalContext& ctx, const cbxp_options_t& options,
               const std::string& control_block_name, const void* p_address,
               size_t buffer_length = 0);

  NodeParseResult parse();

 private:
  TraversalContext& ctx_;
  const ControlBlockMetadata& control_block_metadata_;
  const void* p_address_;
  size_t buffer_length_;
  std::unordered_map<std::string, cbxp_options_t> child_options_;
  FilterSet filter_set_;
  // Children discovered while parsing fields; enqueued only if this node's
  // own filters pass.
  std::vector<PendingNode> pending_children_;

  bool eyecatcherMatches() const;
  void checkDataLength(ptrdiff_t offset) const;
  ptrdiff_t getReadableLength() const;

  // Reads one field and returns its JSON; included pointer targets are queued
  // on ctx_.queue and returned as raw pointer hex placeholders.
  nlohmann::json fieldToJson(const control_block_field_t& field,
                             ptrdiff_t extra_offset = 0);

  // Push pending_children_ onto ctx_.queue (skipping already-visited ones).
  void enqueuePendingChildren();

  // Builds the JSON for this node's fields.
  nlohmann::json parseFields();
};

}  // namespace CBXP

