#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "cbxp_types.hpp"
#include "control_blocks/control_block_metadata.hpp"
#include "traversal/traversal_context.hpp"

namespace CBXP {

// Drives the BFS traversal of a control block tree.  Pass address=nullptr to
// extract from live memory, or a caller-supplied address to format.
class TraversalEngine {
 public:
  explicit TraversalEngine(
      const std::unordered_map<std::string, ControlBlockMetadata>&
          control_block_metadata_map,
      bool skip_buffer_length_check);

  // Runs the traversal rooted at `control_block_name`: returns the root object,
  // an array for multiple roots, or null if rejected / no root found.
  nlohmann::json run(const std::string& control_block_name,
                     const cbxp_options_t& options, const void* p_address,
                     size_t buffer_length);

 private:
  TraversalContext ctx_;

  // Resolves the root address(es) of `cb` by walking its pointedToBy chain
  // from a fixed anchor address.
  std::vector<const void*> findRootAddresses(
      const ControlBlockMetadata& control_block_metadata) const;

  // BFS loop: pops each node, parses it and stores its JSON in ctx_.visited;
  // parsing enqueues children, so the queue grows until the graph is visited.
  // A node that cannot be read is recorded as null, except that with
  // `fail_on_unreadable_root` a root whose storage cannot be read throws
  // CbxpBlockUnreachableError.  Used by format, where the single root is the
  // caller's pointer and returning null would hide that it is unreadable.
  void traverse(bool fail_on_unreadable_root);

  // BFS from `root_key` mapping each node to its shallowest parent (its
  // owner); the root maps to itself.
  VisitKeyMap computeOwners(const VisitKey& root_key) const;

  // Replaces pointer placeholders in `json` with child JSON from ctx_.visited;
  // returns false if `node_key` must be rejected by its filters.  `owners` and
  // `expanded` limit each node to one expansion, under its shallowest parent.
  // Rejected entries of a repeated pointer field are dropped; the node is
  // rejected only if every entry was.
  bool resolvePlaceholders(nlohmann::json& json, const VisitKey& node_key,
                           VisitKeySet& expanded,
                           const VisitKeyMap& owners) const;

  // Check storage-attribute reachability for the root control block.
  // Throws CbxpBlockUnreachableError if the block cannot be accessed.
  static void checkReachability(
      const ControlBlockMetadata& control_block_metadata, bool has_filters);
};

}  // namespace CBXP

