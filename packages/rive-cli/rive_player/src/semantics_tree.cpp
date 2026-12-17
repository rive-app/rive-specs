#include "rive_cli/player/semantics_tree.hpp"

#include "rive/animation/state_machine_instance.hpp"
#include "rive/semantic/semantic_manager.hpp"

#include <algorithm>

namespace rive
{
namespace cli
{
namespace
{
void copySemantic(SemanticsTreeNode& node, const rive::SemanticsDiffNode& from)
{
  node.role = from.role;
  node.label = from.label;
  node.value = from.value;
  node.hint = from.hint;
  node.stateFlags = from.stateFlags;
  node.traitFlags = from.traitFlags;
  node.headingLevel = from.headingLevel;
}
} // namespace

void SemanticsTree::apply(const rive::SemanticsDiff& diff)
{
  for (uint32_t id : diff.removed)
  {
    removeSubtree(id);
  }
  for (const rive::SemanticsDiffNode& added : diff.added)
  {
    SemanticsTreeNode& node = m_nodes[added.id];
    node.id = added.id;
    copySemantic(node, added);
    node.bounds = added.bounds();
    detach(added.id);
    attach(added.id, added.parentId, added.siblingIndex);
  }
  for (const rive::SemanticsDiffNode& moved : diff.moved)
  {
    auto found = m_nodes.find(moved.id);
    if (found == m_nodes.end())
    {
      continue;
    }
    found->second.bounds = moved.bounds();
    detach(moved.id);
    attach(moved.id, moved.parentId, moved.siblingIndex);
  }
  for (const rive::SemanticsChildrenUpdate& update : diff.childrenUpdated)
  {
    std::vector<uint32_t> next;
    for (uint32_t childId : update.childIds)
    {
      if (m_nodes.count(childId))
      {
        next.push_back(childId);
      }
    }
    std::vector<uint32_t>* list = listFor(update.parentId);
    if (list == nullptr)
    {
      continue;
    }
    *list = next;
    for (uint32_t childId : next)
    {
      m_nodes[childId].parentId = update.parentId;
    }
  }
  for (const rive::SemanticsDiffNode& updated : diff.updatedSemantic)
  {
    auto found = m_nodes.find(updated.id);
    if (found != m_nodes.end())
    {
      copySemantic(found->second, updated);
    }
  }
  for (const rive::SemanticsBoundsUpdate& updated : diff.updatedGeometry)
  {
    auto found = m_nodes.find(updated.id);
    if (found != m_nodes.end())
    {
      found->second.bounds = updated.bounds();
    }
  }
}

const SemanticsTreeNode* SemanticsTree::node(uint32_t id) const
{
  auto found = m_nodes.find(id);
  return found == m_nodes.end() ? nullptr : &found->second;
}

std::vector<uint32_t>* SemanticsTree::listFor(int32_t parentId)
{
  if (parentId < 0)
  {
    return &m_roots;
  }
  auto parent = m_nodes.find((uint32_t)parentId);
  return parent == m_nodes.end() ? nullptr : &parent->second.children;
}

void SemanticsTree::detach(uint32_t id)
{
  auto found = m_nodes.find(id);
  if (found == m_nodes.end())
  {
    return;
  }
  std::vector<uint32_t>* list = listFor(found->second.parentId);
  if (list != nullptr)
  {
    list->erase(std::remove(list->begin(), list->end(), id), list->end());
  }
}

void SemanticsTree::attach(uint32_t id, int32_t parentId, uint32_t siblingIndex)
{
  auto found = m_nodes.find(id);
  if (found == m_nodes.end())
  {
    return;
  }
  found->second.parentId = parentId;
  std::vector<uint32_t>* list = listFor(parentId);
  if (list == nullptr)
  {
    // The parent arrives later in the same diff; its children update
    // reattaches this node.
    return;
  }
  size_t at = std::min((size_t)siblingIndex, list->size());
  list->insert(list->begin() + at, id);
}

void SemanticsTree::removeSubtree(uint32_t id)
{
  auto found = m_nodes.find(id);
  if (found == m_nodes.end())
  {
    return;
  }
  std::vector<uint32_t> children = found->second.children;
  for (uint32_t childId : children)
  {
    removeSubtree(childId);
  }
  detach(id);
  m_nodes.erase(id);
}

std::vector<uint32_t> SemanticsTree::nodesWithLabel(
    const std::string& label) const
{
  std::vector<uint32_t> out;
  for (uint32_t id : m_roots)
  {
    collectWithLabel(id, label, out);
  }
  return out;
}

void SemanticsTree::collectWithLabel(
    uint32_t id,
    const std::string& label,
    std::vector<uint32_t>& out) const
{
  auto found = m_nodes.find(id);
  if (found == m_nodes.end())
  {
    return;
  }
  if (found->second.label == label)
  {
    out.push_back(id);
  }
  for (uint32_t childId : found->second.children)
  {
    collectWithLabel(childId, label, out);
  }
}

void drainSemantics(rive::StateMachineInstance& machine, SemanticsTree& tree)
{
  rive::SemanticManager* manager = machine.semanticManager();
  if (manager == nullptr)
  {
    return;
  }
  tree.apply(manager->drainDiff());
}

bool parseSemanticActionType(
    const std::string& text,
    rive::SemanticActionType& out)
{
  if (text == "tap")
  {
    out = rive::SemanticActionType::tap;
  }
  else if (text == "increase")
  {
    out = rive::SemanticActionType::increase;
  }
  else if (text == "decrease")
  {
    out = rive::SemanticActionType::decrease;
  }
  else
  {
    return false;
  }
  return true;
}

bool findSemanticTarget(
    rive::StateMachineInstance& machine,
    SemanticsTree& tree,
    const std::string& label,
    uint32_t& node,
    std::string& error)
{
  drainSemantics(machine, tree);
  std::vector<uint32_t> matches = tree.nodesWithLabel(label);
  if (matches.empty())
  {
    error = "no semantic node is labelled \"" + label + "\"";
    return false;
  }
  if (matches.size() > 1)
  {
    error = std::to_string(matches.size()) + " semantic nodes are labelled \"" +
            label + "\"; labels used as targets must be unique";
    return false;
  }
  node = matches[0];
  return true;
}

bool queueSemanticAction(
    rive::StateMachineInstance& machine,
    SemanticsTree& tree,
    rive::SemanticActionType action,
    const std::string& label,
    std::string& error)
{
  uint32_t node = 0;
  if (!findSemanticTarget(machine, tree, label, node, error))
  {
    return false;
  }
  machine.fireSemanticAction(node, action);
  return true;
}
} // namespace cli
} // namespace rive
