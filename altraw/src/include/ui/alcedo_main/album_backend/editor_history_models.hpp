//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QAbstractListModel>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QVariant>
#include <unordered_map>
#include <vector>

#include "app/editor_history_types.hpp"
#include "ui/alcedo_main/album_backend/editor_history_commit_presentation.hpp"

namespace altraw::ui {

class EditorSessionController;

/// Typed list model for named Version refs. Rows carry stable IDs rather than
/// list positions so checkout and rename survive graph reordering.
class EditorVersionListModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(int count READ count NOTIFY CountChanged)

 public:
  enum Role {
    VersionIdRole = Qt::UserRole + 1,
    DisplayNameRole,
    HeadCommitHashRole,
    ActiveRole,
    CreatedAtRole,
    UpdatedAtRole,
  };

  explicit EditorVersionListModel(QObject* parent = nullptr);

  [[nodiscard]] auto count() const -> int { return static_cast<int>(rows_.size()); }
  [[nodiscard]] auto rowCount(const QModelIndex& parent = {}) const -> int override;
  [[nodiscard]] auto data(const QModelIndex& index, int role = Qt::DisplayRole) const
      -> QVariant override;
  [[nodiscard]] auto roleNames() const -> QHash<int, QByteArray> override;

  void               SetRows(std::vector<altraw::EditorHistoryVersion> rows);
  [[nodiscard]] auto Rows() const -> const std::vector<altraw::EditorHistoryVersion>& {
    return rows_;
  }

 signals:
  void CountChanged();

 private:
  std::vector<altraw::EditorHistoryVersion> rows_;
};

/// QML-facing projection of the active Version's immutable first-parent
/// history and the named Version refs.
class EditorHistoryModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(
      QObject* editorSession READ editorSession WRITE setEditorSession NOTIFY EditorSessionChanged)
  Q_PROPERTY(EditorVersionListModel* versions READ versions CONSTANT)
  Q_PROPERTY(int count READ count NOTIFY StateChanged)
  Q_PROPERTY(bool canUndo READ canUndo NOTIFY StateChanged)
  Q_PROPERTY(bool canRedo READ canRedo NOTIFY StateChanged)
  /// Number of redo (future) rows: the commits a new change would drop.
  Q_PROPERTY(int redoCount READ redoCount NOTIFY StateChanged)
  Q_PROPERTY(bool recoveredHead READ recoveredHead NOTIFY StateChanged)
  Q_PROPERTY(QString activeVersionId READ activeVersionId NOTIFY StateChanged)
  Q_PROPERTY(QString activeVersionHeadCommit READ activeVersionHeadCommit NOTIFY StateChanged)
  /// Display name of the checked-out Version (for Edit History header chrome).
  Q_PROPERTY(QString activeVersionDisplayName READ activeVersionDisplayName NOTIFY StateChanged)

 public:
  enum Role {
    CommitIdRole = Qt::UserRole + 1,
    FirstParentIdRole,
    CreatedAtNsRole,
    LabelRole,
    FieldKeyRole,
    CurrentRole,
    // Presentation roles derived from the semantic payload by the
    // pure PresentEditorHistoryCommit helper. QML renders these strings and
    // never parses commit JSON.
    DisplayNameRole,
    BeforeTextRole,
    AfterTextRole,
    DeltaTextRole,
    IconKeyRole,
    TimelinePositionRole,
    /// "user", or the author of the commit attribution ("agent").
    AuthorRole,
    /// Note of the commit attribution; empty when there is none.
    NoteRole,
  };

  explicit EditorHistoryModel(QObject* parent = nullptr);
  ~EditorHistoryModel() override;

  [[nodiscard]] auto editorSession() const -> QObject* { return editor_session_object_; }
  void               setEditorSession(QObject* session);
  [[nodiscard]] auto versions() const -> EditorVersionListModel* { return versions_; }
  [[nodiscard]] auto count() const -> int { return static_cast<int>(commits_.size()); }
  [[nodiscard]] auto canUndo() const -> bool { return can_undo_; }
  [[nodiscard]] auto canRedo() const -> bool { return can_redo_; }
  [[nodiscard]] auto redoCount() const -> int { return redo_count_; }
  [[nodiscard]] auto recoveredHead() const -> bool { return recovered_head_; }
  [[nodiscard]] auto activeVersionId() const -> QString { return active_version_id_; }
  [[nodiscard]] auto activeVersionHeadCommit() const -> QString { return active_head_commit_; }
  [[nodiscard]] auto activeVersionDisplayName() const -> QString {
    return active_version_display_name_;
  }

  [[nodiscard]] auto rowCount(const QModelIndex& parent = {}) const -> int override;
  [[nodiscard]] auto data(const QModelIndex& index, int role = Qt::DisplayRole) const
      -> QVariant override;
  [[nodiscard]] auto roleNames() const -> QHash<int, QByteArray> override;

  Q_INVOKABLE void   refresh();
  Q_INVOKABLE void   undo();
  Q_INVOKABLE void   redo();
  Q_INVOKABLE void   moveHeadToCommit(const QString& commitId);
  /// Move the working head to the root: the state with no adjustments.
  Q_INVOKABLE void   moveHeadToRoot();
  Q_INVOKABLE void   checkoutVersion(const QString& versionId);
  Q_INVOKABLE void   createRootVersion(const QString& displayName);
  Q_INVOKABLE void   branchFromCommit(const QString& commitId, const QString& displayName);
  Q_INVOKABLE void   renameVersion(const QString& versionId, const QString& displayName);
  Q_INVOKABLE void   removeVersion(const QString& versionId);
  /// The Version name that @p text gives (NormalizeVersionName); empty for an empty name.
  Q_INVOKABLE QString normalizeVersionName(const QString& text) const;
  /// The name of a new Version: @p pattern, a translated "Version %1", with the next number.
  Q_INVOKABLE QString defaultVersionName(const QString& pattern) const;
  /// True when renaming a Version called @p current to @p requested changes nothing.
  Q_INVOKABLE bool isUnchangedVersionName(const QString& current, const QString& requested) const;

 signals:
  void EditorSessionChanged();
  void StateChanged();

 private:
  void                                     SetSnapshot(altraw::EditorHistorySnapshot snapshot);
  void                                     DisconnectSession();
  /// Resolve the presentation for one commit, reusing a cached entry when the
  /// immutable commit hash matches. Avoids re-parsing commit JSON on every
  /// projection for unchanged rows.
  auto                                     PresentationFor(const altraw::EditorHistoryCommit& commit)
      -> EditorHistoryCommitPresentation;
  /// Apply a new commit list with incremental row operations: insert/remove
  /// only the changed rows and emit targeted dataChanged for position/role
  /// changes instead of resetting or repainting the whole list.
  void                                     ApplyCommits(std::vector<altraw::EditorHistoryCommit> commits);

  QObject*                                 editor_session_object_ = nullptr;
  EditorSessionController*                 editor_session_        = nullptr;
  QMetaObject::Connection                  history_connection_;
  EditorVersionListModel*                  versions_ = nullptr;
  std::vector<altraw::EditorHistoryCommit>             commits_;
  std::vector<EditorHistoryCommitPresentation>         presentations_;
  std::unordered_map<altraw::commit_hash_t, EditorHistoryCommitPresentation>
                                                      presentation_cache_;
  bool                                     can_undo_       = false;
  bool                                     can_redo_       = false;
  int                                      redo_count_     = 0;
  bool                                     recovered_head_ = false;
  QString                                  active_version_id_;
  QString                                  active_head_commit_;
  QString                                  active_version_display_name_;
};

void RegisterEditorHistoryQmlTypes();

}  // namespace altraw::ui
