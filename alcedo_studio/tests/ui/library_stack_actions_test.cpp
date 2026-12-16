// Copyright 2026 Alcedo Studio contributors
// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QSignalSpy>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>

#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/adjustment_transfer_apply_coordinator.hpp"
#include "ui/photo_stack_project_fixture.hpp"

namespace alcedo::ui::test {
namespace {
class LibraryStackActionsTest : public PhotoStackProjectFixture {
 protected:
  std::string stack;
  void        SetUp() override {
    PhotoStackProjectFixture::SetUp();
    ASSERT_TRUE(host->photo_stacks()->Start(Create()).isEmpty());
    Wait();
    stack = result->change.stack_id;
    host->library()->SetStackDisplayEnabled(true);
    ASSERT_TRUE(WaitForLibraryQuery(*host));
  }
  auto Until(const std::function<bool()>& ready) -> bool {
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 15000) ProcessEvents(10);
    return ready();
  }
  auto Selection() -> LibrarySelection* { return host->library()->selection(); }
  auto EditorListIds() -> std::vector<sl_element_id_t> {
    std::vector<sl_element_id_t> ids;
    for (const auto& item : host->library()->editor_photos().model().items())
      ids.push_back(item.element_id);
    return ids;
  }
  auto Rows() -> std::vector<SearchResultRow> {
    return host->project()->handler().project()->GetAlbumBrowseService()->ReadAlbumFileRows(files);
  }
  auto Item(size_t index) -> QVariantMap {
    const auto rows = Rows();
    return {{"elementId", files[index]},
            {"imageId", rows[index].image_id_},
            {"fileName", QString::fromStdString(rows[index].file_name_)}};
  }
  auto Fragment(const std::string& camera = "") -> AlbumStackFragmentKey {
    for (const auto& [offset, page] : host->library_display()->pages())
      for (const auto& item : page)
        if (item.identity.fragment.stack_id == stack &&
            (camera.empty() || item.identity.fragment.group_key == AlbumGroupKey{camera}))
          return item.identity.fragment;
    ADD_FAILURE() << "Missing stack fragment";
    return {};
  }
  void NikonOnly() {
    host->stats()->ToggleStatsFilter("camera", "Nikon");
    ASSERT_TRUE(WaitForLibraryQuery(*host));
    ASSERT_EQ(host->library()->TotalCount(), 2);
    ASSERT_EQ(host->library_display()->DisplayCount(), 1);
  }
};

TEST_F(LibraryStackActionsTest, CollapsedCoverRatingChangesOnlyTheExplicitlySelectedFile) {
  Selection()->Replace(QVariantList{Item(0)});
  const auto targets = host->library_mutations()->ResolveTargets(Item(0));
  ASSERT_EQ(targets.size(), 1);
  ASSERT_TRUE(host->library_mutations()->RateTargets(targets, 5).value("success").toBool());
  const auto rows = Rows();
  EXPECT_EQ(rows[0].rating_, 5);
  EXPECT_EQ(rows[1].rating_, 0);
  EXPECT_EQ(rows[2].rating_, 0);
}

TEST_F(LibraryStackActionsTest, SelectAllIncludesCollapsedMatchingMembersButExcludesNonMatches) {
  NikonOnly();
  EXPECT_EQ(host->library()->model().count(), 1);
  host->library()->SelectAllInCurrentView();
  ASSERT_TRUE(Until([&] { return Selection()->SelectedCount() == 2; }));
  EXPECT_EQ(Selection()->SelectedElementIds(), (std::vector{files[1], files[2]}));
  ASSERT_TRUE(Until([&] { return Selection()->HiddenSelectedCount() == 1; }));
  EXPECT_EQ(Selection()->OutsideResultCount(), 0);
}

TEST_F(LibraryStackActionsTest, WholeStackSelectionIsExplicitAndReportsOutsideResultCount) {
  NikonOnly();
  host->library()->SelectEntireStack(stack);
  ASSERT_TRUE(Until([&] {
    return Selection()->SelectedCount() == 3 && Selection()->OutsideResultCount() == 1 &&
           Selection()->HiddenSelectedCount() == 1;
  }));
  const auto targets = host->library_mutations()->ResolveTargets(Item(1));
  EXPECT_EQ(targets.size(), 3);
  host->export_queue()->AddTargets(targets);
  EXPECT_EQ(host->export_queue()->Count(), 3);
  host->library()->SelectMatchingStackPhotos(Fragment());
  ASSERT_TRUE(Until([&] { return Selection()->SelectedCount() == 2; }));
  EXPECT_EQ(Selection()->SelectedElementIds(), (std::vector{files[1], files[2]}));
}

TEST_F(LibraryStackActionsTest, RepeatedLabelOccurrencesProduceOneExportAndOneMutationPerFile) {
  // The active-model label schema currently permits one label per File. Repeated occurrence
  // maps still exercise the shared selection/action boundary without changing that schema.
  auto first = Item(1), second = Item(1);
  first.insert("groupTitle", "bird");
  second.insert("groupTitle", "flight");
  Selection()->Replace(QVariantList{first, second});
  const auto targets = host->library_mutations()->ResolveTargets(first);
  ASSERT_EQ(targets.size(), 1);
  host->export_queue()->AddTargets(targets);
  host->export_queue()->AddTargets(targets);
  EXPECT_EQ(host->export_queue()->Count(), 1);
  EXPECT_TRUE(host->library_mutations()->RateTargets(targets, 4).value("success").toBool());
  const auto rows = Rows();
  EXPECT_EQ(rows[1].rating_, 4);
  EXPECT_EQ(rows[0].rating_, 0);
  EXPECT_EQ(rows[2].rating_, 0);
}

TEST_F(LibraryStackActionsTest,
       FilterChangePrunesSelectionWithoutReplacingSelectedFileWithTemporaryCover) {
  Selection()->Replace(QVariantList{Item(0), Item(2), Item(3)});
  NikonOnly();
  ASSERT_TRUE(Until([&] { return Selection()->SelectedCount() == 1; }));
  EXPECT_EQ(Selection()->SelectedElementIds(), (std::vector{files[2]}));
  EXPECT_FALSE(Selection()->IsSelected(files[1]));
  const auto key = Fragment();
  host->library_display()->SetStackExpanded(key, true);
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  host->library_display()->SetStackExpanded(key, false);
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_EQ(Selection()->SelectedElementIds(), (std::vector{files[2]}));
}

TEST_F(LibraryStackActionsTest, FilterReplacementStillIntersectsAfterACoverClickReplacesTheIdRead) {
  Selection()->Replace(QVariantList{Item(0), Item(2), Item(3)});
  ASSERT_TRUE(Until([&] { return Selection()->HiddenSelectedCount() == 1; }));
  struct PausedRead {
    std::atomic<bool>       entered{false};
    std::atomic<bool>       armed{true};
    std::atomic<bool>       timed_out{false};
    std::mutex              mutex;
    std::condition_variable condition;
    bool                    released = false;
  };
  const auto pause  = std::make_shared<PausedRead>();
  const auto browse = host->project()->handler().project()->GetAlbumBrowseService();
  browse->SetQueryThreadObserver([pause](std::string_view operation) {
    if (operation != "ReadAlbumFileIds" || !pause->armed.exchange(false)) return;
    std::unique_lock lock(pause->mutex);
    pause->entered = true;
    // Bounded on assertion failure, so fixture teardown can always join the real worker.
    if (!pause->condition.wait_for(lock, std::chrono::seconds(10), [&] { return pause->released; }))
      pause->timed_out = true;
  });
  NikonOnly();
  ASSERT_TRUE(Until([&] { return pause->entered.load(); }));
  const auto cover = Item(1);
  Selection()->SetImageSelected(files[1], cover.value("imageId").toUInt(), "cover", false, true);
  {
    std::lock_guard lock(pause->mutex);
    pause->released = true;
  }
  pause->condition.notify_all();
  ASSERT_TRUE(
      Until([&] { return Selection()->SelectedElementIds() == std::vector{files[1], files[2]}; }));
  EXPECT_FALSE(pause->timed_out);
  browse->SetQueryThreadObserver({});
}

TEST_F(LibraryStackActionsTest, DisplayRangeSelectsOnlyRepresentedFiles) {
  NikonOnly();
  QSignalSpy ready(host->library(), &LibraryModule::OrderedFileIdsReady);
  host->library()->RequestOrderedFileIds({QVariantMap{{"begin", 0}, {"end", 1}}});
  ASSERT_TRUE(WaitForSignal(ready));
  const auto rows = ready.front()[1].toList();
  ASSERT_EQ(rows.size(), 1);
  EXPECT_EQ(rows[0].toMap().value("elementId").toUInt(), files[1]);
}

TEST_F(LibraryStackActionsTest, FailedStackSelectionKeepsExplicitSelectionAndReportsDiagnostic) {
  Selection()->Replace(QVariantList{Item(0)});
  host->library()->SelectEntireStack("missing-stack");
  ASSERT_TRUE(Until([&] { return !host->library()->QueryError().isEmpty(); }));
  EXPECT_EQ(Selection()->SelectedElementIds(), (std::vector{files[0]}));
}

TEST_F(LibraryStackActionsTest, NonmatchingRevealKeepsTheFilterAndReportsTheRequestedFile) {
  NikonOnly();
  QSignalSpy ready(host->library(), &LibraryModule::FocusPositionReady);
  host->library()->RequestFocusPosition(files[0]);
  ASSERT_TRUE(WaitForSignal(ready));
  EXPECT_EQ(ready.front()[0].toUInt(), files[0]);
  EXPECT_EQ(ready.front()[1].toLongLong(), -1);
  EXPECT_EQ(host->library()->TotalCount(), 2);
  EXPECT_FALSE(host->library()->QueryError().isEmpty());
}

TEST_F(LibraryStackActionsTest, FilteredDeleteLeavesNonMatchingStackMembersAndRepairsCover) {
  host->stats()->ToggleStatsFilter("camera", "Canon");
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_EQ(host->library()->TotalCount(), 1);
  Selection()->Replace(QVariantList{Item(0)});
  const auto image   = Item(0).value("imageId").toUInt();
  const auto package = host->project()->handler().package_path();
  ASSERT_TRUE(DeleteAndWait(*host, {{files[0], image}}));
  EXPECT_EQ(host->project()->handler().project()->GetPhotoStackService()->ReadMemberIds(stack),
            (std::vector{files[1], files[2]}));
  ASSERT_TRUE(host->project()->CloseProjectWithoutSaving());
  ASSERT_TRUE(LoadPackedProject(*host, package));
  host->library()->SetStackDisplayEnabled(true);
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_EQ(host->project()->handler().project()->GetPhotoStackService()->ReadMemberIds(stack),
            (std::vector{files[1], files[2]}));
  for (const auto& [offset, page] : host->library_display()->pages())
    for (const auto& item : page)
      if (item.identity.fragment.stack_id == stack) EXPECT_EQ(item.saved_cover_file_id, files[1]);
}

TEST_F(LibraryStackActionsTest, CoverMarksAndAlbumLinkUseOnlyExplicitTargets) {
  Selection()->Replace(QVariantList{Item(0)});
  const auto targets = host->library_mutations()->ResolveTargets(Item(0));
  QSignalSpy marks(host->images(), &ImageController::ImageMarksFinished);
  ASSERT_TRUE(
      host->library_mutations()->SetDeleteMarkOfTargets(targets, true).value("started").toBool());
  ASSERT_TRUE(WaitForSignal(marks, 30000));
  auto rows = Rows();
  EXPECT_TRUE(rows[0].delete_mark_);
  EXPECT_FALSE(rows[1].delete_mark_);
  EXPECT_FALSE(rows[2].delete_mark_);
  marks.clear();
  ASSERT_TRUE(host->library_mutations()
                  ->SetColorLabelOfTargets(targets, 1, true)
                  .value("started")
                  .toBool());
  ASSERT_TRUE(WaitForSignal(marks, 30000));
  rows = Rows();
  EXPECT_NE(rows[0].color_labels_, 0);
  EXPECT_EQ(rows[1].color_labels_, 0);
  EXPECT_EQ(rows[2].color_labels_, 0);
  ASSERT_NE(host->folders()->CreateFolderIn(0, "Selected cover"), 0);
  ASSERT_TRUE(WaitForFolderTree(*host->folders()));
  const auto folder = FindFolderId(host->folders()->Folders(), "Selected cover");
  ASSERT_NE(folder, 0);
  const auto linked = host->images()->AddImagesToFolder(targets, folder);
  ASSERT_TRUE(linked.value("success").toBool());
  EXPECT_EQ(linked.value("addedCount").toInt(), 1);
  host->folders()->SelectFolder(folder);
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_EQ(host->library()->TotalCount(), 1);
  EXPECT_EQ(host->library_display()->FileIdAt(0), files[0]);
}

TEST_F(LibraryStackActionsTest, AdjustmentPasteUpdatesOnlyTheSelectedCover) {
  auto* transfer = host->adjustment_transfer();
  ASSERT_TRUE(transfer->PrepareCopy(files[3]).value("success").toBool());
  ASSERT_TRUE(transfer->CommitCopy().value("success").toBool());
  Selection()->Replace(QVariantList{Item(0)});
  const auto targets      = host->library_mutations()->ResolveTargets(Item(0));
  auto       pipeline     = host->project()->handler().pipeline_service();
  const auto first_count  = pipeline->LoadHistorySnapshot(files[1]).graph_->CommitCount();
  const auto second_count = pipeline->LoadHistorySnapshot(files[2]).graph_->CommitCount();
  QSignalSpy refreshed(transfer->apply_coordinator(),
                       &AdjustmentTransferApplyCoordinator::TargetRefreshed);
  QSignalSpy finished(transfer, &AdjustmentTransferController::PasteFinished);
  ASSERT_TRUE(transfer->Paste(targets, "paste").value("success").toBool());
  ASSERT_TRUE(WaitForSignal(finished, 60000));
  EXPECT_EQ(finished.front()[0].toMap().value("appliedCount").toInt(), 1);
  ASSERT_EQ(refreshed.count(), 1);
  EXPECT_EQ(refreshed.front()[0].toUInt(), files[0]);
  EXPECT_EQ(pipeline->LoadHistorySnapshot(files[1]).graph_->CommitCount(), first_count);
  EXPECT_EQ(pipeline->LoadHistorySnapshot(files[2]).graph_->CommitCount(), second_count);
}

// #1546: the filmstrip (the Editor list) lists the members of a collapsed stack while the
// Library grid shows the cover only.
TEST_F(LibraryStackActionsTest, EditorFilmstripKeepsAllMatchingFilesWhenLibraryStacksCollapse) {
  EXPECT_EQ(host->library_display()->DisplayCount(), 2);
  auto& list = host->library()->editor_photos();
  host->workspace_router()->OpenEditor();
  ASSERT_TRUE(Until([&] { return !list.Updating() && list.model().count() == 4; }));
  EXPECT_EQ(EditorListIds(), files);
  // The Library keeps its collapsed result: the cover and the photo outside the stack.
  EXPECT_EQ(host->library_display()->DisplayCount(), 2);
  EXPECT_EQ(host->library()->model().count(), 2);
  QSignalSpy position(&list, &EditorPhotoList::editorListPositionReady);
  list.RequestEditorListPosition(files[2]);
  ASSERT_TRUE(WaitForSignal(position));
  EXPECT_EQ(position.front()[2].toLongLong(), 2);
  host->workspace_router()->OpenLibrary();
  ProcessEvents(100);
  EXPECT_EQ(host->library_display()->DisplayCount(), 2);
  EXPECT_EQ(list.model().count(), 4);
}

// #1546: a switch Library -> Editor -> Library starts no Library refresh. The Editor list reads
// at the first open only; the second open finds it current.
TEST_F(LibraryStackActionsTest, WorkspaceSwitchStartsNoLibraryRefresh) {
  auto*      library    = host->library();
  auto&      list       = library->editor_photos();
  auto*      router     = host->workspace_router();
  const auto generation = library->result_generation();
  QSignalSpy display_resets(host->library_display(), &QAbstractItemModel::modelReset);
  QSignalSpy grid_resets(&library->model(), &QAbstractItemModel::modelReset);
  QSignalSpy query_state(library, &LibraryModule::QueryStateChanged);
  for (int i = 0; i < 2; ++i) {
    router->OpenEditor();
    ASSERT_TRUE(Until([&] { return !list.Updating() && list.model().count() == 4; }));
    router->OpenLibrary();
    ProcessEvents(100);
  }
  EXPECT_FALSE(library->QueryUpdating());
  EXPECT_EQ(library->result_generation(), generation);
  EXPECT_EQ(display_resets.count(), 0);
  EXPECT_EQ(grid_resets.count(), 0);
  EXPECT_EQ(query_state.count(), 0);
  EXPECT_EQ(list.read_count(), 1u);
}

// #1546: a filter change in the Library updates the Editor list: at the next open while the
// Library shows, at once while the Editor shows.
TEST_F(LibraryStackActionsTest, LibraryFilterChangeUpdatesEditorList) {
  auto& list   = host->library()->editor_photos();
  auto* router = host->workspace_router();
  router->OpenEditor();
  ASSERT_TRUE(Until([&] { return !list.Updating() && list.model().count() == 4; }));
  router->OpenLibrary();
  ProcessEvents(100);

  NikonOnly();
  EXPECT_EQ(list.model().count(), 4);  // The hidden Editor reads at its next open.
  router->OpenEditor();
  ASSERT_TRUE(Until([&] { return !list.Updating() && list.model().count() == 2; }));
  EXPECT_EQ(EditorListIds(), (std::vector{files[1], files[2]}));

  // While the Editor shows, the list follows each accepted result.
  host->stats()->ToggleStatsFilter("camera", "Nikon");
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  ASSERT_TRUE(Until([&] { return !list.Updating() && list.model().count() == 4; }));
  EXPECT_EQ(EditorListIds(), files);
}

// #1546: a result replacement of the Library releases the pins of the Library tiles only; the
// filmstrip tile of the same photo stays pinned, and a late release of the grid tile is a no-op.
TEST_F(LibraryStackActionsTest, LibraryReplacementKeepsFilmstripPins) {
  auto*      library  = host->library();
  auto&      list     = library->editor_photos();
  const auto image_id = static_cast<uint>(Rows()[3].image_id_);
  const auto file_id  = static_cast<uint>(files[3]);
  library->SetThumbnailVisible(file_id, image_id, true, 256);
  list.SetThumbnailVisible(file_id, image_id, true, 256);
  ASSERT_TRUE(library->thumbs().IsThumbnailPinned(file_id));

  library->RequestLibraryRefresh();
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_TRUE(library->thumbs().IsThumbnailPinned(file_id));
  // The grid tile of the replaced result releases its pin after the replacement.
  library->SetThumbnailVisible(file_id, image_id, false, 256);
  EXPECT_TRUE(library->thumbs().IsThumbnailPinned(file_id));
  list.SetThumbnailVisible(file_id, image_id, false, 256);
  EXPECT_FALSE(library->thumbs().IsThumbnailPinned(file_id));
}

// #1553: each result replacement of the Library starts a new pin generation of the Library
// tiles, which tells QML that their pins are gone. The Editor generation stays; a workspace
// switch starts none.
TEST_F(LibraryStackActionsTest, LibraryReplacementStartsNewLibraryPinGeneration) {
  auto*       library = host->library();
  auto*       router  = host->workspace_router();
  const auto& thumbs  = library->thumbs();
  const int   editor  = thumbs.PinGeneration(ThumbnailConsumer::kEditor);
  const int   before  = library->property("thumbnailPinGeneration").toInt();
  EXPECT_EQ(before, thumbs.PinGeneration(ThumbnailConsumer::kLibrary));
  QSignalSpy  changed(library, &LibraryModule::thumbnailPinGenerationChanged);

  router->OpenEditor();
  ProcessEvents(100);
  router->OpenLibrary();
  ProcessEvents(100);
  EXPECT_EQ(changed.count(), 0);

  library->RequestLibraryRefresh();
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_EQ(library->property("thumbnailPinGeneration").toInt(), before + 1);
  NikonOnly();
  EXPECT_EQ(library->property("thumbnailPinGeneration").toInt(), before + 2);
  EXPECT_EQ(thumbs.PinGeneration(ThumbnailConsumer::kEditor), editor);
}

TEST_F(LibraryStackActionsTest, ReturningToHiddenMatchingMemberExpandsOnlyItsPreferredFragment) {
  host->library()->SetInspectorGrouping("camera", true);
  ASSERT_TRUE(WaitForLibraryQuery(*host));
  const auto canon = Fragment("Canon"), nikon = Fragment("Nikon");
  QSignalSpy ready(host->library(), &LibraryModule::FocusPositionReady);
  host->library()->RequestFocusPosition(files[2], "Nikon");
  ASSERT_TRUE(WaitForSignal(ready, 15000));
  EXPECT_TRUE(host->library_display()->IsStackExpanded(nikon));
  EXPECT_FALSE(host->library_display()->IsStackExpanded(canon));
  EXPECT_EQ(ready.front()[0].toUInt(), files[2]);
  EXPECT_GE(ready.front()[1].toLongLong(), 0);
}
}  // namespace
}  // namespace alcedo::ui::test
