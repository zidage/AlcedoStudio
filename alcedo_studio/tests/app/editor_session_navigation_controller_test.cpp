//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <algorithm>

#include "support/editor_session_navigation_fixture.hpp"

namespace alcedo {
namespace {

class EditorSessionNavigationControllerTest : public ::testing::Test {
 protected:
  void                                 SetUp() override { fixture_.SetUp(); }
  void                                 TearDown() override { fixture_.TearDown(); }

  test::EditorSessionNavigationFixture fixture_;
};

TEST_F(EditorSessionNavigationControllerTest, OpenWithNoPriorImageCompletesSynchronously) {
  const auto result = fixture_.nav().RequestOpenOrSwitch(10, 20, false);
  EXPECT_TRUE(result.completed_synchronously);
  EXPECT_FALSE(result.waiting_for_checkpoint);
  EXPECT_FALSE(result.rejected);
  EXPECT_FALSE(result.failed);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id, static_cast<sl_element_id_t>(10));
  EXPECT_EQ(fixture_.lifecycle().identity().image_id, static_cast<image_id_t>(20));
}

TEST_F(EditorSessionNavigationControllerTest, SourceReloadSavesAndReacquiresTheSameImage) {
  fixture_.OpenA();
  const auto previous_load                      = fixture_.lifecycle().active_image_load_request();
  const auto previous_acquires                  = fixture_.history().acquire_count;
  fixture_.checkpoint_store().async_materialize = true;
  const auto result                             = fixture_.nav().RequestOpenOrSwitch(
      test::EditorSessionNavigationFixture::kElementA,
      test::EditorSessionNavigationFixture::kImageA, false, true);
  ASSERT_TRUE(result.waiting_for_checkpoint);
  EXPECT_FALSE(result.same_image_noop);
  EXPECT_EQ(fixture_.history().release_count, 0);
  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.history().release_count, 1);
  EXPECT_EQ(fixture_.history().discarding_release_count, 0);
  EXPECT_EQ(fixture_.history().acquire_count, previous_acquires + 1);
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id,
            test::EditorSessionNavigationFixture::kImageA);
  EXPECT_GT(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
}

TEST_F(EditorSessionNavigationControllerTest,
       FailedSourceReloadSaveKeepsTheCurrentHistoryAndImage) {
  fixture_.OpenA();
  const auto previous_load                      = fixture_.lifecycle().active_image_load_request();
  fixture_.checkpoint_store().async_materialize = true;
  ASSERT_TRUE(fixture_.nav()
                  .RequestOpenOrSwitch(test::EditorSessionNavigationFixture::kElementA,
                                       test::EditorSessionNavigationFixture::kImageA, false, true)
                  .waiting_for_checkpoint);
  fixture_.FailCheckpoint("Source reload save failed");
  EXPECT_EQ(fixture_.history().release_count, 0);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
}

TEST_F(EditorSessionNavigationControllerTest, RetriedSourceReloadSavesBeforeReacquiringTheImage) {
  fixture_.OpenA();
  fixture_.checkpoint_store().async_materialize = true;
  const auto previous_load                      = fixture_.lifecycle().active_image_load_request();
  ASSERT_TRUE(fixture_.nav()
                  .RequestOpenOrSwitch(test::EditorSessionNavigationFixture::kElementA,
                                       test::EditorSessionNavigationFixture::kImageA, false, true)
                  .waiting_for_checkpoint);
  fixture_.FailCheckpoint("Source reload save failed");
  ASSERT_TRUE(fixture_.nav().has_pending_recovery());

  ASSERT_TRUE(fixture_.nav().RetrySaveAfterFailure().waiting_for_checkpoint);
  EXPECT_EQ(fixture_.history().release_count, 0);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
  fixture_.CompleteCheckpoint();

  EXPECT_FALSE(fixture_.nav().has_pending_recovery());
  EXPECT_EQ(fixture_.history().release_count, 1);
  EXPECT_EQ(fixture_.history().discarding_release_count, 0);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id,
            test::EditorSessionNavigationFixture::kImageA);
  EXPECT_GT(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
}

TEST_F(EditorSessionNavigationControllerTest, SourceReloadDoesNotInterruptAPendingClose) {
  fixture_.OpenA();
  fixture_.checkpoint_store().async_materialize = true;
  const auto previous_acquires                  = fixture_.history().acquire_count;
  ASSERT_TRUE(fixture_.nav().RequestClose(true).waiting_for_checkpoint);
  const auto reload = fixture_.nav().RequestOpenOrSwitch(
      test::EditorSessionNavigationFixture::kElementA,
      test::EditorSessionNavigationFixture::kImageA, false, true);
  EXPECT_TRUE(reload.same_image_noop);
  fixture_.CompleteCheckpoint();

  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_FALSE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.history().acquire_count, previous_acquires);
}

TEST_F(EditorSessionNavigationControllerTest, SourceReloadCannotReplaceThePendingImageSelection) {
  fixture_.OpenA();
  ASSERT_TRUE(fixture_.RequestSwitchToB().waiting_for_checkpoint);
  const auto reload = fixture_.nav().RequestOpenOrSwitch(
      test::EditorSessionNavigationFixture::kElementA,
      test::EditorSessionNavigationFixture::kImageA, false, true);
  EXPECT_TRUE(reload.same_image_noop);
  fixture_.CompleteCheckpoint();
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_FALSE(fixture_.nav().has_pending_action());
}

TEST_F(EditorSessionNavigationControllerTest, SourceReloadWaitsForVersionCheckoutAndKeepsItsImage) {
  fixture_.OpenA();
  const auto previous_load = fixture_.lifecycle().active_image_load_request();
  const auto version       = Hash128{0x11111111ULL, 0x22222222ULL};
  ASSERT_TRUE(fixture_.RequestCheckoutVersion(version).waiting_for_checkpoint);
  const auto reload = fixture_.nav().RequestOpenOrSwitch(
      test::EditorSessionNavigationFixture::kElementA,
      test::EditorSessionNavigationFixture::kImageA, false, true);
  EXPECT_FALSE(reload.rejected);
  fixture_.CompleteCheckpoint();
  ASSERT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_GT(fixture_.lifecycle().active_image_load_request().value, previous_load.value);
  EXPECT_EQ(fixture_.history().discarding_release_count, 0);
}

/// Phase 4B: A→B waits for materialize/truncate and thumbnail refresh before
/// releasing A and acquiring B. G10.4: materialization starts directly after the
/// capture; no legacy journal commit runs in between.
TEST_F(EditorSessionNavigationControllerTest,
       SwitchToBWaitsForMaterializeAndThumbnailCompletion) {
  fixture_.OpenA();

  const auto result = fixture_.RequestSwitchToB();
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_FALSE(result.completed_synchronously);
  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_TRUE(result.ticket.valid());
  ASSERT_GE(fixture_.events().size(), 2u);
  EXPECT_EQ(fixture_.events()[0], "checkpoint_a");
  EXPECT_EQ(fixture_.events()[1], "materialize");
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "thumbnail"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);

  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);

  ASSERT_EQ(fixture_.events().size(), 5u);
  EXPECT_EQ(fixture_.events()[0], "checkpoint_a");
  EXPECT_EQ(fixture_.events()[1], "materialize");
  EXPECT_EQ(fixture_.events()[2], "thumbnail");
  EXPECT_EQ(fixture_.events()[3], "release_a");
  EXPECT_EQ(fixture_.events()[4], "acquire_b");
  EXPECT_EQ(fixture_.thumbnails().refresh_count, 1);
  EXPECT_EQ(fixture_.thumbnails().refreshed_ids.front(),
            test::EditorSessionNavigationFixture::kElementA);
}

TEST_F(EditorSessionNavigationControllerTest,
       SwitchDoesNotReleaseCurrentImageUntilSaveAndRenderAreBothFinished) {
  fixture_.OpenA();
  fixture_.render_submit().defer_idle_completion = true;

  const auto result = fixture_.RequestSwitchToB();
  ASSERT_TRUE(result.waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();

  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);

  fixture_.render_submit().CompleteSessionIdle();

  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 1);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 1);
}

TEST_F(EditorSessionNavigationControllerTest, CheckpointFailureKeepsAAndNeverAcquiresB) {
  fixture_.OpenA();

  const auto result = fixture_.RequestSwitchToB();
  EXPECT_TRUE(result.waiting_for_checkpoint);

  fixture_.FailCheckpoint("A materialization failed");
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "thumbnail"), 0);
  EXPECT_EQ(fixture_.thumbnails().refresh_count, 0);
  EXPECT_EQ(fixture_.history().acquire_count, 1);
}

/// Phase 6C-6: Version checkout always completes a save checkpoint first, then
/// rebuilds on the same image without releasing A or acquiring B.
TEST_F(EditorSessionNavigationControllerTest,
       CheckoutVersionSavesFirstThenRebuildsWithoutReleasingImage) {
  fixture_.OpenA();
  const auto target_version   = Hash128{0xabcdef01ULL, 0x23456789ULL};
  const auto prior_submit_count = fixture_.render_submit().submit_count;

  const auto result           = fixture_.RequestCheckoutVersion(target_version);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "checkout_version"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);

  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Interactive);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "checkout_version"), 1);
  EXPECT_EQ(fixture_.history().checkout_count, 1);
  EXPECT_EQ(fixture_.history().last_checkout_version, target_version);
  EXPECT_EQ(fixture_.history().release_count, 0);
  // Same-image Version checkout must route a fresh Quality document render.
  EXPECT_GT(fixture_.render_submit().submit_count, prior_submit_count);
  EXPECT_EQ(fixture_.render_submit().last_reason, EditorRenderReason::VersionDocumentChanged);
}

/// Phase 7A P0: failed checkout rebuild keeps the image and does not expose a
/// partial pipeline (history port fails closed; navigation retains recovery).
TEST_F(EditorSessionNavigationControllerTest,
       FailedVersionCheckoutKeepsHasImageAndLastFrameVisible) {
  fixture_.OpenA();
  fixture_.history().fail_checkout = true;
  const auto target_version        = Hash128{0x11111111ULL, 0x22222222ULL};

  const auto result                = fixture_.RequestCheckoutVersion(target_version);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();

  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);
  EXPECT_EQ(fixture_.history().checkout_count, 1);
}

TEST_F(EditorSessionNavigationControllerTest, SaveFailureRetryThenSwitchAcquiresRequestedImage) {
  fixture_.OpenA();
  const auto first = fixture_.RequestSwitchToB();
  ASSERT_TRUE(first.waiting_for_checkpoint);

  fixture_.FailCheckpoint("A materialization failed");
  ASSERT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  ASSERT_TRUE(fixture_.nav().has_pending_recovery());

  const auto blocked = fixture_.nav().RequestOpenOrSwitch(5, 6, true);
  EXPECT_TRUE(blocked.rejected);
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);

  const auto retry = fixture_.nav().RetrySaveAfterFailure();
  EXPECT_TRUE(retry.waiting_for_checkpoint);
  EXPECT_FALSE(fixture_.nav().has_pending_recovery());
  fixture_.CompleteCheckpoint();
  fixture_.lifecycle().MarkFirstFrameReady();

  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Interactive);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id,
            test::EditorSessionNavigationFixture::kImageB);
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_FALSE(fixture_.nav().has_pending_recovery());
}

TEST_F(EditorSessionNavigationControllerTest,
       SaveFailureDiscardThenSwitchAcquiresRequestedImage) {
  fixture_.OpenA();
  ASSERT_TRUE(fixture_.RequestSwitchToB().waiting_for_checkpoint);
  fixture_.FailCheckpoint("A materialization failed");
  ASSERT_TRUE(fixture_.nav().has_pending_recovery());

  const auto discard = fixture_.nav().DiscardAndContinueAfterFailure();
  EXPECT_TRUE(discard.completed_synchronously);
  fixture_.lifecycle().MarkFirstFrameReady();
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Interactive);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_FALSE(fixture_.nav().has_pending_recovery());
  EXPECT_FALSE(fixture_.nav().has_pending_action());
}

TEST_F(EditorSessionNavigationControllerTest,
       CreateRootVersionChecksOutRootAndNextCommitBelongsToNewVersion) {
  fixture_.OpenA();
  fixture_.checkpoint_store().async_materialize = true;
  const auto prior_submit_count = fixture_.render_submit().submit_count;

  const auto result = fixture_.nav().RequestCreateRootVersion("Root Look");
  ASSERT_TRUE(result.waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();

  EXPECT_EQ(fixture_.history().root_version_count, 1);
  EXPECT_EQ(fixture_.history().active_version_id, fixture_.history().last_root_version);
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Interactive);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  // Post-create checkout must route a fresh render request.
  EXPECT_GT(fixture_.render_submit().submit_count, prior_submit_count);

  EditorAdjustmentPatch patch;
  patch.field_key = "exposure";
  std::string error;
  ASSERT_TRUE(
      fixture_.history().CommitAdjustment(fixture_.lifecycle().history_guard(), patch, &error))
      << error;
  EXPECT_EQ(fixture_.history().last_commit_version, fixture_.history().last_root_version);
}

TEST_F(EditorSessionNavigationControllerTest,
       BranchFromSelectedCommitChecksOutNamedRefWithoutDetachedHead) {
  fixture_.OpenA();
  fixture_.checkpoint_store().async_materialize = true;
  const auto target_commit                      = commit_hash_t{0x12345678ULL, 0x90abcdefULL};

  const auto result = fixture_.nav().RequestBranchFromCommit(target_commit, "Branch Look");
  ASSERT_TRUE(result.waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();

  EXPECT_EQ(fixture_.history().branch_version_count, 1);
  EXPECT_EQ(fixture_.history().last_branch_commit, target_commit);
  EXPECT_EQ(fixture_.history().active_version_id, fixture_.history().last_branch_version);
  EXPECT_EQ(fixture_.history().last_commit_version, version_ref_id_t{});
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Interactive);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
}

TEST_F(EditorSessionNavigationControllerTest,
       CreateOrBranchFailureRestoresPriorRefPipelineSnapshotAndFrame) {
  fixture_.OpenA();
  const auto prior_identity = fixture_.lifecycle().identity();
  const auto prior_load     = fixture_.lifecycle().active_image_load_request();
  const auto prior_version                      = fixture_.history().active_version_id;
  fixture_.history().fail_root_version          = true;
  fixture_.checkpoint_store().async_materialize = true;

  ASSERT_TRUE(fixture_.nav().RequestCreateRootVersion("Broken Root").waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id, prior_identity.element_id);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id, prior_identity.image_id);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request(), prior_load);
  EXPECT_EQ(fixture_.history().active_version_id, prior_version);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);

  fixture_.nav().CancelPendingNavigation();
  fixture_.history().fail_root_version   = false;
  fixture_.history().fail_branch_version = true;
  const auto target_commit               = commit_hash_t{0x22222222ULL, 0x33333333ULL};
  ASSERT_TRUE(fixture_.nav()
                  .RequestBranchFromCommit(target_commit, "Broken Branch")
                  .waiting_for_checkpoint);
  fixture_.CompleteCheckpoint();

  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id, prior_identity.element_id);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id, prior_identity.image_id);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request(), prior_load);
  EXPECT_EQ(fixture_.history().active_version_id, prior_version);
  EXPECT_EQ(fixture_.history().last_branch_commit, target_commit);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "release_a"), 0);
}

TEST_F(EditorSessionNavigationControllerTest, SecondActionDoesNotReplaceOriginalTargetB) {
  fixture_.OpenA();

  const auto first = fixture_.RequestSwitchToB();
  EXPECT_TRUE(first.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  // A rapid second SwitchImage queues behind the running switch; it does not
  // replace B's running save target and is not rejected.
  const auto second = fixture_.nav().RequestOpenOrSwitch(5, 6, true);
  EXPECT_FALSE(second.rejected);
  EXPECT_TRUE(second.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  fixture_.CompleteCheckpoint();
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_NE(fixture_.lifecycle().identity().element_id, static_cast<sl_element_id_t>(5));
}

TEST_F(EditorSessionNavigationControllerTest, CloseWithNoPriorImageCompletesSynchronously) {
  const auto result = fixture_.nav().RequestClose(true);
  EXPECT_TRUE(result.completed_synchronously);
  EXPECT_FALSE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.lifecycle().state() == EditorSessionState::NoImage ||
              fixture_.lifecycle().state() == EditorSessionState::ShuttingDown);
}

TEST_F(EditorSessionNavigationControllerTest, CloseWaitsForSaveThenCompletes) {
  fixture_.OpenA();

  fixture_.checkpoint_store().async_materialize = true;
  const auto result                             = fixture_.nav().RequestClose(true);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.history().release_count, 1);
  EXPECT_EQ(fixture_.history().discarding_release_count, 0)
      << "a save close keeps the journal: the save already cleared what it materialized";
}

TEST_F(EditorSessionNavigationControllerTest, DiscardCloseReleasesTheImageDroppingItsJournal) {
  fixture_.OpenA();

  (void)fixture_.nav().RequestClose(false);
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.history().release_count, 1);
  EXPECT_EQ(fixture_.history().discarding_release_count, 1)
      << "the discarded commits must not be recovered from the journal by the next acquire";
}

TEST_F(EditorSessionNavigationControllerTest, ShutDownRejectsFurtherOpens) {
  fixture_.OpenA();
  fixture_.lifecycle().BeginShutdown();
  const auto result = fixture_.nav().RequestOpenOrSwitch(5, 6, false);
  EXPECT_TRUE(result.rejected);
}

TEST_F(EditorSessionNavigationControllerTest, SameImageIsNoop) {
  fixture_.OpenA();
  const auto identity = fixture_.lifecycle().identity();
  const auto result =
      fixture_.nav().RequestOpenOrSwitch(identity.element_id, identity.image_id, false);
  EXPECT_TRUE(result.completed_synchronously);
  EXPECT_TRUE(result.same_image_noop);
}

TEST_F(EditorSessionNavigationControllerTest, SaveCompletionDeliversThroughQueueNotInline) {
  fixture_.OpenA();
  const auto load_a = fixture_.lifecycle().active_image_load_request();

  // Inline (synchronous) save ports: the completion must still be posted to
  // the command executor and reduced only when Drain runs, never inline inside
  // SealAndStartSave.
  fixture_.checkpoint_store().async_materialize = false;
  const auto result =
      fixture_.nav().RequestOpenOrSwitch(test::EditorSessionNavigationFixture::kElementB,
                                         test::EditorSessionNavigationFixture::kImageB, true);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());
  // The inline save finished durable work, but navigation has not acquired B.
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);

  fixture_.Drain();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_EQ(fixture_.lifecycle().identity().image_id,
            test::EditorSessionNavigationFixture::kImageB);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request().value, load_a.value + 1);
  EXPECT_EQ(fixture_.history().acquire_count, 2);
}

TEST_F(EditorSessionNavigationControllerTest, SaveFailureRetainsImageAfterQueuedCompletion) {
  fixture_.checkpoint_store().fail_materialize = true;
  fixture_.OpenA();
  const auto load_a = fixture_.lifecycle().active_image_load_request();

  fixture_.checkpoint_store().async_materialize = false;
  const auto result =
      fixture_.nav().RequestOpenOrSwitch(test::EditorSessionNavigationFixture::kElementB,
                                         test::EditorSessionNavigationFixture::kImageB, true);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  fixture_.Drain();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request(), load_a);
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::RetainedImageFailure);
  EXPECT_TRUE(fixture_.lifecycle().has_image());
  EXPECT_TRUE(fixture_.nav().has_pending_recovery());
}

TEST_F(EditorSessionNavigationControllerTest, CloseCompletionDeliversThroughQueueNotInline) {
  fixture_.OpenA();
  fixture_.checkpoint_store().async_materialize = false;
  const auto result                             = fixture_.nav().RequestClose(true);
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  fixture_.Drain();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_TRUE(fixture_.lifecycle().state() == EditorSessionState::NoImage ||
              fixture_.lifecycle().state() == EditorSessionState::ShuttingDown);
}

TEST_F(EditorSessionNavigationControllerTest, StaleCompletionWithWrongRequestIdKeepsPendingAction) {
  fixture_.OpenA();

  const auto result = fixture_.RequestSwitchToB();
  EXPECT_TRUE(result.waiting_for_checkpoint);
  EXPECT_TRUE(fixture_.nav().has_pending_action());

  SaveCheckpointResult stale;
  stale.request_id           = 999;
  stale.image_load_request_id = fixture_.lifecycle().active_image_load_request();
  stale.checkpoint_completed = true;
  fixture_.nav().OnCheckpointFinished(stale);

  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Saving);

  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
}

TEST_F(EditorSessionNavigationControllerTest,
       StaleCompletionWithWrongSessionGenerationKeepsPendingAction) {
  fixture_.OpenA();

  const auto result = fixture_.RequestSwitchToB();
  EXPECT_TRUE(result.waiting_for_checkpoint);

  SaveCheckpointResult stale;
  stale.request_id           = 1;
  stale.image_load_request_id = ImageLoadRequestId{99};
  stale.checkpoint_completed = true;
  fixture_.nav().OnCheckpointFinished(stale);

  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Saving);
}

TEST_F(EditorSessionNavigationControllerTest,
       OldSessionCheckpointCompletionCannotPublishIntoNewVersion) {
  fixture_.OpenA();
  const auto target_version = Hash128{0xaaaabbbbULL, 0xccccddddULL};
  const auto result         = fixture_.RequestCheckoutVersion(target_version);
  ASSERT_TRUE(result.waiting_for_checkpoint);
  EXPECT_EQ(fixture_.history().checkout_count, 0);

  SaveCheckpointResult stale;
  stale.request_id            = 1;
  stale.image_load_request_id = ImageLoadRequestId{99};
  stale.checkpoint_completed  = true;
  fixture_.nav().OnCheckpointFinished(stale);

  EXPECT_EQ(fixture_.history().checkout_count, 0);
  EXPECT_TRUE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().state(), EditorSessionState::Saving);

  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.history().checkout_count, 1);
  EXPECT_EQ(fixture_.history().last_checkout_version, target_version);
}

/// Phase 4B: duplicate/stale completions must not resume B or finish the task twice.
TEST_F(EditorSessionNavigationControllerTest,
       DuplicateOrStaleCompletionCannotResumeBOrFinishTaskTwice) {
  fixture_.OpenA();
  const auto switch_result = fixture_.RequestSwitchToB();
  ASSERT_TRUE(switch_result.waiting_for_checkpoint);
  ASSERT_TRUE(switch_result.ticket.valid());

  const int ends_before = fixture_.tasks().end_count;
  fixture_.CompleteCheckpoint();
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_EQ(fixture_.tasks().end_count, ends_before + 1);
  const auto           b_load = fixture_.lifecycle().active_image_load_request();

  // Stale success for the completed request must not re-acquire or re-finish.
  SaveCheckpointResult stale;
  stale.request_id           = switch_result.ticket.request_id;
  stale.image_load_request_id = switch_result.ticket.image_load_request_id;
  stale.checkpoint_completed = true;
  fixture_.nav().OnCheckpointFinished(stale);
  fixture_.save_service().OnCheckpointFinished(stale);

  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementB);
  EXPECT_EQ(fixture_.lifecycle().active_image_load_request(), b_load);
  EXPECT_EQ(fixture_.tasks().end_count, ends_before + 1);
  EXPECT_EQ(fixture_.history().acquire_count, 2);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 1);
}

/// Phase 4B: close waits for its checkpoint; CancelAndWait publishes one terminal.
TEST_F(EditorSessionNavigationControllerTest, CloseAndShutdownEachProduceOneTerminalResult) {
  // Close path: one terminal after commit+materialize.
  fixture_.OpenA();
  int  close_terminals                          = 0;
  bool close_ok                                 = false;
  fixture_.checkpoint_store().async_materialize = true;
  // SealAndStartSave wires OnCheckpointFinished; count via task ends + lifecycle.
  const auto close_outcome                      = fixture_.nav().RequestClose(true);
  ASSERT_TRUE(close_outcome.waiting_for_checkpoint);
  ASSERT_TRUE(close_outcome.ticket.valid());
  const int ends_before_close = fixture_.tasks().end_count;
  fixture_.CompleteCheckpoint();
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.tasks().end_count, ends_before_close + 1);
  close_terminals = fixture_.tasks().end_count - ends_before_close;
  close_ok        = fixture_.tasks().ended_success.back();
  EXPECT_EQ(close_terminals, 1);
  EXPECT_TRUE(close_ok);

  // Shutdown/cancel path: one terminal cancellation; late completions do not double-end.
  fixture_.TearDown();
  fixture_.SetUp();
  fixture_.OpenA();
  const auto switch_result = fixture_.RequestSwitchToB();
  ASSERT_TRUE(switch_result.waiting_for_checkpoint);
  int       cancel_terminals   = 0;
  bool      cancel_completed   = true;
  // Replace is not possible; CancelAndWait invokes the navigation completion once.
  const int ends_before_cancel = fixture_.tasks().end_count;
  fixture_.save_service().CancelAndWait();
  EXPECT_EQ(fixture_.tasks().end_count, ends_before_cancel + 1);
  cancel_terminals = fixture_.tasks().end_count - ends_before_cancel;
  cancel_completed = fixture_.tasks().ended_success.back();
  EXPECT_EQ(cancel_terminals, 1);
  EXPECT_FALSE(cancel_completed);
  // Late materialize completions must not finish the task again.
  fixture_.checkpoint_store().CompleteMaterialization(true);
  EXPECT_EQ(fixture_.tasks().end_count, ends_before_cancel + 1);
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);
}

TEST_F(EditorSessionNavigationControllerTest, CaptureFailureKeepsAAndNeverStartsSave) {
  fixture_.OpenA();
  fixture_.history().fail_capture = true;

  const auto result               = fixture_.RequestSwitchToB();
  EXPECT_TRUE(result.failed);
  EXPECT_FALSE(result.waiting_for_checkpoint);
  EXPECT_FALSE(fixture_.nav().has_pending_action());
  EXPECT_EQ(fixture_.lifecycle().identity().element_id,
            test::EditorSessionNavigationFixture::kElementA);
  EXPECT_EQ(fixture_.checkpoint_store().materialize_count, 0);
  EXPECT_EQ(std::count(fixture_.events().begin(), fixture_.events().end(), "acquire_b"), 0);
}

}  // namespace
}  // namespace alcedo
