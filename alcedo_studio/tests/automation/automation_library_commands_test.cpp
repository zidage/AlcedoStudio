//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// library.* and tasks.* parameter and state rules in an in-process headless session.

#include <OpenImageIO/imageio.h>
#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "automation/automation_protocol.hpp"
#include "automation_in_process_session.hpp"
#include "ui/album_backend_populated_project_fixture.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/image_controller.hpp"

namespace alcedo::automation {
namespace {

using test::InProcessAutomationSession;

class AutomationLibraryCommandsTest : public ui::test::ApplicationModuleHostTestFixture {
 protected:
  auto Folder() const -> QString { return ui::test::PathToQString(temp_dir_); }
};

auto ErrorCode(const std::optional<AutomationResponse>& response)
    -> std::optional<AutomationErrorCode> {
  if (!response.has_value() || !response->error.has_value()) {
    return std::nullopt;
  }
  return response->error->code;
}

/// Encode a 24x16 JPEG whose pixels depend on @p seed at @p path.
void WriteJpeg(const QString& path, int seed) {
  ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
  constexpr int             kWidth = 24, kHeight = 16, kChannels = 3;
  std::vector<std::uint8_t> pixels(kWidth * kHeight * kChannels);
  for (std::size_t index = 0; index < pixels.size(); ++index) {
    pixels[index] = static_cast<std::uint8_t>(index * 7 + seed * 31);
  }
  const std::string file   = path.toStdString();
  auto              output = OIIO::ImageOutput::create(file);
  ASSERT_TRUE(output);
  const OIIO::ImageSpec spec(kWidth, kHeight, kChannels, OIIO::TypeDesc::UINT8);
  ASSERT_TRUE(output->open(file, spec));
  ASSERT_TRUE(output->write_image(OIIO::TypeDesc::UINT8, pixels.data()));
  ASSERT_TRUE(output->close());
}

TEST_F(AutomationLibraryCommandsTest, LibraryCommandsWithoutProjectAreNotReady) {
  InProcessAutomationSession session;
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.list"))), AutomationErrorCode::NotReady);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.folders"))),
            AutomationErrorCode::NotReady);
  EXPECT_EQ(
      ErrorCode(session.Call(QStringLiteral("library.import"), QJsonObject{{"folder", Folder()}})),
      AutomationErrorCode::NotReady);
}

TEST_F(AutomationLibraryCommandsTest, EmptyFolderImportFinishesWithZeroCounts) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "empty_import"}})
                   .isEmpty());
  const QString empty_folder = QDir(Folder()).filePath(QStringLiteral("empty"));
  ASSERT_TRUE(QDir().mkpath(empty_folder));
  QFile text(QDir(empty_folder).filePath(QStringLiteral("notes.txt")));
  ASSERT_TRUE(text.open(QIODevice::WriteOnly));
  text.write("not an image");
  text.close();

  for (const bool recursive : {false, true}) {
    const QString task_id =
        session
            .CallResult(QStringLiteral("library.import"),
                        QJsonObject{{"folder", empty_folder}, {"recursive", recursive}})
            .value("task_id")
            .toString();
    ASSERT_FALSE(task_id.isEmpty());
    const QJsonObject task =
        session.CallResult(QStringLiteral("tasks.wait"), QJsonObject{{"task_id", task_id}});
    EXPECT_EQ(task.value("state").toString(), QStringLiteral("succeeded"));
    EXPECT_EQ(task.value("counts").toObject().value("total").toInt(), 0);
  }
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(), 0);
}

TEST_F(AutomationLibraryCommandsTest, TaskWaitRejectsUnknownIdAndAmbiguousArguments) {
  InProcessAutomationSession session;
  const auto                 unknown =
      session.Call(QStringLiteral("tasks.wait"), QJsonObject{{"task_id", "import-99"}});
  ASSERT_EQ(ErrorCode(unknown), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(unknown->error->data.toObject().value("pointer").toString(),
            QStringLiteral("/task_id"));
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("tasks.wait"))),
            AutomationErrorCode::InvalidParams);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("tasks.wait"),
                                   QJsonObject{{"task_id", "import-1"}, {"idle", true}})),
            AutomationErrorCode::InvalidParams);
  // Nothing runs, so the idle wait answers at once.
  EXPECT_EQ(
      session.CallResult(QStringLiteral("tasks.wait"), QJsonObject{{"idle", true}}).value("idle"),
      QJsonValue(true));
}

TEST_F(AutomationLibraryCommandsTest, ImportRequiresExactlyOneSource) {
  InProcessAutomationSession session;
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.import"))),
            AutomationErrorCode::InvalidParams);
  EXPECT_EQ(
      ErrorCode(session.Call(QStringLiteral("library.import"),
                             QJsonObject{{"folder", Folder()}, {"paths", QJsonArray{Folder()}}})),
      AutomationErrorCode::InvalidParams);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.list"), QJsonObject{{"limit", 0}})),
            AutomationErrorCode::InvalidParams);
}

TEST_F(AutomationLibraryCommandsTest, SelectionCommandsAreNotReadyInHeadlessHost) {
  InProcessAutomationSession session;
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.selection.get"))),
            AutomationErrorCode::NotReady);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.selection.set"),
                                   QJsonObject{{"element_ids", QJsonArray{1}}})),
            AutomationErrorCode::NotReady);
}

TEST_F(AutomationLibraryCommandsTest, SelectionSetReplacesGuiSelectionAndRejectsUnknownIds) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session(QStringLiteral("gui"));
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "selection_project"}})
                   .isEmpty());
  const QString task_id = session
                              .CallResult(QStringLiteral("library.import"),
                                          QJsonObject{{"folder", raw_root}, {"recursive", false}})
                              .value("task_id")
                              .toString();
  ASSERT_FALSE(task_id.isEmpty());
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", task_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_GE(items.size(), 2);
  const QJsonValue first  = items.at(0).toObject().value("element_id");
  const QJsonValue second = items.at(1).toObject().value("element_id");

  const QJsonArray selected =
      session
          .CallResult(QStringLiteral("library.selection.set"),
                      QJsonObject{{"element_ids", QJsonArray{second, first}}})
          .value("items")
          .toArray();
  EXPECT_EQ(selected.size(), 2);
  EXPECT_EQ(session.host().library()->selection()->SelectedCount(), 2);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.selection.get")).value("items").toArray(),
            selected);

  const auto unknown = session.Call(QStringLiteral("library.selection.set"),
                                    QJsonObject{{"element_ids", QJsonArray{first, 999999}}});
  ASSERT_EQ(ErrorCode(unknown), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(unknown->error->data.toObject().value("unknown_ids").toArray(), QJsonArray{999999});
  EXPECT_EQ(session.host().library()->selection()->SelectedCount(), 2);

  // A deleted photo leaves the selection.
  const QJsonObject deleted =
      session.CallResult(QStringLiteral("library.delete"),
                         QJsonObject{{"element_ids", QJsonArray{first}}, {"scope", "project"}});
  EXPECT_EQ(deleted.value("deleted_ids").toArray().size(), 1);
  EXPECT_EQ(session.host().library()->selection()->SelectedCount(), 1);
}

TEST_F(AutomationLibraryCommandsTest, DeleteOfUnknownIdOrOtherScopeDeletesNothing) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "delete_project"}})
                   .isEmpty());
  const QString task_id = session
                              .CallResult(QStringLiteral("library.import"),
                                          QJsonObject{{"folder", raw_root}, {"recursive", false}})
                              .value("task_id")
                              .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", task_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_FALSE(items.isEmpty());
  const QJsonValue first = items.at(0).toObject().value("element_id");

  const auto       unknown =
      session.Call(QStringLiteral("library.delete"),
                   QJsonObject{{"element_ids", QJsonArray{first, 999999}}, {"scope", "project"}});
  ASSERT_EQ(ErrorCode(unknown), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(unknown->error->data.toObject().value("unknown_ids").toArray(), QJsonArray{999999});
  // The root folder is the current folder, so the album scope does not apply.
  EXPECT_EQ(
      ErrorCode(session.Call(QStringLiteral("library.delete"),
                             QJsonObject{{"element_ids", QJsonArray{first}}, {"scope", "album"}})),
      AutomationErrorCode::Rejected);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(),
            items.size());
}

// Issue 779: an id of 2^32 or more was cast to the 32-bit element id and wrapped to a real
// photo, so the commands changed that photo.
TEST_F(AutomationLibraryCommandsTest, ElementIdOf2To32OrMoreIsParamErrorAndChangesNothing) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "alias_project"}})
                   .isEmpty());
  const QString task_id = session
                              .CallResult(QStringLiteral("library.import"),
                                          QJsonObject{{"folder", raw_root}, {"recursive", false}})
                              .value("task_id")
                              .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", task_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_FALSE(items.isEmpty());
  const double      first       = items.at(0).toObject().value("element_id").toDouble();
  // 2^32 + the id of a real photo: the old cast read it as that photo.
  const double      alias       = 4294967296.0 + first;
  const QString     alias_text  = QString::number(static_cast<qulonglong>(alias));
  const QJsonObject info_before = session.CallResult(
      QStringLiteral("library.info"), QJsonObject{{"element_ids", QJsonArray{first}}});
  ASSERT_FALSE(info_before.isEmpty());

  const QString out = QDir(Folder()).filePath(QStringLiteral("alias_thumbnail.png"));
  struct Request {
    QString     method;
    QJsonObject params;
    QString     pointer;
  };
  const std::vector<Request> requests{
      {QStringLiteral("library.delete"),
       QJsonObject{{"element_ids", QJsonArray{alias}}, {"scope", "project"}},
       QStringLiteral("/element_ids/0")},
      {QStringLiteral("library.rate"),
       QJsonObject{{"element_ids", QJsonArray{alias}}, {"rating", 5}},
       QStringLiteral("/element_ids/0")},
      {QStringLiteral("library.color_label"),
       QJsonObject{{"element_ids", QJsonArray{alias}}, {"code", "purple"}, {"on", true}},
       QStringLiteral("/element_ids/0")},
      {QStringLiteral("library.delete_mark"),
       QJsonObject{{"element_ids", QJsonArray{alias}}, {"on", true}},
       QStringLiteral("/element_ids/0")},
      {QStringLiteral("library.info"), QJsonObject{{"element_ids", QJsonArray{alias}}},
       QStringLiteral("/element_ids/0")},
      {QStringLiteral("library.thumbnail"), QJsonObject{{"element_id", alias}, {"out", out}},
       QStringLiteral("/element_id")},
      {QStringLiteral("library.list"), QJsonObject{{"folder_id", alias}},
       QStringLiteral("/folder_id")},
  };
  for (const auto& request : requests) {
    const auto response = session.Call(request.method, request.params);
    ASSERT_EQ(ErrorCode(response), AutomationErrorCode::InvalidParams)
        << request.method.toStdString();
    EXPECT_EQ(response->error->data.toObject().value("pointer").toString(), request.pointer)
        << request.method.toStdString();
    // The message names the id as the client sent it and the largest id.
    EXPECT_TRUE(response->error->message.contains(alias_text))
        << request.method.toStdString() << ": " << response->error->message.toStdString();
    EXPECT_TRUE(response->error->message.contains(QStringLiteral("4294967295")))
        << request.method.toStdString() << ": " << response->error->message.toStdString();
  }

  // Ids past 2^53 and past 2^64 are errors at the id too, never "unknown element ids: 0".
  for (const double huge : {9007199254740992.0, 18446744073709551616.0, 1e300}) {
    const auto response =
        session.Call(QStringLiteral("library.delete"),
                     QJsonObject{{"element_ids", QJsonArray{first, huge}}, {"scope", "project"}});
    ASSERT_EQ(ErrorCode(response), AutomationErrorCode::InvalidParams) << huge;
    EXPECT_EQ(response->error->data.toObject().value("pointer").toString(),
              QStringLiteral("/element_ids/1"))
        << huge;
    EXPECT_FALSE(response->error->message.contains(QStringLiteral("unknown element ids")))
        << response->error->message.toStdString();
  }

  // The photo keeps its place, rating, marks, and no thumbnail file was written.
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(),
            items.size());
  EXPECT_EQ(session.CallResult(QStringLiteral("library.info"),
                               QJsonObject{{"element_ids", QJsonArray{first}}}),
            info_before);
  EXPECT_FALSE(QFile::exists(out));
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list"), QJsonObject{{"deleted", true}})
                .value("total")
                .toInt(),
            0);
}

auto DescribedCommand(InProcessAutomationSession& session, const QString& method) -> QJsonObject {
  for (const QJsonValue& command : session.registry().Describe()) {
    if (command.toObject().value("method").toString() == method) {
      return command.toObject();
    }
  }
  return {};
}

auto SortedStrings(const QJsonArray& values) -> QStringList {
  QStringList strings;
  for (const QJsonValue& value : values) {
    strings.push_back(value.toString());
  }
  strings.sort();
  return strings;
}

// #1076: a mount is always a child of the library root, so library.mount takes no parent.
TEST_F(AutomationLibraryCommandsTest, MountCommandSchemaHasNoParentId) {
  InProcessAutomationSession session;
  const QJsonObject          mount = DescribedCommand(session, QStringLiteral("library.mount"));
  ASSERT_FALSE(mount.isEmpty());
  const QJsonObject params = mount.value("params_schema").toObject();
  EXPECT_EQ(SortedStrings(params.value("required").toArray()), (QStringList{"path"}));
  EXPECT_TRUE(params.value("properties").toObject().contains("path"));
  EXPECT_FALSE(params.value("properties").toObject().contains("parent_id"));
  EXPECT_FALSE(params.value("additionalProperties").toBool(true));
  EXPECT_FALSE(mount.value("description").toString().contains(QStringLiteral("parent")));

  const QJsonObject mounts = DescribedCommand(session, QStringLiteral("library.mounts"));
  ASSERT_FALSE(mounts.isEmpty());
  EXPECT_TRUE(mounts.value("description").toString().contains(QStringLiteral("display name")));
}

TEST_F(AutomationLibraryCommandsTest, MarkCommandsAreRegisteredWithSchemas) {
  InProcessAutomationSession session;
  const QJsonArray  code_keys{"red", "orange", "yellow", "green", "blue", "purple", "gray"};

  const QJsonObject color_label = DescribedCommand(session, QStringLiteral("library.color_label"));
  ASSERT_FALSE(color_label.isEmpty());
  EXPECT_TRUE(color_label.value("changes_state").toBool());
  QJsonObject params = color_label.value("params_schema").toObject();
  EXPECT_EQ(SortedStrings(params.value("required").toArray()),
            (QStringList{"code", "element_ids", "on"}));
  EXPECT_EQ(params.value("properties").toObject().value("code").toObject().value("enum"),
            QJsonValue(code_keys));
  EXPECT_EQ(
      SortedStrings(color_label.value("result_schema").toObject().value("required").toArray()),
      (QStringList{"code", "marked_count", "on", "task_id"}));

  const QJsonObject delete_mark = DescribedCommand(session, QStringLiteral("library.delete_mark"));
  ASSERT_FALSE(delete_mark.isEmpty());
  EXPECT_TRUE(delete_mark.value("changes_state").toBool());
  params = delete_mark.value("params_schema").toObject();
  EXPECT_EQ(SortedStrings(params.value("required").toArray()), (QStringList{"element_ids", "on"}));
  EXPECT_EQ(
      SortedStrings(delete_mark.value("result_schema").toObject().value("required").toArray()),
      (QStringList{"marked_count", "on", "task_id"}));

  const QJsonObject color_labels =
      DescribedCommand(session, QStringLiteral("library.color_labels"));
  ASSERT_FALSE(color_labels.isEmpty());
  EXPECT_FALSE(color_labels.value("changes_state").toBool());
  const QJsonObject code_item = color_labels.value("result_schema")
                                    .toObject()
                                    .value("properties")
                                    .toObject()
                                    .value("codes")
                                    .toObject()
                                    .value("items")
                                    .toObject();
  EXPECT_EQ(SortedStrings(code_item.value("required").toArray()),
            (QStringList{"code", "color", "default_name", "index", "name", "renamed"}));

  const QJsonObject rename =
      DescribedCommand(session, QStringLiteral("library.color_label_name.set"));
  ASSERT_FALSE(rename.isEmpty());
  EXPECT_TRUE(rename.value("changes_state").toBool());
  EXPECT_EQ(SortedStrings(rename.value("params_schema").toObject().value("required").toArray()),
            (QStringList{"code", "name"}));

  const QJsonObject list = DescribedCommand(session, QStringLiteral("library.list"));
  const QJsonObject list_props =
      list.value("params_schema").toObject().value("properties").toObject();
  EXPECT_EQ(list_props.value("color_label").toObject().value("enum"), QJsonValue(code_keys));
  EXPECT_EQ(list_props.value("deleted").toObject().value("type"), QJsonValue("boolean"));
  const QJsonObject list_item = list.value("result_schema")
                                    .toObject()
                                    .value("properties")
                                    .toObject()
                                    .value("items")
                                    .toObject()
                                    .value("items")
                                    .toObject();
  EXPECT_TRUE(SortedStrings(list_item.value("required").toArray()).contains("color_labels"));
  EXPECT_TRUE(SortedStrings(list_item.value("required").toArray()).contains("delete_mark"));
}

TEST_F(AutomationLibraryCommandsTest, UnknownColorLabelCodeIsParamError) {
  InProcessAutomationSession session;
  const auto                 pointer_of = [](const std::optional<AutomationResponse>& response) {
    return response->error->data.toObject().value("pointer").toString();
  };
  const auto color_label =
      session.Call(QStringLiteral("library.color_label"),
                   QJsonObject{{"element_ids", QJsonArray{1}}, {"code", "pink"}, {"on", true}});
  ASSERT_EQ(ErrorCode(color_label), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(pointer_of(color_label), QStringLiteral("/code"));
  // Keys are lower case.
  const auto list =
      session.Call(QStringLiteral("library.list"), QJsonObject{{"color_label", "Red"}});
  ASSERT_EQ(ErrorCode(list), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(pointer_of(list), QStringLiteral("/color_label"));
  const auto rename = session.Call(QStringLiteral("library.color_label_name.set"),
                                   QJsonObject{{"code", "pink"}, {"name", "Picks"}});
  ASSERT_EQ(ErrorCode(rename), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(pointer_of(rename), QStringLiteral("/code"));
}

TEST_F(AutomationLibraryCommandsTest, LegacyDeleteCommandsPreservePickedWhenClearingDelete) {
  std::vector<ui::test::LibraryPhotoSpec> specs(3);
  specs[1].delete_mark_ = true;
  const auto packed     = ui::test::CreatePopulatedPackedProject(temp_dir_, {}, 0, specs);
  ASSERT_TRUE(packed);
  InProcessAutomationSession session;
  ASSERT_TRUE(ui::test::LoadPackedProject(session.host(), packed->packed_path_));
  const auto&        first  = packed->images_[0];
  const auto&        second = packed->images_[1];
  auto*              images = session.host().images();
  const QVariantList target{QVariantMap{{"elementId", static_cast<uint>(first.file_id_)},
                                        {"imageId", static_cast<uint>(first.image_id_)}}};
  ASSERT_TRUE(images->SetImagePhotoFlag(target, PhotoFlag::kPicked).value("saved").toBool());
  const auto filtered_count = [&](bool deleted) {
    return session.CallResult("library.list", {{"deleted", deleted}}).value("total").toInt();
  };
  EXPECT_EQ(filtered_count(true), 1);
  EXPECT_EQ(filtered_count(false), 2);

  const auto started = session.CallResult(
      "library.delete_mark", {{"element_ids", QJsonArray{static_cast<int>(first.file_id_),
                                                         static_cast<int>(second.file_id_)}},
                              {"on", false}});
  const auto task_id = started.value("task_id").toString();
  ASSERT_FALSE(task_id.isEmpty());
  EXPECT_EQ(session.CallResult("tasks.wait", {{"task_id", task_id}}).value("state").toString(),
            QStringLiteral("succeeded"));
  EXPECT_EQ(images->photoFlagForImage(first.image_id_), static_cast<int>(PhotoFlag::kPicked));
  EXPECT_EQ(images->photoFlagForImage(second.image_id_), static_cast<int>(PhotoFlag::kUnflagged));
  EXPECT_EQ(filtered_count(true), 0);
  EXPECT_EQ(filtered_count(false), 3);
  const auto items = session.CallResult("library.list").value("items").toArray();
  ASSERT_EQ(items.size(), 3);
  for (const auto& item : items) {
    EXPECT_EQ(item.toObject().value("delete_mark"), QJsonValue(false));
  }
}

TEST_F(AutomationLibraryCommandsTest, MarkBatchWhileAnotherSavesIsRejected) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "marks_project"}})
                   .isEmpty());
  const QString import_id = session
                                .CallResult(QStringLiteral("library.import"),
                                            QJsonObject{{"folder", raw_root}, {"recursive", false}})
                                .value("task_id")
                                .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", import_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_GE(items.size(), 2);
  const QJsonValue  first   = items.at(0).toObject().value("element_id");
  const QJsonValue  second  = items.at(1).toObject().value("element_id");

  // The answer of the first batch comes before its save finishes on the GUI thread, so the
  // second batch finds the first one still saving.
  const QJsonObject started = session.CallResult(
      QStringLiteral("library.color_label"),
      QJsonObject{{"element_ids", QJsonArray{first, second}}, {"code", "red"}, {"on", true}});
  EXPECT_EQ(started.value("marked_count").toInt(), 2);
  EXPECT_EQ(started.value("code").toString(), QStringLiteral("red"));
  const auto busy = session.Call(QStringLiteral("library.delete_mark"),
                                 QJsonObject{{"element_ids", QJsonArray{first}}, {"on", true}});
  ASSERT_EQ(ErrorCode(busy), AutomationErrorCode::Rejected);
  EXPECT_FALSE(busy->error->message.isEmpty());

  EXPECT_EQ(session
                .CallResult(QStringLiteral("tasks.wait"),
                            QJsonObject{{"task_id", started.value("task_id")}})
                .value("state")
                .toString(),
            QStringLiteral("succeeded"));
  const QJsonObject red =
      session.CallResult(QStringLiteral("library.list"), QJsonObject{{"color_label", "red"}});
  EXPECT_EQ(red.value("total").toInt(), 2);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list"), QJsonObject{{"deleted", true}})
                .value("total")
                .toInt(),
            0);
}

TEST_F(AutomationLibraryCommandsTest, DeleteOfPhotoInSavingMarkBatchIsRejected) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "marks_delete"}})
                   .isEmpty());
  const QString import_id = session
                                .CallResult(QStringLiteral("library.import"),
                                            QJsonObject{{"folder", raw_root}, {"recursive", false}})
                                .value("task_id")
                                .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", import_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_GE(items.size(), 2);
  const QJsonValue  first   = items.at(0).toObject().value("element_id");
  const QJsonValue  second  = items.at(1).toObject().value("element_id");

  // The mark batch answers before its save finishes, so the delete finds the photo locked.
  const QJsonObject started = session.CallResult(
      QStringLiteral("library.color_label"),
      QJsonObject{{"element_ids", QJsonArray{first, second}}, {"code", "red"}, {"on", true}});
  ASSERT_FALSE(started.value("task_id").toString().isEmpty());
  const auto locked =
      session.Call(QStringLiteral("library.delete"),
                   QJsonObject{{"element_ids", QJsonArray{first}}, {"scope", "project"}});
  ASSERT_EQ(ErrorCode(locked), AutomationErrorCode::Rejected);
  EXPECT_FALSE(locked->error->message.isEmpty());
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(),
            items.size());

  // The same delete starts once the batch is complete.
  EXPECT_EQ(session
                .CallResult(QStringLiteral("tasks.wait"),
                            QJsonObject{{"task_id", started.value("task_id")}})
                .value("state")
                .toString(),
            QStringLiteral("succeeded"));
  const QJsonObject deleted =
      session.CallResult(QStringLiteral("library.delete"),
                         QJsonObject{{"element_ids", QJsonArray{first}}, {"scope", "project"}});
  EXPECT_EQ(deleted.value("deleted_ids").toArray(), QJsonArray{first});
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(),
            items.size() - 1);
}

// Each bucket that library.stats returns selects its photo count in the bucket parameter of
// library.list and of library.stats.
TEST_F(AutomationLibraryCommandsTest, StatsBucketLabelsSelectTheirPhotoCounts) {
  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "stats_project"}})
                   .isEmpty());
  const QString import_id = session
                                .CallResult(QStringLiteral("library.import"),
                                            QJsonObject{{"folder", raw_root}, {"recursive", false}})
                                .value("task_id")
                                .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", import_id}, {"timeout_ms", 600000}});
  const QJsonArray items =
      session.CallResult(QStringLiteral("library.list"), QJsonObject{{"limit", 1000}})
          .value("items")
          .toArray();
  ASSERT_GE(items.size(), 2);
  const QJsonObject marked = session.CallResult(
      QStringLiteral("library.color_label"),
      QJsonObject{{"element_ids", QJsonArray{items.at(0).toObject().value("element_id")}},
                  {"code", "green"},
                  {"on", true}});
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", marked.value("task_id")}});

  const QString     zone = QStringLiteral("America/New_York");
  const QJsonObject stats =
      session.CallResult(QStringLiteral("library.stats"), QJsonObject{{"time_zone", zone}});
  EXPECT_EQ(stats.value("total").toInt(), items.size());
  EXPECT_EQ(stats.value("delete_mark").toInt(), 0);
  const QJsonArray color_labels = stats.value("color_labels").toArray();
  ASSERT_EQ(color_labels.size(), 7);
  for (const QJsonValue& value : color_labels) {
    const QJsonObject code = value.toObject();
    EXPECT_EQ(code.value("count").toInt(), code.value("code").toString() == u"green" ? 1 : 0)
        << code.value("code").toString().toStdString();
  }

  for (const char* dimension : {"capture_date", "camera", "lens", "rating", "import_date"}) {
    const QJsonArray buckets = stats.value(QLatin1String(dimension)).toArray();
    ASSERT_FALSE(buckets.isEmpty()) << dimension;
    int sum = 0;
    for (const QJsonValue& value : buckets) {
      const QJsonObject bucket = value.toObject();
      const int         count  = bucket.value("count").toInt();
      sum += count;
      const QJsonObject filter{
          {QLatin1String(dimension), bucket.value("label")}, {"time_zone", zone}, {"limit", 1000}};
      const QJsonObject list = session.CallResult(QStringLiteral("library.list"), filter);
      EXPECT_EQ(list.value("total").toInt(), count)
          << dimension << " " << bucket.value("label").toString().toStdString();
      EXPECT_EQ(list.value("items").toArray().size(), count) << dimension;
      QJsonObject stats_filter = filter;
      stats_filter.remove("limit");
      EXPECT_EQ(
          session.CallResult(QStringLiteral("library.stats"), stats_filter).value("total").toInt(),
          count)
          << dimension << " " << bucket.value("label").toString().toStdString();
    }
    EXPECT_EQ(sum, items.size()) << dimension;
  }

  // The import_date buckets need a time zone, and so does the import_date filter.
  EXPECT_FALSE(session.CallResult(QStringLiteral("library.stats")).contains("import_date"));
  const auto no_zone =
      session.Call(QStringLiteral("library.list"), QJsonObject{{"import_date", "2026-01-01"}});
  EXPECT_EQ(ErrorCode(no_zone), AutomationErrorCode::InvalidParams);
  const auto bad_day =
      session.Call(QStringLiteral("library.stats"),
                   QJsonObject{{"import_date", "2026-02-30"}, {"time_zone", zone}});
  EXPECT_EQ(ErrorCode(bad_day), AutomationErrorCode::InvalidParams);

  // Without an active semantic model no photo has a label bucket.
  EXPECT_TRUE(stats.value("label").toArray().isEmpty());
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list"), QJsonObject{{"label", "sky"}})
                .value("total")
                .toInt(),
            0);

  const QJsonObject described = DescribedCommand(session, QStringLiteral("library.stats"));
  ASSERT_FALSE(described.isEmpty());
  EXPECT_FALSE(described.value("changes_state").toBool());
}

// A failed read answers with the database message; the SQL text of the statement stays in the
// log (#814).
// A mounted folder takes its files only from its directory (mounted_folder_plan.md, MF5).
TEST_F(AutomationLibraryCommandsTest, ImportWithMountedCurrentFolderReturnsTheNamedError) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "mounted_import"}})
                   .isEmpty());
  const auto project = session.host().project()->handler().project();
  ASSERT_NE(project, nullptr);
  auto [mount_root, sync] = project->GetSleeveService()->CreateMountRootFolder(L"Trip", 1);
  ASSERT_TRUE(sync.success_) << sync.message_;
  session.host().folders()->ReloadTree(L"/Trip");
  ASSERT_TRUE(ui::test::WaitForFolderTree(*session.host().folders()));
  ASSERT_EQ(session.host().folders()->CurrentFolderElementId(), mount_root->element_id_);

  const QString raw_root = QStringLiteral(TEST_IMG_PATH) + QStringLiteral("/ci_rawfiles");
  const QString file =
      QDir(raw_root).entryInfoList(QDir::Files, QDir::Name).value(0).absoluteFilePath();
  ASSERT_FALSE(file.isEmpty());
  for (const QJsonObject& params : {QJsonObject{{"paths", QJsonArray{file}}},
                                    QJsonObject{{"folder", raw_root}, {"recursive", false}}}) {
    const auto response = session.Call(QStringLiteral("library.import"), params);
    ASSERT_EQ(ErrorCode(response), AutomationErrorCode::Rejected);
    EXPECT_EQ(response->error->data.toObject().value("error").toString(),
              QStringLiteral("mounted_folder_structure_is_read_only"));
  }

  // No import started, and the project holds no photo.
  EXPECT_EQ(
      session.CallResult(QStringLiteral("tasks.wait"), QJsonObject{{"idle", true}}).value("idle"),
      QJsonValue(true));
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(), 0);
  EXPECT_TRUE(project->GetSleeveService()->ListFolderEntries(L"/Trip").empty());
}

TEST_F(AutomationLibraryCommandsTest, FailedReadAnswersWithTheDatabaseMessageWithoutSql) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "stats_error_project"}})
                   .isEmpty());
  // DuckDB reads the time zone only for a photo: an empty library gives an empty answer.
  const QString import_id =
      session
          .CallResult(QStringLiteral("library.import"),
                      QJsonObject{{"folder", QStringLiteral(TEST_IMG_PATH "/ci_rawfiles")},
                                  {"recursive", false}})
          .value("task_id")
          .toString();
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", import_id}, {"timeout_ms", 600000}});
  const auto failed = session.Call(QStringLiteral("library.stats"),
                                   QJsonObject{{"time_zone", "Mars/Olympus_Mons"}});
  ASSERT_EQ(ErrorCode(failed), AutomationErrorCode::Failed);
  const QString message = failed->error->message;
  EXPECT_TRUE(message.contains(QStringLiteral("Mars/Olympus_Mons"))) << message.toStdString();
  EXPECT_FALSE(message.contains(QStringLiteral("SQL"))) << message.toStdString();
  EXPECT_FALSE(message.contains(QStringLiteral("SELECT"))) << message.toStdString();
}

// Mounted Folder Plan, MF8 (#990): the mount commands answer with the results of the service
// operations that the Collections panel runs.
TEST_F(AutomationLibraryCommandsTest, MountSyncAndUnmountReturnTheServiceResults) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "mounted_folder"}})
                   .isEmpty());
  const QString trip = QDir(Folder()).filePath(QStringLiteral("disk/Trip"));
  WriteJpeg(trip + QStringLiteral("/a.jpg"), 1);
  WriteJpeg(trip + QStringLiteral("/Day1/b.jpg"), 2);

  const QJsonObject mounted =
      session.CallResult(QStringLiteral("library.mount"), QJsonObject{{"path", trip}});
  const int mount_id = mounted.value("mount_id").toInt();
  ASSERT_GT(mount_id, 0);
  EXPECT_GT(mounted.value("folder_id").toInt(), 0);
  const QJsonObject first_scan = mounted.value("scan").toObject();
  EXPECT_EQ(first_scan.value("status").toString(), QStringLiteral("complete"));
  EXPECT_EQ(first_scan.value("new").toInt(), 2);

  const QJsonArray mounts =
      session.CallResult(QStringLiteral("library.mounts")).value("mounts").toArray();
  ASSERT_EQ(mounts.size(), 1);
  const QJsonObject listed = mounts.at(0).toObject();
  EXPECT_EQ(listed.value("mount_id").toInt(), mount_id);
  EXPECT_EQ(listed.value("folder_id").toInt(), mounted.value("folder_id").toInt());
  EXPECT_EQ(QFileInfo(listed.value("path").toString()).canonicalFilePath(),
            QFileInfo(trip).canonicalFilePath());
  EXPECT_EQ(listed.value("state").toString(), QStringLiteral("online"));
  EXPECT_EQ(listed.value("present_count").toInt(), 2);
  EXPECT_EQ(listed.value("missing_count").toInt(), 0);
  EXPECT_TRUE(listed.value("last_scan_at").isString());
  // #1076: the volume values of the Disk section; the first scan reached the volume.
  EXPECT_TRUE(listed.value("volume_name").isString());
  EXPECT_FALSE(listed.value("volume_mount_point").toString().isEmpty());

  // A mount inside the mounted directory is refused with the name of the rule.
  const auto nested = session.Call(QStringLiteral("library.mount"),
                                   QJsonObject{{"path", trip + QStringLiteral("/Day1")}});
  ASSERT_EQ(ErrorCode(nested), AutomationErrorCode::Rejected);
  EXPECT_EQ(nested->error->data.toObject().value("error").toString(),
            QStringLiteral("nested_mount"));

  // library.sync with no mount id scans each mount.
  ASSERT_TRUE(QFile::remove(trip + QStringLiteral("/a.jpg")));
  const QJsonArray scans =
      session.CallResult(QStringLiteral("library.sync")).value("scans").toArray();
  ASSERT_EQ(scans.size(), 1);
  EXPECT_EQ(scans.at(0).toObject().value("mount_id").toInt(), mount_id);
  EXPECT_EQ(scans.at(0).toObject().value("status").toString(), QStringLiteral("complete"));
  EXPECT_EQ(scans.at(0).toObject().value("missing").toInt(), 1);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.mounts"))
                .value("mounts")
                .toArray()
                .at(0)
                .toObject()
                .value("missing_count")
                .toInt(),
            1);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.sync"), QJsonObject{{"mount_id", 99}})),
            AutomationErrorCode::Rejected);

  const QJsonObject unmounted =
      session.CallResult(QStringLiteral("library.unmount"), QJsonObject{{"mount_id", mount_id}});
  EXPECT_EQ(unmounted.value("mount_id").toInt(), mount_id);
  EXPECT_TRUE(unmounted.value("unmounted").toBool());
  EXPECT_TRUE(
      session.CallResult(QStringLiteral("library.mounts")).value("mounts").toArray().isEmpty());
  // The photos stay as ordinary photos.
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(), 2);
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.unmount"),
                                   QJsonObject{{"mount_id", mount_id}})),
            AutomationErrorCode::Rejected);
}

/// The `data.error` of a -32002 (rejected) answer; empty for another answer.
auto RejectedError(const std::optional<AutomationResponse>& response) -> QString {
  if (ErrorCode(response) != AutomationErrorCode::Rejected) {
    return {};
  }
  return response->error->data.toObject().value("error").toString();
}

/// The first mount of library.mounts with `with_ids` true.
auto FirstMountWithIds(InProcessAutomationSession& session) -> QJsonObject {
  return session.CallResult(QStringLiteral("library.mounts"), QJsonObject{{"with_ids", true}})
      .value("mounts")
      .toArray()
      .at(0)
      .toObject();
}

// #1189: library.mount and library.sync with 'wait' false answer with the task of the scan, and
// library.mounts shows the scan state, the watch, and the element ids.
TEST_F(AutomationLibraryCommandsTest, MountAndSyncWithoutWaitReturnTheTaskOfTheScan) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "mount_no_wait"}})
                   .isEmpty());
  const QString trip = QDir(Folder()).filePath(QStringLiteral("disk/Trip"));
  WriteJpeg(trip + QStringLiteral("/a.jpg"), 1);
  WriteJpeg(trip + QStringLiteral("/Day1/b.jpg"), 2);

  const QJsonObject mounted  = session.CallResult(QStringLiteral("library.mount"),
                                                  QJsonObject{{"path", trip}, {"wait", false}});
  const int         mount_id = mounted.value("mount_id").toInt();
  ASSERT_GT(mount_id, 0);
  EXPECT_GT(mounted.value("folder_id").toInt(), 0);
  EXPECT_FALSE(mounted.contains("scan"));
  const QString task_id = mounted.value("task_id").toString();
  ASSERT_FALSE(task_id.isEmpty());
  const QJsonObject first_scan = session.CallResult(
      QStringLiteral("tasks.wait"), QJsonObject{{"task_id", task_id}, {"timeout_ms", 600000}});
  EXPECT_EQ(first_scan.value("kind").toString(), QStringLiteral("mountScan"));
  EXPECT_EQ(first_scan.value("state").toString(), QStringLiteral("succeeded"));
  EXPECT_EQ(session
                .CallResult(QStringLiteral("library.mounts.wait_idle"),
                            QJsonObject{{"timeout_ms", 60000}})
                .value("idle"),
            QJsonValue(true));

  const QJsonObject listed = FirstMountWithIds(session);
  EXPECT_EQ(listed.value("scan").toString(), QStringLiteral("idle"));
  EXPECT_TRUE(listed.value("watched").isBool());
  EXPECT_EQ(listed.value("present_element_ids").toArray().size(), 2);
  EXPECT_TRUE(listed.value("missing_element_ids").toArray().isEmpty());
  const QJsonObject without_ids = session.CallResult(QStringLiteral("library.mounts"))
                                      .value("mounts")
                                      .toArray()
                                      .at(0)
                                      .toObject();
  EXPECT_FALSE(without_ids.contains("present_element_ids"));
  EXPECT_EQ(without_ids.value("scan").toString(), QStringLiteral("idle"));

  const QJsonArray tasks = session
                               .CallResult(QStringLiteral("library.sync"),
                                           QJsonObject{{"mount_id", mount_id}, {"wait", false}})
                               .value("tasks")
                               .toArray();
  ASSERT_EQ(tasks.size(), 1);
  EXPECT_EQ(tasks.at(0).toObject().value("mount_id").toInt(), mount_id);
  const QString sync_task = tasks.at(0).toObject().value("task_id").toString();
  ASSERT_FALSE(sync_task.isEmpty());
  EXPECT_NE(sync_task, task_id);
  EXPECT_EQ(session
                .CallResult(QStringLiteral("tasks.wait"),
                            QJsonObject{{"task_id", sync_task}, {"timeout_ms", 600000}})
                .value("state")
                .toString(),
            QStringLiteral("succeeded"));

  EXPECT_EQ(RejectedError(session.Call(QStringLiteral("library.sync"),
                                       QJsonObject{{"mount_id", 99}, {"wait", false}})),
            QStringLiteral("unknown_mount"));
  EXPECT_EQ(RejectedError(session.Call(
                QStringLiteral("library.mount"),
                QJsonObject{{"path", trip + QStringLiteral("/missing")}, {"wait", false}})),
            QStringLiteral("directory_unreachable"));
}

// #1189: Locate Folder, Locate, and Remove Missing Photos answer with the results of the service
// operations and with the named refusals of MountService.
TEST_F(AutomationLibraryCommandsTest, LocateAndRemoveMissingReturnTheServiceResults) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "mount_locate"}})
                   .isEmpty());
  const QString disk = QDir(Folder()).filePath(QStringLiteral("disk"));
  const QString trip = disk + QStringLiteral("/Trip");
  WriteJpeg(trip + QStringLiteral("/a.jpg"), 1);
  WriteJpeg(trip + QStringLiteral("/Day1/b.jpg"), 2);
  WriteJpeg(disk + QStringLiteral("/Other/c.jpg"), 3);
  const int mount_id =
      session.CallResult(QStringLiteral("library.mount"), QJsonObject{{"path", trip}})
          .value("mount_id")
          .toInt();
  ASSERT_GT(mount_id, 0);
  ASSERT_GT(session
                .CallResult(QStringLiteral("library.mount"),
                            QJsonObject{{"path", disk + QStringLiteral("/Other")}})
                .value("mount_id")
                .toInt(),
            0);

  // Locate Folder: a copy of the directory at a new location (the watcher keeps handles on the
  // old one); each photo keeps its element there.
  const QString moved = disk + QStringLiteral("/TripMoved");
  WriteJpeg(moved + QStringLiteral("/a.jpg"), 1);
  WriteJpeg(moved + QStringLiteral("/Day1/b.jpg"), 2);
  const QJsonObject located = session.CallResult(
      QStringLiteral("library.mount.locate"), QJsonObject{{"mount_id", mount_id}, {"path", moved}});
  EXPECT_EQ(located.value("mount_id").toInt(), mount_id);
  const QJsonObject scan = located.value("scan").toObject();
  EXPECT_EQ(scan.value("status").toString(), QStringLiteral("complete"));
  EXPECT_EQ(scan.value("new").toInt(), 0);
  EXPECT_EQ(scan.value("missing").toInt(), 0);
  EXPECT_EQ(QFileInfo(FirstMountWithIds(session).value("path").toString()).canonicalFilePath(),
            QFileInfo(moved).canonicalFilePath());
  EXPECT_EQ(RejectedError(session.Call(QStringLiteral("library.mount.locate"),
                                       QJsonObject{{"mount_id", 99}, {"path", moved}})),
            QStringLiteral("unknown_mount"));
  EXPECT_EQ(RejectedError(session.Call(
                QStringLiteral("library.mount.locate"),
                QJsonObject{{"mount_id", mount_id}, {"path", disk + QStringLiteral("/Gone")}})),
            QStringLiteral("directory_unreachable"));
  EXPECT_EQ(RejectedError(session.Call(
                QStringLiteral("library.mount.locate"),
                QJsonObject{{"mount_id", mount_id}, {"path", disk + QStringLiteral("/Other")}})),
            QStringLiteral("nested_mount"));

  // b.jpg moves out of the view of the scan: its photo is missing.
  const QJsonArray present = FirstMountWithIds(session).value("present_element_ids").toArray();
  ASSERT_EQ(present.size(), 2);
  ASSERT_TRUE(QFile::rename(moved + QStringLiteral("/Day1/b.jpg"),
                            Folder() + QStringLiteral("/b_outside.jpg")));
  ASSERT_EQ(session.CallResult(QStringLiteral("library.sync"), QJsonObject{{"mount_id", mount_id}})
                .value("scans")
                .toArray()
                .at(0)
                .toObject()
                .value("missing")
                .toInt(),
            1);
  const QJsonArray missing = FirstMountWithIds(session).value("missing_element_ids").toArray();
  ASSERT_EQ(missing.size(), 1);
  const int  b_id = missing.at(0).toInt();
  const int  a_id = present.at(0).toInt() == b_id ? present.at(1).toInt() : present.at(0).toInt();

  // The refusals of Locate.
  const auto locate_photo = [&session](int element_id, const QString& path) {
    return session.Call(QStringLiteral("library.mount.locate_photo"),
                        QJsonObject{{"element_id", element_id}, {"path", path}});
  };
  EXPECT_EQ(RejectedError(locate_photo(a_id, moved + QStringLiteral("/a.jpg"))),
            QStringLiteral("photo_is_not_missing"));
  EXPECT_EQ(RejectedError(locate_photo(b_id, Folder() + QStringLiteral("/b_outside.jpg"))),
            QStringLiteral("file_outside_mount"));
  QFile notes(moved + QStringLiteral("/notes.txt"));
  ASSERT_TRUE(notes.open(QIODevice::WriteOnly));
  notes.write("not an image");
  notes.close();
  EXPECT_EQ(RejectedError(locate_photo(b_id, notes.fileName())),
            QStringLiteral("file_is_not_listed"));
  EXPECT_EQ(RejectedError(locate_photo(b_id, moved + QStringLiteral("/a.jpg"))),
            QStringLiteral("file_has_photo"));
  EXPECT_EQ(RejectedError(locate_photo(b_id, moved + QStringLiteral("/Day2/none.jpg"))),
            QStringLiteral("file_unreadable"));

  // Locate takes a file in a directory that the last scan did not see.
  ASSERT_TRUE(QDir().mkpath(moved + QStringLiteral("/Day2")));
  ASSERT_TRUE(QFile::rename(Folder() + QStringLiteral("/b_outside.jpg"),
                            moved + QStringLiteral("/Day2/b.jpg")));
  const QJsonObject photo = session.CallResult(
      QStringLiteral("library.mount.locate_photo"),
      QJsonObject{{"element_id", b_id}, {"path", moved + QStringLiteral("/Day2/b.jpg")}});
  EXPECT_EQ(photo.value("element_id").toInt(), b_id);
  EXPECT_TRUE(photo.value("located").toBool());
  EXPECT_EQ(FirstMountWithIds(session).value("missing_count").toInt(), 0);

  // Remove Missing Photos removes only the missing photo.
  ASSERT_TRUE(QFile::remove(moved + QStringLiteral("/a.jpg")));
  session.CallResult(QStringLiteral("library.sync"), QJsonObject{{"mount_id", mount_id}});
  const QJsonObject removed = session.CallResult(QStringLiteral("library.mount.remove_missing"),
                                                 QJsonObject{{"mount_id", mount_id}});
  EXPECT_EQ(removed.value("mount_id").toInt(), mount_id);
  ASSERT_EQ(removed.value("removed_element_ids").toArray().size(), 1);
  EXPECT_EQ(removed.value("removed_element_ids").toArray().at(0).toInt(), a_id);
  EXPECT_EQ(removed.value("removed_image_ids").toArray().size(), 1);
  const QJsonObject after = FirstMountWithIds(session);
  ASSERT_EQ(after.value("present_element_ids").toArray().size(), 1);
  EXPECT_EQ(after.value("present_element_ids").toArray().at(0).toInt(), b_id);
  EXPECT_TRUE(after.value("missing_element_ids").toArray().isEmpty());
  EXPECT_EQ(RejectedError(session.Call(QStringLiteral("library.mount.remove_missing"),
                                       QJsonObject{{"mount_id", 99}})),
            QStringLiteral("unknown_mount"));
}

// #1189: tasks.cancel cancels a queued scan, and library.mounts.wait_idle waits for the scans that
// a hold keeps queued.
TEST_F(AutomationLibraryCommandsTest, CancelOfAQueuedScanAndWaitIdleDuringAHold) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "mount_cancel"}})
                   .isEmpty());
  const QString trip = QDir(Folder()).filePath(QStringLiteral("disk/Trip"));
  WriteJpeg(trip + QStringLiteral("/a.jpg"), 1);
  const QJsonObject mounted =
      session.CallResult(QStringLiteral("library.mount"), QJsonObject{{"path", trip}});
  const int mount_id = mounted.value("mount_id").toInt();
  ASSERT_GT(mount_id, 0);
  ASSERT_EQ(session
                .CallResult(QStringLiteral("library.mounts.wait_idle"),
                            QJsonObject{{"timeout_ms", 60000}})
                .value("idle"),
            QJsonValue(true));

  // An import or a delete holds the scans; a Synchronize request waits in a queued task.
  auto              hold = session.host().mount_scans()->Hold();
  const QJsonObject requested =
      session
          .CallResult(QStringLiteral("library.sync"),
                      QJsonObject{{"mount_id", mount_id}, {"wait", false}})
          .value("tasks")
          .toArray()
          .at(0)
          .toObject();
  const QString task_id = requested.value("task_id").toString();
  ASSERT_FALSE(task_id.isEmpty());
  EXPECT_EQ(FirstMountWithIds(session).value("scan").toString(), QStringLiteral("queued"));
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.mounts.wait_idle"),
                                   QJsonObject{{"timeout_ms", 300}})),
            AutomationErrorCode::Timeout);

  const QJsonObject canceled =
      session.CallResult(QStringLiteral("tasks.cancel"), QJsonObject{{"task_id", task_id}});
  EXPECT_EQ(canceled.value("task_id").toString(), task_id);
  EXPECT_EQ(canceled.value("state").toString(), QStringLiteral("canceled"));
  EXPECT_EQ(FirstMountWithIds(session).value("scan").toString(), QStringLiteral("idle"));
  // A finished task is returned unchanged.
  EXPECT_EQ(session.CallResult(QStringLiteral("tasks.cancel"), QJsonObject{{"task_id", task_id}})
                .value("state")
                .toString(),
            QStringLiteral("canceled"));
  hold.Release();
  EXPECT_EQ(session
                .CallResult(QStringLiteral("library.mounts.wait_idle"),
                            QJsonObject{{"timeout_ms", 60000}})
                .value("idle"),
            QJsonValue(true));

  // A task without a cancel, and an unknown id.
  ui::BackgroundTaskSnapshot fixed;
  fixed.kind_            = ui::BackgroundTaskKind::MountScan;
  fixed.state_           = ui::BackgroundTaskState::Running;
  fixed.cancelable_      = false;
  const QString fixed_id = session.host().background_tasks()->RegisterTask(fixed);
  EXPECT_EQ(RejectedError(
                session.Call(QStringLiteral("tasks.cancel"), QJsonObject{{"task_id", fixed_id}})),
            QStringLiteral("not_cancelable"));
  session.host().background_tasks()->FinishTask(fixed_id, ui::BackgroundTaskState::Succeeded);
  const auto unknown =
      session.Call(QStringLiteral("tasks.cancel"), QJsonObject{{"task_id", "bgtask-999"}});
  ASSERT_EQ(ErrorCode(unknown), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(unknown->error->data.toObject().value("pointer").toString(),
            QStringLiteral("/task_id"));
}

// #1189: library.volumes.arrived returns the card of the Disk section.
TEST_F(AutomationLibraryCommandsTest, VolumesArrivedReturnsTheCardOfTheDiskSection) {
  InProcessAutomationSession session;
  EXPECT_EQ(ErrorCode(session.Call(QStringLiteral("library.volumes.arrived"))),
            AutomationErrorCode::NotReady);
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "volume_card"}})
                   .isEmpty());
  EXPECT_TRUE(
      session.CallResult(QStringLiteral("library.volumes.arrived")).value("volume").isNull());

  const QString card_root = QDir(Folder()).filePath(QStringLiteral("CARD"));
  ASSERT_TRUE(QDir().mkpath(card_root + QStringLiteral("/DCIM")));
  session.host().folders()->SetArrivedVolume(QStringLiteral("CARD"), card_root, true,
                                             QStringLiteral("serial-1"));
  const QJsonObject volume =
      session.CallResult(QStringLiteral("library.volumes.arrived")).value("volume").toObject();
  EXPECT_EQ(volume.value("name").toString(), QStringLiteral("CARD"));
  EXPECT_EQ(QFileInfo(volume.value("mount_point").toString()).canonicalFilePath(),
            QFileInfo(card_root).canonicalFilePath());
  EXPECT_TRUE(volume.value("dcim").toBool());
  EXPECT_EQ(volume.value("identity").toString(), QStringLiteral("serial-1"));

  session.host().folders()->DismissArrivedVolume();
  EXPECT_TRUE(
      session.CallResult(QStringLiteral("library.volumes.arrived")).value("volume").isNull());
}

// Sleeve Node Cache Plan SN3: library.folders lists the whole tree from one tree read, each
// folder after its parent, with the id of the parent and its depth below the root.
TEST_F(AutomationLibraryCommandsTest, FoldersListsEachFolderAfterItsParentWithParentIdAndDepth) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "folder_tree"}})
                   .isEmpty());
  const auto project = session.host().project()->handler().project();
  ASSERT_NE(project, nullptr);
  auto             sleeve  = project->GetSleeveService();
  const auto       trip    = sleeve->CreateFolder(L"/", L"Trip").first->element_id_;
  const auto       day     = sleeve->CreateFolder(L"/Trip", L"Day 1").first->element_id_;
  const auto       selects = sleeve->CreateFolder(L"/Trip/Day 1", L"Selects").first->element_id_;
  const auto       archive = sleeve->CreateFolder(L"/", L"Archive").first->element_id_;
  const auto       root_id = sleeve->ResolveFolder(L"/")->element_id_;

  const QJsonArray folders =
      session.CallResult(QStringLiteral("library.folders")).value("folders").toArray();
  struct Row {
    double  folder_id;
    double  parent_id;
    QString path;
    int     depth;
  };
  std::vector<Row> rows;
  for (const auto& value : folders) {
    const auto folder = value.toObject();
    rows.push_back({folder.value("folder_id").toDouble(), folder.value("parent_id").toDouble(),
                    folder.value("path").toString(), folder.value("depth").toInt()});
  }
  ASSERT_EQ(rows.size(), 5u);
  EXPECT_EQ(rows[0].folder_id, static_cast<double>(root_id));
  EXPECT_EQ(rows[0].depth, 0);
  const auto expect_row = [&rows](std::size_t index, sl_element_id_t id, sl_element_id_t parent,
                                  int depth) {
    EXPECT_EQ(rows[index].folder_id, static_cast<double>(id)) << rows[index].path.toStdString();
    EXPECT_EQ(rows[index].parent_id, static_cast<double>(parent)) << rows[index].path.toStdString();
    EXPECT_EQ(rows[index].depth, depth) << rows[index].path.toStdString();
  };
  expect_row(1, trip, root_id, 1);
  expect_row(2, day, trip, 2);
  expect_row(3, selects, day, 3);
  expect_row(4, archive, root_id, 1);
}

/// The `data.error` of a -32002 answer, or an empty text for another answer.
auto RefusalName(const std::optional<AutomationResponse>& response) -> QString {
  if (ErrorCode(response) != AutomationErrorCode::Rejected) {
    return {};
  }
  return response->error->data.toObject().value("error").toString();
}

/// The path of each folder of library.folders, in its order.
auto FolderPaths(InProcessAutomationSession& session) -> QStringList {
  QStringList paths;
  for (const auto& value :
       session.CallResult(QStringLiteral("library.folders")).value("folders").toArray()) {
    paths.push_back(value.toObject().value("path").toString());
  }
  return paths;
}

auto PhotoTotal(InProcessAutomationSession& session, double folder_id) -> int {
  return session.CallResult(QStringLiteral("library.list"), QJsonObject{{"folder_id", folder_id}})
      .value("total")
      .toInt();
}

/// The sorted element ids of @p values.
auto SortedIds(const QJsonArray& values) -> std::vector<double> {
  std::vector<double> ids;
  for (const auto& value : values) {
    ids.push_back(value.toDouble());
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

/// Imports the files @p paths into the folder @p folder_id and waits for the import.
void ImportInto(InProcessAutomationSession& session, const QStringList& paths, double folder_id) {
  const QString task_id = session
                              .CallResult(QStringLiteral("library.import"),
                                          QJsonObject{{"paths", QJsonArray::fromStringList(paths)},
                                                      {"folder_id", folder_id}})
                              .value("task_id")
                              .toString();
  ASSERT_FALSE(task_id.isEmpty());
  EXPECT_EQ(session
                .CallResult(QStringLiteral("tasks.wait"),
                            QJsonObject{{"task_id", task_id}, {"timeout_ms", 600000}})
                .value("state")
                .toString(),
            QStringLiteral("succeeded"));
}

// #1190: the folder commands change the tree through the FolderController edits and answer with
// the folder as library.folders lists it.
TEST_F(AutomationLibraryCommandsTest, FolderCommandsChangeTheTreeAndReturnTheFolder) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "folder_edits"}})
                   .isEmpty());
  const QJsonObject trip    = session.CallResult(QStringLiteral("library.folder.create"),
                                                 QJsonObject{{"parent_id", 0}, {"name", "Trip"}});
  const double      trip_id = trip.value("folder_id").toDouble();
  ASSERT_GT(trip_id, 0);
  EXPECT_EQ(trip.value("parent_id").toDouble(), 0);
  EXPECT_EQ(trip.value("name").toString(), QStringLiteral("Trip"));
  EXPECT_EQ(trip.value("path").toString(), QStringLiteral("/Trip"));

  // The name is trimmed; the result holds the stored name.
  const QJsonObject day =
      session.CallResult(QStringLiteral("library.folder.create"),
                         QJsonObject{{"parent_id", trip_id}, {"name", "  Day 1 "}});
  const double day_id = day.value("folder_id").toDouble();
  EXPECT_EQ(day.value("parent_id").toDouble(), trip_id);
  EXPECT_EQ(day.value("name").toString(), QStringLiteral("Day 1"));
  EXPECT_EQ(day.value("path").toString(), QStringLiteral("/Trip/Day 1"));

  const QJsonObject renamed =
      session.CallResult(QStringLiteral("library.folder.rename"),
                         QJsonObject{{"folder_id", day_id}, {"name", "Day One"}});
  EXPECT_EQ(renamed.value("folder_id").toDouble(), day_id);
  EXPECT_EQ(renamed.value("parent_id").toDouble(), trip_id);
  EXPECT_EQ(renamed.value("path").toString(), QStringLiteral("/Trip/Day One"));
  // A rename to the current name changes nothing.
  EXPECT_EQ(session
                .CallResult(QStringLiteral("library.folder.rename"),
                            QJsonObject{{"folder_id", day_id}, {"name", "Day One"}})
                .value("path")
                .toString(),
            QStringLiteral("/Trip/Day One"));

  const QJsonObject moved = session.CallResult(
      QStringLiteral("library.folder.move"), QJsonObject{{"folder_id", day_id}, {"parent_id", 0}});
  EXPECT_EQ(moved.value("folder_id").toDouble(), day_id);
  EXPECT_EQ(moved.value("parent_id").toDouble(), 0);
  EXPECT_EQ(moved.value("path").toString(), QStringLiteral("/Day One"));
  // A move to the current parent changes nothing.
  EXPECT_EQ(session
                .CallResult(QStringLiteral("library.folder.move"),
                            QJsonObject{{"folder_id", day_id}, {"parent_id", 0}})
                .value("path")
                .toString(),
            QStringLiteral("/Day One"));
  EXPECT_EQ(FolderPaths(session), (QStringList{"/", "/Trip", "/Day One"}));

  const QJsonObject deleted = session.CallResult(QStringLiteral("library.folder.delete"),
                                                 QJsonObject{{"folder_id", trip_id}});
  EXPECT_EQ(deleted.value("folder_id").toDouble(), trip_id);
  EXPECT_TRUE(deleted.value("deleted").toBool());
  EXPECT_EQ(FolderPaths(session), (QStringList{"/", "/Day One"}));
}

// #1190: each refusal of a folder edit answers -32002 with its data.error and changes nothing.
TEST_F(AutomationLibraryCommandsTest, FolderEditRefusalsAnswerTheNamedErrorAndChangeNothing) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "folder_refusals"}})
                   .isEmpty());
  const auto create = [&session](double parent_id, const QString& name) {
    return session.Call(QStringLiteral("library.folder.create"),
                        QJsonObject{{"parent_id", parent_id}, {"name", name}});
  };
  const double a_id =
      create(0, QStringLiteral("A"))->result.toObject().value("folder_id").toDouble();
  const double inner_id =
      create(a_id, QStringLiteral("Inner"))->result.toObject().value("folder_id").toDouble();
  const double b_id =
      create(0, QStringLiteral("B"))->result.toObject().value("folder_id").toDouble();
  ASSERT_GT(a_id, 0);
  ASSERT_GT(inner_id, 0);
  ASSERT_GT(b_id, 0);
  // The same name under another parent is accepted.
  EXPECT_EQ(create(a_id, QStringLiteral("B"))->result.toObject().value("path").toString(),
            QStringLiteral("/A/B"));
  const auto project = session.host().project()->handler().project();
  ASSERT_NE(project, nullptr);
  auto [mount_root, sync] = project->GetSleeveService()->CreateMountRootFolder(L"Trip", 1);
  ASSERT_TRUE(sync.success_) << sync.message_;
  const double      mount_root_id = static_cast<double>(mount_root->element_id_);
  const QStringList tree_before   = FolderPaths(session);

  for (const QString& name : {QString(), QStringLiteral("   "), QStringLiteral("."),
                              QStringLiteral(".."), QStringLiteral("x/y"), QStringLiteral("x\\y"),
                              QStringLiteral("tab\there"), QString(QChar(0x7F))}) {
    EXPECT_EQ(RefusalName(create(0, name)), QStringLiteral("invalid_folder_name"))
        << name.toStdString();
    EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.rename"),
                                       QJsonObject{{"folder_id", b_id}, {"name", name}})),
              QStringLiteral("invalid_folder_name"))
        << name.toStdString();
  }

  // A sibling has the name.
  EXPECT_EQ(RefusalName(create(0, QStringLiteral("A"))), QStringLiteral("folder_name_taken"));
  EXPECT_EQ(RefusalName(create(0, QStringLiteral(" A "))), QStringLiteral("folder_name_taken"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.rename"),
                                     QJsonObject{{"folder_id", b_id}, {"name", "A"}})),
            QStringLiteral("folder_name_taken"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.move"),
                                     QJsonObject{{"folder_id", b_id}, {"parent_id", a_id}})),
            QStringLiteral("folder_name_taken"));

  // An id that no folder has.
  for (const QJsonObject& params :
       {QJsonObject{{"folder_id", 999999}, {"name", "X"}}, QJsonObject{{"folder_id", 999999}}}) {
    const QString method = params.contains("name") ? QStringLiteral("library.folder.rename")
                                                   : QStringLiteral("library.folder.delete");
    EXPECT_EQ(RefusalName(session.Call(method, params)), QStringLiteral("unknown_folder"))
        << method.toStdString();
  }
  EXPECT_EQ(RefusalName(create(999999, QStringLiteral("X"))), QStringLiteral("unknown_folder"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.move"),
                                     QJsonObject{{"folder_id", b_id}, {"parent_id", 999999}})),
            QStringLiteral("unknown_folder"));

  // The root does not change.
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.rename"),
                                     QJsonObject{{"folder_id", 0}, {"name", "Root"}})),
            QStringLiteral("root_folder_cannot_change"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.move"),
                                     QJsonObject{{"folder_id", 0}, {"parent_id", a_id}})),
            QStringLiteral("root_folder_cannot_change"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.delete"),
                                     QJsonObject{{"folder_id", 0}})),
            QStringLiteral("root_folder_cannot_change"));

  // A move into the folder itself or into a descendant.
  for (const double parent_id : {a_id, inner_id}) {
    EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.move"),
                                       QJsonObject{{"folder_id", a_id}, {"parent_id", parent_id}})),
              QStringLiteral("move_into_own_subtree"))
        << parent_id;
  }

  // The structure of a mounted folder follows its disk directory.
  const QString mounted = QStringLiteral("mounted_folder_structure_is_read_only");
  EXPECT_EQ(RefusalName(create(mount_root_id, QStringLiteral("New"))), mounted);
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.rename"),
                                     QJsonObject{{"folder_id", mount_root_id}, {"name", "Japan"}})),
            mounted);
  EXPECT_EQ(
      RefusalName(session.Call(QStringLiteral("library.folder.move"),
                               QJsonObject{{"folder_id", b_id}, {"parent_id", mount_root_id}})),
      mounted);
  EXPECT_EQ(
      RefusalName(session.Call(QStringLiteral("library.folder.move"),
                               QJsonObject{{"folder_id", mount_root_id}, {"parent_id", a_id}})),
      mounted);
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.folder.delete"),
                                     QJsonObject{{"folder_id", mount_root_id}})),
            mounted);

  EXPECT_EQ(FolderPaths(session), tree_before);
}

// #1190: library.link adds photos to a folder and reports the photos that it already held; an
// import and a delete with folder_id use that folder instead of the current folder.
TEST_F(AutomationLibraryCommandsTest, LinkImportAndDeleteWithFolderIdUseThatFolder) {
  InProcessAutomationSession session;
  ASSERT_FALSE(session
                   .CallResult(QStringLiteral("project.create"),
                               QJsonObject{{"folder", Folder()}, {"name", "folder_membership"}})
                   .isEmpty());
  const double album_id = session
                              .CallResult(QStringLiteral("library.folder.create"),
                                          QJsonObject{{"parent_id", 0}, {"name", "Album"}})
                              .value("folder_id")
                              .toDouble();
  const double other_id = session
                              .CallResult(QStringLiteral("library.folder.create"),
                                          QJsonObject{{"parent_id", 0}, {"name", "Other"}})
                              .value("folder_id")
                              .toDouble();
  ASSERT_GT(album_id, 0);
  ASSERT_GT(other_id, 0);

  const QString disk = QDir(Folder()).filePath(QStringLiteral("disk"));
  WriteJpeg(disk + QStringLiteral("/a.jpg"), 1);
  WriteJpeg(disk + QStringLiteral("/b.jpg"), 2);
  WriteJpeg(disk + QStringLiteral("/more/c.jpg"), 3);
  ImportInto(session, {disk + QStringLiteral("/a.jpg"), disk + QStringLiteral("/b.jpg")}, album_id);
  EXPECT_EQ(PhotoTotal(session, album_id), 2);
  EXPECT_EQ(PhotoTotal(session, other_id), 0);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(), 2);

  // A folder import with folder_id.
  const QString folder_task =
      session
          .CallResult(QStringLiteral("library.import"),
                      QJsonObject{{"folder", disk + QStringLiteral("/more")},
                                  {"recursive", true},
                                  {"folder_id", other_id}})
          .value("task_id")
          .toString();
  ASSERT_FALSE(folder_task.isEmpty());
  session.CallResult(QStringLiteral("tasks.wait"),
                     QJsonObject{{"task_id", folder_task}, {"timeout_ms", 600000}});
  EXPECT_EQ(PhotoTotal(session, other_id), 1);
  EXPECT_EQ(PhotoTotal(session, album_id), 2);
  EXPECT_EQ(
      RefusalName(session.Call(QStringLiteral("library.import"),
                               QJsonObject{{"paths", QJsonArray{disk + QStringLiteral("/a.jpg")}},
                                           {"folder_id", 999999}})),
      QStringLiteral("unknown_folder"));

  QJsonArray album_items =
      session.CallResult(QStringLiteral("library.list"), QJsonObject{{"folder_id", album_id}})
          .value("items")
          .toArray();
  ASSERT_EQ(album_items.size(), 2);
  const double      first  = album_items.at(0).toObject().value("element_id").toDouble();
  const double      second = album_items.at(1).toObject().value("element_id").toDouble();

  const QJsonObject linked =
      session.CallResult(QStringLiteral("library.link"),
                         QJsonObject{{"element_ids", QJsonArray{first}}, {"folder_id", other_id}});
  EXPECT_EQ(SortedIds(linked.value("linked_ids").toArray()), std::vector<double>{first});
  EXPECT_TRUE(linked.value("already_linked_ids").toArray().isEmpty());
  const QJsonObject again = session.CallResult(
      QStringLiteral("library.link"),
      QJsonObject{{"element_ids", QJsonArray{first, second}}, {"folder_id", other_id}});
  EXPECT_EQ(SortedIds(again.value("linked_ids").toArray()), std::vector<double>{second});
  EXPECT_EQ(SortedIds(again.value("already_linked_ids").toArray()), std::vector<double>{first});
  EXPECT_TRUE(again.value("failed_ids").toArray().isEmpty());
  EXPECT_EQ(PhotoTotal(session, other_id), 3);
  // Every photo is in the root already; an unknown folder and a mounted folder refuse a link.
  EXPECT_EQ(
      RefusalName(session.Call(QStringLiteral("library.link"),
                               QJsonObject{{"element_ids", QJsonArray{first}}, {"folder_id", 0}})),
      QStringLiteral("root_folder_cannot_change"));
  EXPECT_EQ(RefusalName(session.Call(
                QStringLiteral("library.link"),
                QJsonObject{{"element_ids", QJsonArray{first}}, {"folder_id", 999999}})),
            QStringLiteral("unknown_folder"));
  const auto project = session.host().project()->handler().project();
  ASSERT_NE(project, nullptr);
  auto [mount_root, sync] = project->GetSleeveService()->CreateMountRootFolder(L"Trip", 1);
  ASSERT_TRUE(sync.success_) << sync.message_;
  EXPECT_EQ(RefusalName(session.Call(
                QStringLiteral("library.link"),
                QJsonObject{{"element_ids", QJsonArray{first}},
                            {"folder_id", static_cast<double>(mount_root->element_id_)}})),
            QStringLiteral("mounted_folder_structure_is_read_only"));

  // A delete from the album 'Album' while the root is the current folder: the photo stays in
  // the project and in 'Other'.
  const QJsonObject removed = session.CallResult(
      QStringLiteral("library.delete"),
      QJsonObject{{"element_ids", QJsonArray{first}}, {"scope", "album"}, {"folder_id", album_id}});
  EXPECT_EQ(SortedIds(removed.value("deleted_ids").toArray()), std::vector<double>{first});
  EXPECT_EQ(PhotoTotal(session, album_id), 1);
  EXPECT_EQ(PhotoTotal(session, other_id), 3);
  EXPECT_EQ(session.CallResult(QStringLiteral("library.list")).value("total").toInt(), 3);

  const auto project_scope =
      session.Call(QStringLiteral("library.delete"), QJsonObject{{"element_ids", QJsonArray{first}},
                                                                 {"scope", "project"},
                                                                 {"folder_id", album_id}});
  ASSERT_EQ(ErrorCode(project_scope), AutomationErrorCode::InvalidParams);
  EXPECT_EQ(project_scope->error->data.toObject().value("pointer").toString(),
            QStringLiteral("/folder_id"));
  EXPECT_EQ(RefusalName(session.Call(QStringLiteral("library.delete"),
                                     QJsonObject{{"element_ids", QJsonArray{second}},
                                                 {"scope", "album"},
                                                 {"folder_id", 999999}})),
            QStringLiteral("unknown_folder"));
  EXPECT_EQ(PhotoTotal(session, album_id), 1);
}

}  // namespace
}  // namespace alcedo::automation
