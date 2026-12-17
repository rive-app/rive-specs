#ifndef _RIVE_CLI_PLAYER_SEMANTICS_TREE_HPP_
#define _RIVE_CLI_PLAYER_SEMANTICS_TREE_HPP_

#include "rive/animation/semantic_listener_group.hpp"
#include "rive/math/aabb.hpp"
#include "rive/semantic/semantic_snapshot.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rive
{
class StateMachineInstance;
}

namespace rive
{
namespace cli
{
struct SemanticsTreeNode
{
  uint32_t id = 0;
  int32_t parentId = -1;
  uint32_t role = 0;
  uint32_t stateFlags = 0;
  uint32_t traitFlags = 0;
  uint32_t headingLevel = 0;
  std::string label;
  std::string value;
  std::string hint;
  rive::AABB bounds;
  std::vector<uint32_t> children;
};

// The tree a platform would hold: the runtime hands out incremental diffs
// (the first one carries the whole tree as additions), and this folds them
// the same way the Flutter runtime's tree model does. Shared with the
// on-device player, so it depends on the runtime alone; the JSON form lives
// in the CLI (semantics_json.hpp), which is where the role names come from.
class SemanticsTree
{
public:
  void apply(const rive::SemanticsDiff& diff);
  const SemanticsTreeNode* node(uint32_t id) const;
  const std::vector<uint32_t>& roots() const { return m_roots; }
  size_t size() const { return m_nodes.size(); }
  // Ids of every node carrying exactly this label, in tree order.
  std::vector<uint32_t> nodesWithLabel(const std::string& label) const;

private:
  // The sibling list a parent id addresses: the roots for -1, the parent's
  // children, or nullptr while the parent is not in the tree yet.
  std::vector<uint32_t>* listFor(int32_t parentId);
  void detach(uint32_t id);
  void attach(uint32_t id, int32_t parentId, uint32_t siblingIndex);
  void removeSubtree(uint32_t id);
  void collectWithLabel(
      uint32_t id,
      const std::string& label,
      std::vector<uint32_t>& out) const;

  std::unordered_map<uint32_t, SemanticsTreeNode> m_nodes;
  std::vector<uint32_t> m_roots;
};

// Folds everything the state machine's semantic manager has produced since
// the last call into `tree`. Semantics must have been enabled on the machine
// before its first advance.
void drainSemantics(rive::StateMachineInstance& machine, SemanticsTree& tree);

// "tap", "increase" or "decrease".
bool parseSemanticActionType(
    const std::string& text,
    rive::SemanticActionType& out);

// Refreshes `tree`, then finds the one node labelled `label`. False with
// `error` set when the label names no node or more than one.
bool findSemanticTarget(
    rive::StateMachineInstance& machine,
    SemanticsTree& tree,
    const std::string& label,
    uint32_t& node,
    std::string& error);

// Refreshes `tree`, then queues `action` on the one node labelled `label`.
// The caller advances the machine afterwards; a queued action runs on the
// next frame. Returns false with `error` set when the label names no node
// or more than one.
bool queueSemanticAction(
    rive::StateMachineInstance& machine,
    SemanticsTree& tree,
    rive::SemanticActionType action,
    const std::string& label,
    std::string& error);
} // namespace cli
} // namespace rive

#endif
