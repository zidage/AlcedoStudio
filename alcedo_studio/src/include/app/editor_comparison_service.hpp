//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "app/editor_comparison_types.hpp"
#include "app/editor_render_intent.hpp"
#include "app/editor_session_ports.hpp"
#include "app/editor_session_request_ids.hpp"
#include "edit/frame_presentation_types.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "type/type.hpp"

/**
 * @file
 * @brief The open editor comparison of the session: captured working values, selected sources,
 *        the documents of the selected pair, and the status of their first frame.
 */
namespace alcedo {

/**
 * @brief Owner of one open editor comparison.
 *
 * A collaborator of EditorSessionService. The session owns command admission, the comparison
 * action restriction (its operation lease), and the routing of renders; this class owns what the
 * comparison shows:
 *
 * - the working-values preview captured once when the comparison opened (kept until close, so
 *   Current and the active Version never change while the comparison is open);
 * - the selected kind and sources;
 * - the documents of the selected pair, which the viewport renders into photo slots A and B
 *   (#1326 step 3), and their pair generation (@ref pair_id);
 * - the status of the pair: Rendering until the first full frame of the pair is presented.
 *
 * Each pair that this class builds gets a new pair id. The session routes one
 * EditorRenderReason::ComparisonSourcesChanged render of a new pair and passes the results of
 * the frames of the pair to @ref HandleFrameResult.
 *
 * It reads history only through IEditorHistoryPort::BuildComparisonInputs. It never writes the
 * working document, history, or a save, and it renders nothing itself.
 *
 * Thread: every member except state() runs on the session owner thread. state() is safe on any
 * thread; it reads the published state under @ref publish_mutex_.
 */
class EditorComparisonService final {
 public:
  struct Dependencies {
    IEditorHistoryPort* history = nullptr;
  };

  /// The open image that the comparison belongs to.
  struct ImageTarget {
    sl_element_id_t          element_id = 0;
    image_id_t               image_id   = 0;
    ImageLoadRequestId       image_load_request{};
    EditorHistoryGuardHandle guard{};
  };

  explicit EditorComparisonService(Dependencies dependencies);

  EditorComparisonService(const EditorComparisonService&)                    = delete;
  auto operator=(const EditorComparisonService&) -> EditorComparisonService& = delete;

  /// True while a comparison is open. Owner thread.
  [[nodiscard]] auto active() const -> bool { return activity_.has_value(); }

  /**
   * @brief Open a comparison of @p target and build its default pair: Root and Current.
   *
   * @param operation_id Session command that opened the comparison.
   * @param captured_current Preview of the working values at entry. Kept until Close.
   * @pre No comparison is open; the caller has settled pending input and holds the image.
   * The comparison stays open when the pair cannot be built; its state is Failed with the real
   * reason, so the user can select other sources, retry, or close. Otherwise the state is
   * Rendering and @ref selected_pair holds the new pair.
   */
  void Open(std::uint64_t operation_id, ImageTarget target,
            std::shared_ptr<const PipelineGraphSnapshot> captured_current, EditorComparisonKind kind);

  /**
   * @brief Select the kind and the sources of the open comparison.
   *
   * Builds a new pair when a source changed; a kind-only change keeps the pair and its status.
   * @return false with @p error set when no comparison is open or the pair is rendering.
   */
  auto SelectSources(EditorComparisonKind kind, const EditorComparisonSource& a,
                     const EditorComparisonSource& b, std::string* error) -> bool;

  /// Build the selected pair again. False with @p error when none is open or one is rendering.
  auto Retry(std::string* error) -> bool;

  /**
   * @brief Close the open comparison and release the captured preview and the pair documents.
   *
   * A frame of the closed comparison that completes later is ignored by @ref HandleFrameResult.
   * @return true when a comparison was open.
   */
  auto Close() -> bool;

  /**
   * @brief Reduce the result of a frame of pair @p pair_id on the owner thread.
   *
   * Ignored unless @p pair_id is the selected pair and the pair is Rendering, so a closed
   * comparison or a replaced selection never changes the status. A presented full frame
   * (@p kind FrameReady, @p frame_role not DetailPatch) makes the state Ready. A failed or
   * cancelled frame makes it Failed with @p message. A detail frame never changes the status.
   * @return True when the published state changed.
   */
  auto HandleFrameResult(std::uint64_t pair_id, EditorRenderResultKind kind, FrameRole frame_role,
                         const std::string& message) -> bool;

  /// The documents of the selected pair (A, B) while Rendering or Ready; null otherwise. Owner
  /// thread.
  [[nodiscard]] auto selected_pair() const -> const EditorComparisonInputPair*;
  /// Pair generation of @ref selected_pair; 0 when none is built. Owner thread.
  [[nodiscard]] auto pair_id() const -> std::uint64_t;
  /// True while the selected pair waits for its first full frame. Owner thread.
  [[nodiscard]] auto rendering() const -> bool;

  /// Published read of the open comparison. Any thread.
  [[nodiscard]] auto state() const -> EditorComparisonState;

 private:
  /// Owner-thread state of the open comparison.
  struct Activity {
    std::uint64_t                                operation_id = 0;
    ImageTarget                                  target{};
    std::shared_ptr<const PipelineGraphSnapshot> captured_current;
    EditorComparisonKind                         kind = EditorComparisonKind::BeforeAfter;
    EditorComparisonSource                       a    = EditorComparisonSource::Root();
    EditorComparisonSource                       b    = EditorComparisonSource::Current();
    EditorComparisonStatus                       status = EditorComparisonStatus::Rendering;
    /// The documents of the selected pair while Rendering or Ready.
    std::optional<EditorComparisonInputPair>     pair;
    /// Generation of @ref pair; 0 while none is built.
    std::uint64_t                                pair_id = 0;
  };

  /// Build the selected pair. Publishes Rendering with a new pair id, or Failed.
  void BuildSelectedPair();
  /// Replace the published state from @ref activity_ with @p status and @p error.
  void Publish(EditorComparisonStatus status, std::string error);

  Dependencies            dependencies_;
  std::optional<Activity> activity_;
  /// Last pair id given out; pair ids never repeat in one session.
  std::uint64_t           last_pair_id_ = 0;

  mutable std::mutex      publish_mutex_;
  EditorComparisonState   published_{};
};

}  // namespace alcedo
