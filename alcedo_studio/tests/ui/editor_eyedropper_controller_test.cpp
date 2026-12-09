//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_eyedropper_controller_test.cpp
/// @brief Eyedroppers EY2 (issue #1458): the QML-facing owner of the eyedropper tools.
///
/// A fake sample service records the requests; the tests give results to the sink of the
/// controller as the renderer does and check what the controller applies. The RAW white balance
/// result goes to EditorColorTempModel as the White Balance section connects it.

#include "ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QSignalSpy>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "support/recording_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_color_temp_model.hpp"
#include "ui/alcedo_main/album_backend/editor_hls_model.hpp"

namespace alcedo::ui::test {
namespace {

using Tool                   = EditorEyedropperController::Tool;

constexpr double kSolvedCct  = 4321.0;
constexpr double kSolvedTint = 17.0;

void             DeliverQueued() { QCoreApplication::processEvents(QEventLoop::AllEvents, 50); }

class EditorEyedropperControllerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    controller_.SetSampleFunction(
        [this](const PipelinePointSampleRequest& request, std::string* error) {
          requests_.push_back(request);
          if (refuse_) {
            *error = "refused by the fake session";
            return false;
          }
          return true;
        });
    controller_.SetDevelopSolveFunction(
        [this](const std::array<double, 3>& camera_rgb,
               std::string*) -> std::optional<WhiteBalanceTemperatureTint> {
          solved_neutrals_.push_back(camera_rgb);
          return WhiteBalanceTemperatureTint{.cct = kSolvedCct, .tint = kSolvedTint};
        });
    // The White Balance section connects the result to its model.
    QObject::connect(&controller_, &EditorEyedropperController::developWhiteBalanceSolved, &model_,
                     &EditorColorTempModel::applyTemperatureAndTint);
    model_.setSubmitter(&submitter_);
    model_.setAsShotCct(5600.0);
    model_.setAsShotTint(3.0);
    model_.loadFromParams(QStringLiteral("as_shot"), 5600.0, 3.0, true);
    controller_.SetImageIdentity(7, 3);
  }

  void ArmDevelop() {
    controller_.setToolAvailable(Tool::DevelopWhiteBalance, true);
    ASSERT_TRUE(controller_.arm(Tool::DevelopWhiteBalance));
  }

  void Publish(float u, float v, std::array<float, 3> rgb) {
    PipelinePointSample sample;
    sample.stage       = PipelineSampleStage::DevelopCameraRgb;
    sample.u           = u;
    sample.v           = v;
    sample.rgb         = rgb;
    sample.pixel_count = 25;
    controller_.sink()->PublishPipelinePointSample(sample);
    DeliverQueued();
  }

  void ExpectModelUnchanged() {
    EXPECT_TRUE(submitter_.calls.empty());
    EXPECT_EQ(model_.modeIndex(), 0);
    EXPECT_NEAR(model_.cct(), 5600.0, 1e-6);
    EXPECT_NEAR(model_.tint(), 3.0, 1e-6);
  }

  EditorEyedropperController              controller_;
  EditorColorTempModel                    model_;
  RecordingSubmitter                      submitter_;
  std::vector<PipelinePointSampleRequest> requests_;
  std::vector<std::array<double, 3>>      solved_neutrals_;
  bool                                    refuse_ = false;
};

TEST_F(EditorEyedropperControllerTest, ArmedToolOwnsLeftButtonAndDisarmReleasesIt) {
  QSignalSpy changed(&controller_, &EditorEyedropperController::ActiveToolChanged);
  EXPECT_FALSE(controller_.arm(Tool::DevelopWhiteBalance)) << "the section is not available";
  EXPECT_FALSE(controller_.owns_left_button());

  controller_.setToolAvailable(Tool::DevelopWhiteBalance, true);
  EXPECT_TRUE(controller_.toolAvailable(Tool::DevelopWhiteBalance));
  EXPECT_TRUE(controller_.arm(Tool::DevelopWhiteBalance));
  EXPECT_EQ(controller_.active_tool(), Tool::DevelopWhiteBalance);
  EXPECT_TRUE(controller_.owns_left_button());
  EXPECT_EQ(changed.count(), 1);

  controller_.disarm();
  EXPECT_EQ(controller_.active_tool(), Tool::None);
  EXPECT_FALSE(controller_.owns_left_button());
  EXPECT_EQ(changed.count(), 2);

  // The button and the shortcut toggle; a section that becomes unavailable disarms its tool.
  controller_.toggle(Tool::DevelopWhiteBalance);
  EXPECT_TRUE(controller_.owns_left_button());
  controller_.toggle(Tool::DevelopWhiteBalance);
  EXPECT_FALSE(controller_.owns_left_button());
  controller_.toggle(Tool::DevelopWhiteBalance);
  controller_.setToolAvailable(Tool::DevelopWhiteBalance, false);
  EXPECT_FALSE(controller_.owns_left_button());

  // The shortcut W toggles the white balance tool of the shown page.
  EXPECT_FALSE(controller_.white_balance_available());
  controller_.toggleWhiteBalance();
  EXPECT_FALSE(controller_.owns_left_button()) << "no white balance section is shown";
  controller_.setToolAvailable(Tool::DevelopWhiteBalance, true);
  EXPECT_TRUE(controller_.white_balance_available());
  controller_.toggleWhiteBalance();
  EXPECT_EQ(controller_.active_tool(), Tool::DevelopWhiteBalance);
  controller_.toggleWhiteBalance();
  EXPECT_FALSE(controller_.owns_left_button());

  // The Color Grade white balance tool comes in EY3.
  controller_.setToolAvailable(Tool::GradeWhiteBalance, true);
  EXPECT_FALSE(controller_.arm(Tool::GradeWhiteBalance));
  EXPECT_FALSE(controller_.sampleAt(0.5, 0.5)) << "no tool is armed";
  EXPECT_TRUE(requests_.empty());
}

TEST_F(EditorEyedropperControllerTest, ClickSamplesTheCameraRgbAndAppliesTheSolvedWhite) {
  ArmDevelop();
  ASSERT_TRUE(controller_.sampleAt(0.25, 0.75));
  ASSERT_EQ(requests_.size(), 1U);
  EXPECT_EQ(requests_[0].stage, PipelineSampleStage::DevelopCameraRgb);
  EXPECT_TRUE(requests_[0].grade_id.Empty());
  EXPECT_FLOAT_EQ(requests_[0].u, 0.25F);
  EXPECT_FLOAT_EQ(requests_[0].v, 0.75F);
  EXPECT_EQ(requests_[0].sink, controller_.sink());

  Publish(0.25F, 0.75F, {0.2F, 0.4F, 0.3F});
  ASSERT_EQ(solved_neutrals_.size(), 1U);
  EXPECT_DOUBLE_EQ(solved_neutrals_[0][0], 0.5);
  EXPECT_DOUBLE_EQ(solved_neutrals_[0][1], 1.0);
  EXPECT_NEAR(solved_neutrals_[0][2], 0.75, 1e-6);

  EXPECT_EQ(model_.modeIndex(), 1);
  EXPECT_NEAR(model_.cct(), kSolvedCct, 1e-6);
  EXPECT_NEAR(model_.tint(), kSolvedTint, 1e-6);
  EXPECT_EQ(submitter_.settledCount(), 1);
  EXPECT_EQ(submitter_.interactiveCount(), 1);
  EXPECT_TRUE(controller_.owns_left_button()) << "the tool stays armed after a click";

  // A second delivery of the same result applies nothing: the request was answered.
  Publish(0.25F, 0.75F, {0.2F, 0.4F, 0.3F});
  EXPECT_EQ(solved_neutrals_.size(), 1U);
  EXPECT_EQ(submitter_.settledCount(), 1);
}

TEST_F(EditorEyedropperControllerTest, SampleForAnotherPointIsNotApplied) {
  ArmDevelop();
  ASSERT_TRUE(controller_.sampleAt(0.2, 0.3));
  ASSERT_TRUE(controller_.sampleAt(0.6, 0.7));

  // The render of the first click answers after the second click.
  Publish(0.2F, 0.3F, {0.2F, 0.4F, 0.3F});
  EXPECT_TRUE(solved_neutrals_.empty());
  ExpectModelUnchanged();

  Publish(0.6F, 0.7F, {0.3F, 0.3F, 0.3F});
  ASSERT_EQ(solved_neutrals_.size(), 1U);
  EXPECT_EQ(submitter_.settledCount(), 1);

  // A disarm drops the pending point.
  ASSERT_TRUE(controller_.sampleAt(0.1, 0.1));
  controller_.disarm();
  ASSERT_TRUE(controller_.arm(Tool::DevelopWhiteBalance));
  Publish(0.1F, 0.1F, {0.3F, 0.3F, 0.3F});
  EXPECT_EQ(solved_neutrals_.size(), 1U);
}

TEST_F(EditorEyedropperControllerTest, SampleWithNonPositiveChannelIsRejectedAndKeepsTheModel) {
  ArmDevelop();
  QSignalSpy  rejected(&controller_, &EditorEyedropperController::sampleRejected);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  for (const auto& rgb : std::vector<std::array<float, 3>>{
           {0.0F, 0.4F, 0.3F}, {0.2F, -0.1F, 0.3F}, {0.2F, 0.4F, nan}, {inf, 0.4F, 0.3F}}) {
    ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
    Publish(0.5F, 0.5F, rgb);
  }
  EXPECT_EQ(rejected.count(), 4);
  EXPECT_TRUE(solved_neutrals_.empty());
  ExpectModelUnchanged();
  EXPECT_TRUE(controller_.owns_left_button()) << "the tool stays armed";

  // A render failure and a refused request change nothing either.
  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  PipelinePointSampleFailure failure;
  failure.stage  = PipelineSampleStage::DevelopCameraRgb;
  failure.u      = 0.5F;
  failure.v      = 0.5F;
  failure.reason = "the render failed";
  controller_.sink()->PublishPipelinePointSampleFailure(failure);
  DeliverQueued();
  EXPECT_EQ(rejected.count(), 5);

  refuse_ = true;
  EXPECT_FALSE(controller_.sampleAt(0.5, 0.5));
  EXPECT_EQ(rejected.count(), 6);
  ExpectModelUnchanged();
  EXPECT_TRUE(controller_.owns_left_button());
}

TEST_F(EditorEyedropperControllerTest, ClickOutsideThePhotographRequestsNothing) {
  ArmDevelop();
  EXPECT_FALSE(controller_.sampleAt(-0.01, 0.5));
  EXPECT_FALSE(controller_.sampleAt(0.5, 1.01));
  EXPECT_FALSE(controller_.sampleAt(std::numeric_limits<double>::quiet_NaN(), 0.5));
  EXPECT_TRUE(requests_.empty());
}

TEST_F(EditorEyedropperControllerTest, PhotographChangeDisarmsTheTool) {
  ArmDevelop();
  controller_.SetImageIdentity(7, 3);
  EXPECT_TRUE(controller_.owns_left_button()) << "the same photograph keeps the tool";
  ASSERT_TRUE(controller_.sampleAt(0.4, 0.4));

  controller_.SetImageIdentity(8, 4);
  EXPECT_FALSE(controller_.owns_left_button());

  // The answer for the point of the previous photograph is dropped.
  Publish(0.4F, 0.4F, {0.3F, 0.3F, 0.3F});
  EXPECT_TRUE(solved_neutrals_.empty());
  ExpectModelUnchanged();
}

// HSL eyedropper (EY5, #1461). The Selective Color section connects the sampled hue to its
// EditorHlsModel, which selects one of its own bands; nothing is written.
class EditorHslEyedropperTest : public EditorEyedropperControllerTest {
 protected:
  void SetUp() override {
    EditorEyedropperControllerTest::SetUp();
    QObject::connect(&controller_, &EditorEyedropperController::gradeHslHueSampled, &hls_,
                     &EditorHlsModel::selectBandAtKernelHue);
    hls_.setSubmitter(&hls_submitter_);
    controller_.SetGradeHslNodeId(kGradeA);
  }

  void ArmHsl() {
    controller_.setToolAvailable(Tool::GradeHsl, true);
    ASSERT_TRUE(controller_.arm(Tool::GradeHsl));
  }

  void PublishHls(const NodeId& grade_id, float u, float v, std::array<float, 3> rgb) {
    PipelinePointSample sample;
    sample.stage       = PipelineSampleStage::GradeHlsInput;
    sample.grade_id    = grade_id;
    sample.u           = u;
    sample.v           = v;
    sample.rgb         = rgb;
    sample.pixel_count = 25;
    controller_.sink()->PublishPipelinePointSample(sample);
    DeliverQueued();
  }

  /// An ACEScc AP1 value whose kernel hue is @p hue (saturated, value 0.6).
  static auto RgbOfKernelHue(float hue) -> std::array<float, 3> {
    const float c = 0.4F;
    const float x = c * (1.0F - std::abs(std::fmod(hue / 60.0F, 2.0F) - 1.0F));
    const float m = 0.2F;
    const int   sector = static_cast<int>(hue / 60.0F) % 6;
    std::array<float, 3> rgb{};
    switch (sector) {
      case 0: rgb = {c, x, 0.0F}; break;
      case 1: rgb = {x, c, 0.0F}; break;
      case 2: rgb = {0.0F, c, x}; break;
      case 3: rgb = {0.0F, x, c}; break;
      case 4: rgb = {x, 0.0F, c}; break;
      default: rgb = {c, 0.0F, x}; break;
    }
    return {rgb[0] + m, rgb[1] + m, rgb[2] + m};
  }

  const NodeId       kGradeA{"grade.a"};
  const NodeId       kGradeB{"grade.b"};
  EditorHlsModel     hls_;
  RecordingSubmitter hls_submitter_;
};

TEST_F(EditorHslEyedropperTest, HslSampleSelectsBandWithoutWrite) {
  ArmHsl();
  ASSERT_EQ(hls_.activeHueIndex(), 0);
  ASSERT_TRUE(controller_.sampleAt(0.25, 0.75));
  ASSERT_EQ(requests_.size(), 1U);
  EXPECT_EQ(requests_[0].stage, PipelineSampleStage::GradeHlsInput);
  EXPECT_EQ(requests_[0].grade_id, kGradeA);

  QSignalSpy hue_sampled(&controller_, &EditorEyedropperController::gradeHslHueSampled);
  // Kernel hue 37: between Red (10, width 30) and Orange (40, width 21); Orange weighs more.
  PublishHls(kGradeA, 0.25F, 0.75F, RgbOfKernelHue(37.0F));
  ASSERT_EQ(hue_sampled.count(), 1);
  EXPECT_NEAR(hue_sampled.at(0).at(0).toDouble(), 37.0, 1e-3);
  EXPECT_EQ(hls_.activeHueIndex(), 1);
  EXPECT_TRUE(hls_submitter_.calls.empty()) << "the eyedropper writes nothing";
  EXPECT_TRUE(submitter_.calls.empty());
  EXPECT_TRUE(controller_.owns_left_button()) << "the tool stays armed";

  // A blue point of the next click selects Blue.
  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  PublishHls(kGradeA, 0.5F, 0.5F, RgbOfKernelHue(250.0F));
  EXPECT_EQ(hls_.activeHueIndex(), 5);
  EXPECT_TRUE(hls_submitter_.calls.empty());
}

TEST_F(EditorHslEyedropperTest, HslSampleOfAnotherNodeIsNotApplied) {
  ArmHsl();
  // A result for another node than the request is dropped.
  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  PublishHls(kGradeB, 0.5F, 0.5F, RgbOfKernelHue(250.0F));
  EXPECT_EQ(hls_.activeHueIndex(), 0);

  // The panel shows another node before the render of the click completes: the tool disarms and
  // the band of the first node is not selected in the panel of the second node.
  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  controller_.SetGradeHslNodeId(kGradeB);
  EXPECT_FALSE(controller_.owns_left_button());
  PublishHls(kGradeA, 0.5F, 0.5F, RgbOfKernelHue(250.0F));
  EXPECT_EQ(hls_.activeHueIndex(), 0);
  EXPECT_TRUE(hls_submitter_.calls.empty());

  // With no node (no Color Grade), the tool cannot arm.
  controller_.SetGradeHslNodeId(NodeId{});
  EXPECT_FALSE(controller_.arm(Tool::GradeHsl));
}

TEST_F(EditorHslEyedropperTest, AchromaticHslSampleKeepsSelection) {
  ArmHsl();
  hls_.selectHueIndex(3);
  QSignalSpy hue_sampled(&controller_, &EditorEyedropperController::gradeHslHueSampled);
  QSignalSpy rejected(&controller_, &EditorEyedropperController::sampleRejected);
  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  PublishHls(kGradeA, 0.5F, 0.5F, {0.4F, 0.4F, 0.4F});
  EXPECT_EQ(hue_sampled.count(), 0);
  EXPECT_EQ(rejected.count(), 1);
  EXPECT_EQ(hls_.activeHueIndex(), 3);

  ASSERT_TRUE(controller_.sampleAt(0.5, 0.5));
  PublishHls(kGradeA, 0.5F, 0.5F, {std::numeric_limits<float>::infinity(), 0.4F, 0.2F});
  EXPECT_EQ(hue_sampled.count(), 0);
  EXPECT_EQ(rejected.count(), 2);
  EXPECT_EQ(hls_.activeHueIndex(), 3);
  EXPECT_TRUE(hls_submitter_.calls.empty());
  EXPECT_TRUE(controller_.owns_left_button());
}

}  // namespace
}  // namespace alcedo::ui::test
