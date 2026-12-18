//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/committed_snapshot_cache.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/pipeline_root_state.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/pipeline_document_checkpoint.hpp"
#include "storage/store/storage_session.hpp"

namespace altraw {
namespace {

auto MatchesLabel(const PipelineGraphSnapshot& snapshot, const MaterializedHistoryLabel& label)
    -> bool {
  return snapshot.Head() == label.head_commit_hash &&
         snapshot.Chain() == label.transaction_chain_hash;
}

auto ReadMaterializedLabel(Storage& storage, sl_element_id_t element_id)
    -> std::optional<MaterializedHistoryLabel> {
  auto  session       = storage.OpenSession();
  auto& graph_service = session.CommitGraph();
  return graph_service.GetMaterializedHistoryLabel(element_id);
}

/// The decoded stored state of one image of a batch read: its root, and the checkpoint whose
/// labels equal the materialized head and chain (none: the history replays from the root).
struct DecodedStoredState {
  std::optional<LoadedRootState>            root;
  std::optional<PipelineDocumentCheckpoint> checkpoint;
  std::string                               error;
};

auto DecodeStoredState(sl_element_id_t element_id, const StoredImageEditState* stored,
                       const std::unordered_map<root_id_t, StoredRootPipelineState>& roots)
    -> DecodedStoredState {
  DecodedStoredState decoded;
  try {
    if (stored == nullptr) {
      throw std::runtime_error("PipelineMgmtService: image " + std::to_string(element_id) +
                               " has no edit history root");
    }
    const auto& state = stored->state;
    const auto  root  = roots.find(state.root_id);
    if (root == roots.end()) {
      throw std::runtime_error("PipelineMgmtService: immutable root state is missing for image " +
                               std::to_string(element_id));
    }
    if (root->second.element_id != element_id) {
      throw std::runtime_error("CommitGraphStore: root belongs to a different image");
    }
    if (root->second.serialized_pipeline_state.empty()) {
      throw std::runtime_error("CommitGraphStore: root serialized pipeline state is empty");
    }
    decoded.root = TryDecodeRootState(nlohmann::json::parse(root->second.serialized_pipeline_state),
                                      element_id, state.root_id);
    if (!decoded.root.has_value()) {
      throw std::runtime_error("PipelineMgmtService: immutable root state is invalid for image " +
                               std::to_string(element_id));
    }
    if (!stored->serialized_pipeline_state.empty()) {
      auto checkpoint =
          TryDecodeCheckpoint(nlohmann::json::parse(stored->serialized_pipeline_state));
      if (checkpoint.has_value() && checkpoint->root_id == state.root_id &&
          checkpoint->head_commit_hash == state.materialized_head_commit_hash &&
          checkpoint->transaction_chain_hash == state.materialized_transaction_chain_hash) {
        decoded.checkpoint = std::move(checkpoint);
      }
    }
  } catch (const std::exception& e) {
    decoded.root.reset();
    decoded.error = e.what();
  }
  return decoded;
}

/// The committed snapshot of one image from its decoded stored state, and its history when the
/// checkpoint does not match.
auto BuildCommittedSnapshot(Storage& storage, sl_element_id_t element_id,
                            const ImageEditState& state, DecodedStoredState& decoded,
                            const CommitGraph* graph)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  auto& root_state = *decoded.root;
  BindSourceDngProfiles(storage, element_id, root_state);
  std::shared_ptr<PipelineDocument> document;
  if (decoded.checkpoint.has_value()) {
    document = BuildDocumentFromCheckpoint(*decoded.checkpoint, root_state);
  } else {
    if (graph == nullptr) {
      throw std::runtime_error("PipelineMgmtService: edit history is missing for image " +
                               std::to_string(element_id));
    }
    std::string replay_error;
    document = BuildDocumentFromRoot(*graph, root_state, state.materialized_head_commit_hash,
                                     &replay_error);
    if (!document) {
      throw std::runtime_error("PipelineMgmtService: committed document replay failed for image " +
                               std::to_string(element_id) + ": " + replay_error);
    }
  }
  ValidateProductDocument(*document, element_id);
  return PipelineGraphSnapshot::Committed(
      std::move(document), element_id, PipelineLineageId::Next(),
      state.materialized_head_commit_hash, state.materialized_transaction_chain_hash);
}

}  // namespace

auto LoadCommittedSnapshotsFromStorage(Storage&                         storage,
                                       std::span<const sl_element_id_t> element_ids)
    -> std::vector<CommittedSnapshotRead> {
  std::vector<CommittedSnapshotRead> reads(element_ids.size());
  for (std::size_t index = 0; index < element_ids.size(); ++index) {
    reads[index].element_id = element_ids[index];
  }
  if (element_ids.empty()) {
    return reads;
  }
  std::vector<sl_element_id_t> unique(element_ids.begin(), element_ids.end());
  std::sort(unique.begin(), unique.end());
  unique.erase(std::unique(unique.begin(), unique.end()), unique.end());

  // The queries, under the database lock.
  std::unordered_map<sl_element_id_t, StoredImageEditState> states;
  std::unordered_map<root_id_t, StoredRootPipelineState>    roots;
  {
    auto  session       = storage.OpenSession();
    auto& graph_service = session.CommitGraph();
    states              = graph_service.ListImageEditStates(unique);
    std::vector<root_id_t> root_ids;
    root_ids.reserve(states.size());
    for (const auto& [element_id, stored] : states) {
      root_ids.push_back(stored.state.root_id);
    }
    roots = graph_service.ListRootSerializedPipelineStates(root_ids);
  }

  // The parse and the decode, after the session.
  std::unordered_map<sl_element_id_t, DecodedStoredState> decoded;
  std::vector<sl_element_id_t>                            replayed;
  for (const auto element_id : unique) {
    const auto stored = states.find(element_id);
    auto&      state  = decoded[element_id] =
        DecodeStoredState(element_id, stored != states.end() ? &stored->second : nullptr, roots);
    if (state.error.empty() && !state.checkpoint.has_value()) {
      replayed.push_back(element_id);
    }
  }
  // The histories of the images without a matching checkpoint, in a second session.
  std::unordered_map<sl_element_id_t, StoredGraphRead> graphs;
  if (!replayed.empty()) {
    std::vector<StoredGraphRead> loaded;
    {
      auto session = storage.OpenSession();
      loaded       = session.CommitGraph().LoadGraphs(replayed);
    }
    for (std::size_t index = 0; index < loaded.size() && index < replayed.size(); ++index) {
      graphs.emplace(replayed[index], std::move(loaded[index]));
    }
  }

  std::unordered_map<sl_element_id_t, CommittedSnapshotRead> built;
  for (const auto element_id : unique) {
    CommittedSnapshotRead read{.element_id = element_id, .snapshot = nullptr, .error = {}};
    auto&                 state = decoded[element_id];
    if (!state.error.empty()) {
      read.error = std::move(state.error);
    } else {
      try {
        const CommitGraph* graph = nullptr;
        if (const auto it = graphs.find(element_id); it != graphs.end()) {
          if (!it->second.error.empty()) {
            throw std::runtime_error(it->second.error);
          }
          graph = it->second.graph.has_value() ? &*it->second.graph : nullptr;
        }
        read.snapshot =
            BuildCommittedSnapshot(storage, element_id, states.at(element_id).state, state, graph);
      } catch (const std::exception& e) {
        read.error = e.what();
      }
    }
    built.emplace(element_id, std::move(read));
  }
  for (auto& read : reads) {
    read = built.at(read.element_id);
  }
  return reads;
}

auto LoadCommittedSnapshotFromStorage(Storage& storage, sl_element_id_t element_id)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  auto reads = LoadCommittedSnapshotsFromStorage(
      storage, std::span<const sl_element_id_t>(&element_id, 1));
  auto& read = reads.front();
  if (!read.snapshot) {
    throw std::runtime_error(read.error);
  }
  return std::move(read.snapshot);
}

CommittedSnapshotCache::CommittedSnapshotCache(std::shared_ptr<Storage> storage,
                                               std::size_t              capacity)
    : storage_(std::move(storage)), stored_order_(capacity) {
  if (!storage_) {
    throw std::invalid_argument("CommittedSnapshotCache: storage is null");
  }
}

auto CommittedSnapshotCache::Acquire(sl_element_id_t element_id, bool editor_holds_image)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  std::shared_ptr<const PipelineGraphSnapshot> stored;
  {
    std::scoped_lock lock(mutex_);
    if (editor_holds_image) {
      if (const auto it = published_.find(element_id); it != published_.end()) {
        return it->second;
      }
    }
    if (const auto it = stored_.find(element_id); it != stored_.end()) {
      stored = it->second;
    }
  }
  return MatchStoredOrLoad(element_id, nullptr, std::move(stored));
}

auto CommittedSnapshotCache::AcquireMany(
    std::span<const sl_element_id_t>             element_ids,
    const std::function<bool(sl_element_id_t)>& editor_holds_image)
    -> std::vector<CommittedSnapshotRead> {
  std::vector<CommittedSnapshotRead> reads(element_ids.size());
  // Read before the cache lock: the predicate takes the lock of its owner.
  std::vector<char> held(element_ids.size(), 0);
  for (std::size_t index = 0; index < element_ids.size(); ++index) {
    reads[index].element_id = element_ids[index];
    held[index] = editor_holds_image && editor_holds_image(element_ids[index]) ? 1 : 0;
  }
  // The images without an editor publication, with the stored entry of each.
  std::vector<std::size_t>                                                          pending;
  std::unordered_map<sl_element_id_t, std::shared_ptr<const PipelineGraphSnapshot>> stored;
  {
    std::scoped_lock lock(mutex_);
    for (std::size_t index = 0; index < element_ids.size(); ++index) {
      const auto element_id = element_ids[index];
      if (held[index] != 0) {
        if (const auto it = published_.find(element_id); it != published_.end()) {
          reads[index].snapshot = it->second;
          continue;
        }
      }
      if (const auto it = stored_.find(element_id); it != stored_.end()) {
        stored.emplace(element_id, it->second);
      }
      pending.push_back(index);
    }
  }
  if (pending.empty()) {
    return reads;
  }

  // A stored entry serves while its labels equal the materialized labels: one query for all.
  std::unordered_map<sl_element_id_t, MaterializedHistoryLabel> labels;
  if (!stored.empty()) {
    std::vector<sl_element_id_t> stored_ids;
    stored_ids.reserve(stored.size());
    for (const auto& [element_id, snapshot] : stored) {
      stored_ids.push_back(element_id);
    }
    auto session = storage_->OpenSession();
    labels       = session.CommitGraph().ListMaterializedHistoryLabels(stored_ids);
  }
  std::vector<sl_element_id_t>        to_load;
  std::unordered_set<sl_element_id_t> loading;
  std::vector<std::size_t>            unresolved;
  for (const auto index : pending) {
    const auto element_id = element_ids[index];
    const auto entry      = stored.find(element_id);
    const auto label      = labels.find(element_id);
    if (entry != stored.end() && label != labels.end() &&
        MatchesLabel(*entry->second, label->second)) {
      reads[index].snapshot = entry->second;
      std::scoped_lock lock(mutex_);
      stored_order_.AccessElement(element_id);
      continue;
    }
    unresolved.push_back(index);
    if (loading.insert(element_id).second) {
      to_load.push_back(element_id);
    }
  }
  if (to_load.empty()) {
    return reads;
  }

  auto loaded = LoadCommittedSnapshotsFromStorage(*storage_, to_load);
  std::unordered_map<sl_element_id_t, CommittedSnapshotRead*> by_id;
  {
    std::scoped_lock lock(mutex_);
    for (auto& read : loaded) {
      by_id.emplace(read.element_id, &read);
      if (read.snapshot) {
        ++storage_load_count_;
        StoreLocked(read.snapshot);
      }
    }
  }
  for (const auto index : unresolved) {
    reads[index] = *by_id.at(element_ids[index]);
  }
  return reads;
}

auto CommittedSnapshotCache::ListCommittedLabels(
    std::span<const sl_element_id_t>             element_ids,
    const std::function<bool(sl_element_id_t)>& editor_holds_image)
    -> std::vector<std::optional<CommittedHistoryLabel>> {
  std::vector<std::optional<CommittedHistoryLabel>> labels(element_ids.size());
  // Read before the cache lock: the predicate takes the lock of its owner.
  std::vector<char> held(element_ids.size(), 0);
  for (std::size_t index = 0; index < element_ids.size(); ++index) {
    held[index] = editor_holds_image && editor_holds_image(element_ids[index]) ? 1 : 0;
  }
  // The rule of AcquireMany: an editor publication serves without storage; every other image
  // has the snapshot of its materialized state.
  std::vector<std::size_t> stored;
  {
    std::scoped_lock lock(mutex_);
    for (std::size_t index = 0; index < element_ids.size(); ++index) {
      if (held[index] != 0) {
        if (const auto it = published_.find(element_ids[index]); it != published_.end()) {
          labels[index] = CommittedHistoryLabel{.head = it->second->Head(),
                                                .chain = it->second->Chain()};
          continue;
        }
      }
      stored.push_back(index);
    }
  }
  if (stored.empty()) {
    return labels;
  }
  std::vector<sl_element_id_t> stored_ids;
  stored_ids.reserve(stored.size());
  for (const auto index : stored) {
    stored_ids.push_back(element_ids[index]);
  }
  std::unordered_map<sl_element_id_t, MaterializedHistoryLabel> materialized;
  {
    auto session = storage_->OpenSession();
    materialized = session.CommitGraph().ListMaterializedHistoryLabels(stored_ids);
  }
  for (const auto index : stored) {
    if (const auto it = materialized.find(element_ids[index]); it != materialized.end()) {
      labels[index] = CommittedHistoryLabel{.head  = it->second.head_commit_hash,
                                            .chain = it->second.transaction_chain_hash};
    }
  }
  return labels;
}

auto CommittedSnapshotCache::AcquireMaterialized(sl_element_id_t element_id)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  std::shared_ptr<const PipelineGraphSnapshot> published;
  std::shared_ptr<const PipelineGraphSnapshot> stored;
  {
    std::scoped_lock lock(mutex_);
    if (const auto it = published_.find(element_id); it != published_.end()) {
      published = it->second;
    }
    if (const auto it = stored_.find(element_id); it != stored_.end()) {
      stored = it->second;
    }
  }
  return MatchStoredOrLoad(element_id, std::move(published), std::move(stored));
}

auto CommittedSnapshotCache::MatchStoredOrLoad(sl_element_id_t                              element_id,
                                               std::shared_ptr<const PipelineGraphSnapshot> published,
                                               std::shared_ptr<const PipelineGraphSnapshot> stored)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  if (published || stored) {
    const auto label = ReadMaterializedLabel(*storage_, element_id);
    if (label.has_value()) {
      if (published && MatchesLabel(*published, *label)) {
        return published;
      }
      if (stored && MatchesLabel(*stored, *label)) {
        std::scoped_lock lock(mutex_);
        stored_order_.AccessElement(element_id);
        return stored;
      }
    }
  }

  auto             loaded = LoadCommittedSnapshotFromStorage(*storage_, element_id);
  std::scoped_lock lock(mutex_);
  ++storage_load_count_;
  StoreLocked(loaded);
  return loaded;
}

void CommittedSnapshotCache::Publish(std::shared_ptr<const PipelineGraphSnapshot> snapshot,
                                     bool editor_holds_image) {
  if (!snapshot || !snapshot->IsCommitted()) {
    throw std::invalid_argument(
        "CommittedSnapshotCache: only committed snapshots can be published");
  }
  std::scoped_lock lock(mutex_);
  if (editor_holds_image) {
    published_[snapshot->ElementId()] = std::move(snapshot);
    return;
  }
  StoreLocked(std::move(snapshot));
}

auto CommittedSnapshotCache::EndEditorPublication(sl_element_id_t element_id)
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  std::scoped_lock lock(mutex_);
  const auto       it = published_.find(element_id);
  if (it == published_.end()) {
    return nullptr;
  }
  auto snapshot = std::move(it->second);
  published_.erase(it);
  StoreLocked(snapshot);
  return snapshot;
}

auto CommittedSnapshotCache::EditorPublished(sl_element_id_t element_id) const
    -> std::shared_ptr<const PipelineGraphSnapshot> {
  std::scoped_lock lock(mutex_);
  const auto       it = published_.find(element_id);
  return it == published_.end() ? nullptr : it->second;
}

void CommittedSnapshotCache::Forget(sl_element_id_t element_id) {
  std::scoped_lock lock(mutex_);
  published_.erase(element_id);
  stored_.erase(element_id);
  stored_order_.RemoveRecord(element_id);
}

auto CommittedSnapshotCache::StorageLoadCount() const -> std::size_t {
  std::scoped_lock lock(mutex_);
  return storage_load_count_;
}

void CommittedSnapshotCache::StoreLocked(std::shared_ptr<const PipelineGraphSnapshot> snapshot) {
  const auto element_id = snapshot->ElementId();
  const auto evicted    = stored_order_.RecordAccess_WithEvict(element_id, element_id);
  if (evicted.has_value()) {
    stored_.erase(*evicted);
  }
  stored_[element_id] = std::move(snapshot);
}

}  // namespace altraw
