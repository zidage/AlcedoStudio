//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QString>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "edit/graph/develop_color_transform.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"

namespace alcedo::ui {

/**
 * @brief QML-facing owner of the eyedropper tools of the editor (issue #1323, phase EY2 #1458).
 *
 * One tool is armed at a time (@ref activeTool). While a tool is armed it owns the left button of
 * the viewport (@ref ownsLeftButton): a click calls @ref sampleAt with the UV of the point over
 * the photograph. The controller asks the session for the pipeline point sample of the stage of
 * the tool (SampleFunction) and applies the result of that request when it arrives; the tool
 * stays armed, so the user can try more points.
 *
 * Tools:
 * - DevelopWhiteBalance: samples the camera RGB (`DevelopCameraRgb`), solves the RAW white
 *   balance that makes it neutral (DevelopSolveFunction), and emits
 *   @ref developWhiteBalanceSolved. The White Balance section of the RAW Decode page writes it.
 * - GradeHsl (EY5 #1461): samples the HLS input (`GradeHlsInput`) of the Color Grade that holds
 *   the HSL adjustment of the panel (SetGradeHslNodeId) and emits @ref gradeHslHueSampled with
 *   the kernel hue of the sample. The Selective Color section selects the band of its model
 *   with the largest kernel weight at that hue; no document change, no history entry.
 * - GradeWhiteBalance: reserved for EY3; arm() refuses it.
 *
 * A section reports whether its tool can run now (@ref setToolAvailable: visible, editable, no
 * comparison). An armed tool that becomes unavailable disarms. The session controller disarms the
 * tool on a change of photograph, and the Color Grade tool on a change of its node; the workspace
 * disarms it when the crop tool or a mask tool takes the left button.
 *
 * The controller holds no copy of the document: only the armed tool, the node of the HSL
 * adjustment, and the pending point. A result is applied only when the armed tool, the stage,
 * the node, and the point still equal the pending request; otherwise it is dropped (a later
 * click, a disarm, a change of node, or a change of photograph).
 *
 * A sample that is not usable (a channel not finite, a camera RGB channel at or below zero, no
 * solve, an HLS input with no chroma, a render failure) changes nothing: one log line with the
 * tool, the point, and the reason, and @ref sampleRejected. The tool stays armed.
 *
 * Thread: the owner thread (the Qt GUI thread). The sink of the requests may be called on any
 * thread; it posts the result to the owner thread.
 */
class EditorEyedropperController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(int activeTool READ active_tool NOTIFY ActiveToolChanged)
  Q_PROPERTY(bool ownsLeftButton READ owns_left_button NOTIFY ActiveToolChanged)
  /// Bit (1 << Tool) for each tool that can run now.
  Q_PROPERTY(int availableTools READ available_tools NOTIFY AvailableToolsChanged)
  /// A white balance tool of the shown page is available (the shortcut `W`).
  Q_PROPERTY(bool whiteBalanceAvailable READ white_balance_available NOTIFY AvailableToolsChanged)

 public:
  enum Tool { None = 0, DevelopWhiteBalance = 1, GradeWhiteBalance = 2, GradeHsl = 3 };
  Q_ENUM(Tool)

  /// Starts the render of one sample. False (with @p error) when the session refuses it.
  using SampleFunction =
      std::function<bool(const alcedo::PipelinePointSampleRequest& request, std::string* error)>;
  /// The RAW white balance that makes the camera RGB neutral; none with @p error.
  using DevelopSolveFunction = std::function<std::optional<alcedo::WhiteBalanceTemperatureTint>(
      const std::array<double, 3>& camera_rgb, std::string* error)>;

  explicit EditorEyedropperController(QObject* parent = nullptr);
  ~EditorEyedropperController() override;

  EditorEyedropperController(const EditorEyedropperController&)            = delete;
  EditorEyedropperController& operator=(const EditorEyedropperController&) = delete;

  void                        SetSampleFunction(SampleFunction function);
  void                        SetDevelopSolveFunction(DevelopSolveFunction function);

  [[nodiscard]] auto          active_tool() const -> int { return active_tool_; }
  [[nodiscard]] auto          owns_left_button() const -> bool { return active_tool_ != None; }
  [[nodiscard]] auto          available_tools() const -> int { return available_tools_; }
  /// The white balance tool of the shown page: DevelopWhiteBalance (RAW Decode page) or
  /// GradeWhiteBalance (Look page) when available, otherwise None.
  [[nodiscard]] auto          white_balance_tool() const -> int;
  [[nodiscard]] auto          white_balance_available() const -> bool {
    return white_balance_tool() != None;
  }

  /// Arm @p tool when it is available; another armed tool disarms. False when refused.
  Q_INVOKABLE bool               arm(int tool);
  /// Disarm the armed tool and drop its pending sample. Idempotent.
  Q_INVOKABLE void               disarm();
  /// Disarm @p tool when it is armed, otherwise arm it (the button and the shortcut).
  Q_INVOKABLE void               toggle(int tool);
  /// The shortcut `W`: disarm an armed white balance tool, otherwise arm the one of the shown
  /// page.
  Q_INVOKABLE void               toggleWhiteBalance();
  /// A section reports whether @p tool can run now. An armed tool that becomes unavailable
  /// disarms.
  Q_INVOKABLE void               setToolAvailable(int tool, bool available);
  [[nodiscard]] Q_INVOKABLE bool toolAvailable(int tool) const;
  /**
   * @brief Sample the point @p u, @p v (UV over the photograph, 0..1) with the armed tool.
   * @return False when no tool is armed, the point is outside the photograph, or the session
   *         refuses the request. A refusal logs one line and emits @ref sampleRejected.
   */
  Q_INVOKABLE bool               sampleAt(double u, double v);

  /// Photograph that the editor shows. A change disarms the armed tool and drops its pending
  /// sample: the point is a point of another frame.
  void               SetImageIdentity(std::uint64_t image_identity, std::uint64_t session_epoch);

  /// Color Grade that holds the HSL adjustment of the panel (the node of the projected `hls`
  /// field); empty when the document has none. A change disarms the GradeHsl tool and drops its
  /// pending sample: the band belongs to another node.
  void               SetGradeHslNodeId(const alcedo::NodeId& node_id);
  [[nodiscard]] auto grade_hsl_node_id() const -> const alcedo::NodeId& {
    return grade_hsl_node_id_;
  }

  /// Receiver of the render results. Thread-safe; it stays valid after this object is destroyed
  /// and then drops what it receives.
  [[nodiscard]] auto sink() const -> std::shared_ptr<alcedo::IPipelinePointSampleSink>;

 signals:
  void ActiveToolChanged();
  void AvailableToolsChanged();
  /// The RAW white balance eyedropper solved a click: Custom @p cct and @p tint.
  void developWhiteBalanceSolved(double cct, double tint);
  /// The HSL eyedropper sampled a click: @p hue is the kernel hue (degrees, [0, 360)) of the HLS
  /// input of the node at the point. The Selective Color section selects its band.
  void gradeHslHueSampled(double hue);
  /// A click gave no result; nothing changed.
  void sampleRejected(const QString& reason);

 private:
  class Mailbox;

  struct PendingSample {
    int                         tool  = None;
    alcedo::PipelineSampleStage stage = alcedo::PipelineSampleStage::DevelopCameraRgb;
    alcedo::NodeId              grade_id;
    float                       u = 0.0F;
    float                       v = 0.0F;
  };

  [[nodiscard]] static auto IsKnownTool(int tool) -> bool;
  [[nodiscard]] static auto IsImplementedTool(int tool) -> bool;
  /// The tool has what it needs to request a sample (GradeHsl: a node).
  [[nodiscard]] auto        CanSample(int tool) const -> bool;
  [[nodiscard]] auto        Matches(alcedo::PipelineSampleStage stage, const alcedo::NodeId& grade_id,
                                    float u, float v) const -> bool;
  void               Accept(const alcedo::PipelinePointSample& sample);
  void               AcceptFailure(const alcedo::PipelinePointSampleFailure& failure);
  void               ApplyDevelopWhiteBalance(const alcedo::PipelinePointSample& sample);
  void               ApplyGradeHsl(const alcedo::PipelinePointSample& sample);
  void               Reject(int tool, float u, float v, const std::string& reason);

  std::shared_ptr<Mailbox>     mailbox_;
  SampleFunction               sample_;
  DevelopSolveFunction         develop_solve_;
  std::optional<PendingSample> pending_;
  alcedo::NodeId               grade_hsl_node_id_;
  int                          active_tool_     = None;
  int                          available_tools_ = 0;
  std::uint64_t                image_identity_  = 0;
  std::uint64_t                session_epoch_   = 0;
};

}  // namespace alcedo::ui
