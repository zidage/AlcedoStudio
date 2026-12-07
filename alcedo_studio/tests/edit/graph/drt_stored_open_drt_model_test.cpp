//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// A document made before ALDRT (method `open_drt`) reads as an ALDRT document and keeps its bytes
// (aldrt_display_transform_plan.md, section 2.3, phase AL4).

#include <gtest/gtest.h>

#include <optional>
#include <string>

#include "../../support/stored_open_drt_params.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/operators/models/dirty_field_mask.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

auto LoadedParams(const nlohmann::json& json) -> DrtPayload {
  DrtParamsModel model;
  model.LoadJson(json);
  return model.Params();
}

TEST(DrtStoredOpenDrtModel, StoredOpenDrtDocumentReadsAsAldrtAndWritesItsBytes) {
  const auto     stored = test::StoredOpenDrtParamsJson();
  DrtParamsModel model;
  model.LoadJson(stored);

  EXPECT_EQ(model.Method(), DrtMethod::Aldrt);
  ASSERT_TRUE(model.Params().stored_open_drt_json.has_value());
  EXPECT_EQ(*model.Params().stored_open_drt_json, stored.at("open_drt"));
  // The OpenDRT values have no effect: the ALDRT values are the stored defaults.
  EXPECT_EQ(model.Aldrt(), AldrtStoredDefaults());
  // The method string and the object stay, so the serialized document has the bytes of before.
  EXPECT_EQ(model.ToJson().dump(), stored.dump());
  EXPECT_EQ(model.OutputTransformJson().dump(), stored.dump());
}

TEST(DrtStoredOpenDrtModel, StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak) {
  const auto params = LoadedParams(test::StoredOpenDrtParamsJson());
  EXPECT_EQ(params.method, DrtMethod::Aldrt);
  EXPECT_EQ(params.encoding_space, DrtColorSpace::Rec2020);
  EXPECT_EQ(params.encoding_eotf, DrtEotf::St2084);
  EXPECT_EQ(params.limiting_space, DrtColorSpace::Rec709);
  EXPECT_FLOAT_EQ(params.peak_luminance, 1000.0f);
}

// Each method of before keeps its OpenDRT object: 0.3.8 wrote it for each method.
TEST(DrtStoredOpenDrtModel, AcesAndFilmPrintDocumentsOfBeforeKeepTheirObjectAndMethod) {
  auto aces      = test::StoredOpenDrtParamsJson();
  aces["method"] = "aces_2_0";
  DrtParamsModel aces_model;
  aces_model.LoadJson(aces);
  EXPECT_EQ(aces_model.Method(), DrtMethod::Aces20);
  EXPECT_TRUE(aces_model.Params().stored_open_drt_json.has_value());
  EXPECT_EQ(aces_model.ToJson().dump(), aces.dump());

  auto film      = test::StoredOpenDrtParamsJson();
  film["method"] = "film_print";
  DrtParamsModel film_model;
  film_model.LoadJson(film);
  EXPECT_EQ(film_model.Method(), DrtMethod::FilmPrint);
  const auto written = film_model.ToJson();
  EXPECT_EQ(written.at("method"), "film_print");
  EXPECT_EQ(written.at("open_drt"), film.at("open_drt"));
}

TEST(DrtStoredOpenDrtModel, MissingOrUnknownMethodReadsAsAldrt) {
  auto without_method = test::StoredOpenDrtParamsJson();
  without_method.erase("method");
  EXPECT_EQ(LoadedParams(without_method).method, DrtMethod::Aldrt);
  auto unknown      = test::StoredOpenDrtParamsJson();
  unknown["method"] = "a_method_of_a_later_version";
  EXPECT_EQ(LoadedParams(unknown).method, DrtMethod::Aldrt);
  // A document without the object has no stored object and writes the method `aldrt`.
  auto aldrt = test::StoredOpenDrtParamsJson();
  aldrt.erase("open_drt");
  aldrt["method"] = "aldrt";
  DrtParamsModel model;
  model.LoadJson(aldrt);
  EXPECT_FALSE(model.Params().stored_open_drt_json.has_value());
  EXPECT_EQ(model.ToJson().dump(), aldrt.dump());
}

// An ALDRT value write keeps the stored object: the document then has the method string
// `open_drt`, the stored object, and a key of `aldrt` (section 2.3, rule 6).
TEST(DrtStoredOpenDrtModel, AldrtValueWriteKeepsTheStoredObjectAndTheMethodString) {
  const auto     stored = test::StoredOpenDrtParamsJson();
  DrtParamsModel model;
  model.LoadJson(stored);
  model.ApplyAldrtValue(AldrtField::Purity, 1.4f);
  const auto json = model.ToJson();
  EXPECT_EQ(json.at("method"), "open_drt");
  EXPECT_EQ(json.at("open_drt"), stored.at("open_drt"));
  ASSERT_TRUE(json.contains("aldrt"));
  EXPECT_FLOAT_EQ(json.at("aldrt").at("purity").get<float>(), 1.4f);

  DrtParamsModel reloaded;
  reloaded.LoadJson(json);
  EXPECT_EQ(reloaded.ToJson().dump(), json.dump());
}

// The `odt` write of the panel has no object `open_drt`: it removes the stored object, and the
// document writes `aldrt`. A write with the object (the history value of Undo) restores it.
TEST(DrtStoredOpenDrtModel, OdtUpdateReplacesTheStoredObjectAndMarksOnlyItsField) {
  const auto     stored = test::StoredOpenDrtParamsJson();
  DrtParamsModel model;
  model.LoadJson(stored);
  const auto aldrt_revision =
      model.FieldsRevision(DirtyFieldMask{DrtDirty::Aldrt} | DirtyFieldMask{DrtDirty::Method});

  DrtParameterUpdate remove;
  remove.stored_open_drt_json = std::optional<nlohmann::json>{};
  model.ApplyUpdate(remove);
  EXPECT_FALSE(model.Params().stored_open_drt_json.has_value());
  EXPECT_EQ(model.Method(), DrtMethod::Aldrt);
  auto expected = stored;
  expected.erase("open_drt");
  expected["method"] = "aldrt";
  EXPECT_EQ(model.ToJson().dump(), expected.dump());
  // The stored object changes no rendering field.
  EXPECT_EQ(
      model.FieldsRevision(DirtyFieldMask{DrtDirty::Aldrt} | DirtyFieldMask{DrtDirty::Method}),
      aldrt_revision);

  const auto         before_restore = model.Revision();
  DrtParameterUpdate restore;
  restore.stored_open_drt_json = std::optional<nlohmann::json>{stored.at("open_drt")};
  model.ApplyUpdate(restore);
  EXPECT_NE(model.Revision(), before_restore);
  EXPECT_EQ(model.ToJson().dump(), stored.dump());

  // An update without the member keeps the stored object.
  DrtParameterUpdate peak;
  peak.peak_luminance = 600.0f;
  model.ApplyUpdate(peak);
  EXPECT_EQ(model.Params().stored_open_drt_json, stored.at("open_drt"));
}

}  // namespace
}  // namespace alcedo
