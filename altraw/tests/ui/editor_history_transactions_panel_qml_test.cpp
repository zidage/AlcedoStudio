//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_history_transactions_panel_qml_test.cpp
/// @brief Production History transactions panel: toolbar, recovery, card move.

#include "editor_history_versions_rail_qml_harness.hpp"

namespace altraw::ui::test {
namespace {

using rail_harness::Click;
using rail_harness::FindVisualItem;
using rail_harness::ProcessEvents;
using rail_harness::RailQmlFixture;
using rail_harness::RecoveryBarUrl;
using rail_harness::TypeText;
using rail_harness::kRecoveryHarnessQml;

class EditorHistoryTransactionsPanelQmlTest : public RailQmlFixture {};

TEST_F(EditorHistoryTransactionsPanelQmlTest,
       SaveRecoveryBarShowsFailureDetailAndRoutesEveryRecoveryAction) {
  backend_.SetRecovery(true, "A materialization failed");

  QQmlApplicationEngine recovery_engine;
  recovery_engine.addImportPath(QStringLiteral("qrc:/"));
  recovery_engine.addImportPath(rail_harness::QmlDirectory());
  recovery_engine.rootContext()->setContextProperty(QStringLiteral("appTheme"),
                                                    &AppTheme::Instance());
  recovery_engine.rootContext()->setContextProperty(QStringLiteral("editorSessionFake"),
                                                    &controller_);
  recovery_engine.rootContext()->setContextProperty(QStringLiteral("recoverySourceUrl"),
                                                    RecoveryBarUrl());
  recovery_engine.loadData(QByteArray{kRecoveryHarnessQml},
                           QUrl(QStringLiteral("file:///EditorSaveRecoveryHarness.qml")));
  ASSERT_FALSE(recovery_engine.rootObjects().empty());
  auto* recovery_window = qobject_cast<QQuickWindow*>(recovery_engine.rootObjects().front());
  ASSERT_NE(recovery_window, nullptr);
  recovery_window->show();
  ProcessEvents();

  auto* recovery_bar =
      FindVisualItem(recovery_window->contentItem(), QStringLiteral("editorSaveRecoveryBar"));
  ASSERT_NE(recovery_bar, nullptr);
  EXPECT_TRUE(recovery_bar->property("visible").toBool());
  auto* detail = FindVisualItem(recovery_bar, QStringLiteral("editorRecoveryDetail"));
  ASSERT_NE(detail, nullptr);
  EXPECT_EQ(detail->property("text").toString(), QStringLiteral("A materialization failed"));

  Click(recovery_window, FindVisualItem(recovery_bar, QStringLiteral("editorRecoveryRetryButton")));
  EXPECT_EQ(backend_.retry_save_count(), 1);
  EXPECT_FALSE(recovery_bar->property("visible").toBool());

  backend_.SetRecovery(true, "Discard this failed checkpoint");
  ProcessEvents();
  Click(recovery_window,
        FindVisualItem(recovery_bar, QStringLiteral("editorRecoveryDiscardButton")));
  EXPECT_EQ(backend_.discard_count(), 1);
  EXPECT_FALSE(recovery_bar->property("visible").toBool());

  backend_.SetRecovery(true, "Cancel this pending navigation");
  ProcessEvents();
  Click(recovery_window,
        FindVisualItem(recovery_bar, QStringLiteral("editorRecoveryCancelButton")));
  EXPECT_EQ(backend_.cancel_recovery_count(), 1);
  EXPECT_FALSE(recovery_bar->property("visible").toBool());
}

TEST_F(EditorHistoryTransactionsPanelQmlTest, HistoryToolbarUndoAndRedoFollowUserClicks) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();

  auto* undo = Find(QStringLiteral("editorHistoryUndoButton"));
  auto* redo = Find(QStringLiteral("editorHistoryRedoButton"));
  ASSERT_NE(undo, nullptr);
  ASSERT_NE(redo, nullptr);
  ASSERT_TRUE(undo->isEnabled());
  ASSERT_FALSE(redo->isEnabled());
  // Header shows the checked-out Version name, not a transaction count.
  auto* version_label = Find(QStringLiteral("editorHistoryActiveVersionLabel"));
  ASSERT_NE(version_label, nullptr);
  EXPECT_EQ(version_label->property("text").toString(), QStringLiteral("Version: Base Look"));
  auto* recovery_notice = Find(QStringLiteral("editorHistoryRecoveryNotice"));
  ASSERT_NE(recovery_notice, nullptr);
  EXPECT_TRUE(recovery_notice->property("visible").toBool());
  auto* commit_title = Find(QStringLiteral("editorHistoryCommitTitle"));
  ASSERT_NE(commit_title, nullptr);
  EXPECT_EQ(commit_title->property("text").toString(), QStringLiteral("Contrast"));
  auto* history_card = Find(QStringLiteral("editorHistoryCard"));
  ASSERT_NE(history_card, nullptr);
  EXPECT_EQ(history_card->property("color").value<QColor>(),
            AppTheme::Instance().cardSurfaceColor());
  EXPECT_EQ(history_card->property("selectionOutlineColor").value<QColor>(),
            AppTheme::Instance().textColor());
  EXPECT_EQ(commit_title->property("color").value<QColor>(), AppTheme::Instance().textColor());

  Click(window_, undo);
  EXPECT_EQ(backend_.undo_count(), 1);
  EXPECT_FALSE(Find(QStringLiteral("editorHistoryUndoButton"))->isEnabled());
  EXPECT_TRUE(Find(QStringLiteral("editorHistoryRedoButton"))->isEnabled());

  Click(window_, Find(QStringLiteral("editorHistoryRedoButton")));
  EXPECT_EQ(backend_.redo_count(), 1);
  EXPECT_TRUE(Find(QStringLiteral("editorHistoryUndoButton"))->isEnabled());
  EXPECT_FALSE(Find(QStringLiteral("editorHistoryRedoButton"))->isEnabled());
}

TEST_F(EditorHistoryTransactionsPanelQmlTest, HistoryPanelHasNoPasteOrMergeAction) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();

  // Paste as a new Version lives in the Versions panel.
  EXPECT_EQ(Find(QStringLiteral("editorHistoryPasteButton")), nullptr);
  EXPECT_EQ(Find(QStringLiteral("editorHistoryMergeButton")), nullptr);
  EXPECT_EQ(window_->findChild<QObject*>(QStringLiteral("editorMergeDialog")), nullptr);
}

TEST_F(EditorHistoryTransactionsPanelQmlTest, HistoryCardClickMovesToCommit) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();

  // Wait for a non-current history card to move the working head in one operation.
  auto find_move_delegate = [&]() -> QQuickItem* {
    for (auto* delegate : HistoryCards()) {
      if (!delegate->property("currentTransaction").toBool() &&
          delegate->property("transactionId").toString().length() > 0) {
        return delegate;
      }
    }
    return nullptr;
  };
  QQuickItem* move_target = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT((move_target = find_move_delegate()) != nullptr, 2000);
  const QString move_id = move_target->property("transactionId").toString();
  auto* move_card = move_target->findChild<QQuickItem*>(QStringLiteral("editorHistoryCard"));
  ASSERT_NE(move_card, nullptr);
  Click(window_, move_card);
  EXPECT_EQ(backend_.move_head_count(), 1);
  EXPECT_EQ(QString::fromStdString(backend_.last_move_head_commit().ToString()), move_id);
  // The typed operation result is published at the QML boundary.
  EXPECT_EQ(controller_.last_history_result().value(QStringLiteral("action")).toString(),
            QStringLiteral("moveHeadToCommit"));
  EXPECT_FALSE(controller_.last_history_failed());

  // No per-commit Branch Here affordance on the transaction timeline: version
  // branching is entered only from the Versions panel.
  for (auto* delegate : HistoryCards()) {
    EXPECT_EQ(delegate->findChild<QQuickItem*>(QStringLiteral("editorHistoryBranchButton")),
              nullptr);
  }
}

TEST_F(EditorHistoryTransactionsPanelQmlTest,
       NonCurrentCardsRenderBeforeAfterValueText) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();
  // Fixture: contrast(Current) + exposure(Applied). Every non-current edit card
  // must render its before/after value line, not only the head. Regression: the
  // value label previously stayed empty for non-current cards because the JS-block
  // text binding did not re-evaluate; it now binds directly to the authoritative
  // delta_text the presentation helper computes.
  for (auto* delegate : HistoryCards()) {
    if (delegate->property("currentTransaction").toBool()) continue;
    auto* value_label =
        delegate->findChild<QQuickItem*>(QStringLiteral("editorHistoryCommitValue"));
    ASSERT_NE(value_label, nullptr);
    const QString text = value_label->property("text").toString();
    EXPECT_FALSE(text.isEmpty()) << "non-current edit card missing before/after value text";
    const QString name = delegate->property("transactionDisplayName").toString();
    if (name == QStringLiteral("Contrast")) {
      EXPECT_EQ(text, QStringLiteral("0 \u2192 +12")) << "contrast card value line";
    } else if (name == QStringLiteral("Exposure")) {
      EXPECT_EQ(text, QStringLiteral("0 \u2192 +0.35")) << "exposure card value line";
    }
    // Minigit data lines use monoFontFamily (DM Mono).
    EXPECT_EQ(value_label->property("font").value<QFont>().family(),
              AppTheme::Instance().monoFontFamily());
  }
}

// #1324: "Back to root" in the toolbar's root menu moves the head to the root row,
// "No Adjustments", with no commit; the later commits become redo rows.
TEST_F(EditorHistoryTransactionsPanelQmlTest, BackToRootMenuItemMovesTheHeadToTheRootRow) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();

  auto* root_card = Find(QStringLiteral("editorHistoryRootCard"));
  ASSERT_NE(root_card, nullptr);
  auto* root_entry = Find(QStringLiteral("editorHistoryRootEntry"));
  ASSERT_NE(root_entry, nullptr);
  EXPECT_FALSE(root_entry->property("current").toBool());
  auto* redo_line = Find(QStringLiteral("editorHistoryRedoCount"));
  ASSERT_NE(redo_line, nullptr);
  EXPECT_FALSE(redo_line->isVisible());

  auto* button = Find(QStringLiteral("editorHistoryRootMenuButton"));
  ASSERT_NE(button, nullptr);
  ASSERT_TRUE(WaitFor([&] { return button->isEnabled(); }, 5000));
  Click(window_, button);
  auto* menu = window_->findChild<QObject*>(QStringLiteral("editorHistoryRootMenu"));
  ASSERT_NE(menu, nullptr);
  ASSERT_TRUE(WaitFor([&] { return menu->property("opened").toBool(); }, 1000));
  auto* back = menu->findChild<QQuickItem*>(QStringLiteral("editorHistoryBackToRootMenuItem"));
  ASSERT_NE(back, nullptr);
  ASSERT_TRUE(back->isEnabled());
  Click(window_, back);

  EXPECT_EQ(backend_.move_head_to_root_count(), 1);
  EXPECT_EQ(backend_.move_head_count(), 0);
  EXPECT_EQ(controller_.last_history_result().value(QStringLiteral("action")).toString(),
            QStringLiteral("moveHeadToRoot"));
  EXPECT_FALSE(controller_.last_history_failed());
  ASSERT_TRUE(WaitFor([&] { return root_entry->property("current").toBool(); }, 2000));
  EXPECT_TRUE(redo_line->isVisible());
  for (auto* delegate : HistoryCards()) {
    EXPECT_FALSE(delegate->property("currentTransaction").toBool());
  }

  // At the root, the menu item is off and a click on the root row moves nothing.
  EXPECT_FALSE(back->isEnabled());
  Click(window_, root_card);
  EXPECT_EQ(backend_.move_head_to_root_count(), 1);
}

TEST_F(EditorHistoryTransactionsPanelQmlTest, EachTransactionCardShowsItsOwnCommitHash) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  OpenHistoryPage();
  int hashed_cards = 0;
  for (auto* delegate : HistoryCards()) {
    const QString commit_id = delegate->property("transactionId").toString();
    if (commit_id.isEmpty()) continue;
    auto* hash_label =
        delegate->findChild<QQuickItem*>(QStringLiteral("editorHistoryCommitHash"));
    ASSERT_NE(hash_label, nullptr) << "transaction card missing commit hash label";
    const QString text = hash_label->property("text").toString();
    // Dense row shows the short hash (left half); no "Commit " prefix.
    EXPECT_EQ(text, commit_id.left(8))
        << "hash line must show this commit's short id, not a shared head";
    EXPECT_EQ(hash_label->property("font").value<QFont>().family(),
              AppTheme::Instance().monoFontFamily());
    // Git-graph row: title line + caption chip line + top/gap/chip air
    // (EditorHistoryTransactionEntry owns the formula).
    EXPECT_EQ(delegate->height(),
              AppTheme::Instance().lineHeightTitle() + AppTheme::Instance().lineHeightCaption() +
                  AppTheme::Instance().spaceXs() * 3 + AppTheme::Instance().spaceSm());
    ++hashed_cards;
  }
  EXPECT_GE(hashed_cards, 1);
}

TEST_F(EditorHistoryTransactionsPanelQmlTest, AgentCommitShowsAgentChipAndNote) {
  ASSERT_NE(window_, nullptr) << warnings_.join('\n').toStdString();
  // Snapshot order: index 1 is the exposure commit, the older one.
  backend_.SetCommitAttribution(1, "agent", "Lift the shadows");
  OpenHistoryPage();
  QTRY_VERIFY_WITH_TIMEOUT(HistoryCards().size() == 2, 8000);

  int agent_cards = 0;
  for (auto* delegate : HistoryCards()) {
    auto* author_label =
        delegate->findChild<QQuickItem*>(QStringLiteral("editorHistoryCommitAuthor"));
    auto* note_label = delegate->findChild<QQuickItem*>(QStringLiteral("editorHistoryCommitNote"));
    ASSERT_NE(author_label, nullptr);
    ASSERT_NE(note_label, nullptr);
    if (delegate->property("agentCommit").toBool()) {
      ++agent_cards;
      EXPECT_TRUE(author_label->isVisible());
      EXPECT_EQ(author_label->property("text").toString(), QStringLiteral("Agent"));
      EXPECT_TRUE(note_label->isVisible());
      EXPECT_EQ(note_label->property("text").toString(), QStringLiteral("Lift the shadows"));
    } else {
      EXPECT_FALSE(author_label->isVisible());
      EXPECT_FALSE(note_label->isVisible());
    }
  }
  EXPECT_EQ(agent_cards, 1);
}

}  // namespace
}  // namespace altraw::ui::test
