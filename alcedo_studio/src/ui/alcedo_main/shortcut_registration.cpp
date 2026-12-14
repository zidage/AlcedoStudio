//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file shortcut_registration.cpp
/// @brief Built-in shortcut command table: ids, labels, scopes, defaults.

#include <QCoreApplication>
#include <QKeyCombination>

#include "ui/alcedo_main/shortcut_registry.hpp"

namespace alcedo::ui {
namespace {

auto Chord(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) -> ShortcutInput {
  return ShortcutInput{ShortcutInputKind::KeyChord, key, modifiers};
}

auto Modifier(Qt::KeyboardModifier modifier) -> ShortcutInput {
  return ShortcutInput{ShortcutInputKind::Modifier, Qt::Key_unknown,
                       Qt::KeyboardModifiers{modifier}};
}

void AddSpec(ShortcutRegistry* registry, const char* id, const char* group, const char* description,
             QList<ShortcutInput> defaults, const char* scope, ShortcutInputKind kind,
             bool auto_repeat) {
  ShortcutBindingSpec spec;
  spec.id               = QString::fromLatin1(id);
  spec.group            = QCoreApplication::translate("ShortcutRegistry", group);
  spec.description      = QCoreApplication::translate("ShortcutRegistry", description);
  spec.default_bindings = std::move(defaults);
  spec.scope            = QString::fromLatin1(scope);
  spec.input_kind       = kind;
  spec.auto_repeat      = auto_repeat;
  registry->Register(std::move(spec));
}

// Library and Editor share defaults and register their commands in separate scopes.
void RegisterPhotoFlagShortcuts(ShortcutRegistry* registry, bool editor) {
  struct PhotoShortcut {
    const char*           library_id;
    const char*           editor_id;
    const char*           description;
    Qt::Key               key;
    Qt::KeyboardModifiers modifiers;
  };
  static constexpr PhotoShortcut actions[]{
      {"library.pickPhoto", "editor.pickPhoto", QT_TRANSLATE_NOOP("ShortcutRegistry", "Pick photo"),
       Qt::Key_K, Qt::NoModifier},
      {"library.clearPhotoFlag", "editor.clearPhotoFlag",
       QT_TRANSLATE_NOOP("ShortcutRegistry", "Clear photo flag"), Qt::Key_U, Qt::NoModifier},
      {"library.markPhotoForDeletion", "editor.markPhotoForDeletion",
       QT_TRANSLATE_NOOP("ShortcutRegistry", "Mark photo for deletion"), Qt::Key_X, Qt::NoModifier},
      {"library.pickPhotoAndAdvance", "editor.pickPhotoAndAdvance",
       QT_TRANSLATE_NOOP("ShortcutRegistry", "Pick photo and advance"), Qt::Key_K,
       Qt::ShiftModifier},
      {"library.clearPhotoFlagAndAdvance", "editor.clearPhotoFlagAndAdvance",
       QT_TRANSLATE_NOOP("ShortcutRegistry", "Clear photo flag and advance"), Qt::Key_U,
       Qt::ShiftModifier},
      {"library.markPhotoForDeletionAndAdvance", "editor.markPhotoForDeletionAndAdvance",
       QT_TRANSLATE_NOOP("ShortcutRegistry", "Mark photo for deletion and advance"), Qt::Key_X,
       Qt::ShiftModifier},
  };
  for (const auto& action : actions) {
    AddSpec(registry, editor ? action.editor_id : action.library_id, editor ? "Editor" : "Library",
            action.description, {Chord(action.key, action.modifiers)},
            editor ? shortcut_scope::kWorkspaceEditor : shortcut_scope::kWorkspaceLibrary,
            ShortcutInputKind::KeyChord, false);
  }
}

}  // namespace

void RegisterLibraryShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults,
                        ShortcutInputKind kind = ShortcutInputKind::KeyChord) {
    AddSpec(registry, id, "Library", description, std::move(defaults),
            shortcut_scope::kWorkspaceLibrary, kind, false);
  };
  RegisterPhotoFlagShortcuts(registry, false);
  add(shortcut_id::kLibrarySelectAll, "Select all", {Chord(Qt::Key_A, Qt::ControlModifier)});
  add(shortcut_id::kLibraryExtendSelection, "Extend selection", {Modifier(Qt::ShiftModifier)},
      ShortcutInputKind::Modifier);
  add(shortcut_id::kLibraryToggleSelection, "Toggle selection", {Modifier(Qt::ControlModifier)},
      ShortcutInputKind::Modifier);
  add(shortcut_id::kLibrarySaveProject, "Save project", {Chord(Qt::Key_S, Qt::ControlModifier)});
}

void RegisterEditorShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults) {
    AddSpec(registry, id, "Editor", description, std::move(defaults),
            shortcut_scope::kWorkspaceEditor, ShortcutInputKind::KeyChord, false);
  };
  RegisterPhotoFlagShortcuts(registry, true);
  add(shortcut_id::kEditorUndo, "Undo", {Chord(Qt::Key_Z, Qt::ControlModifier)});
  add(shortcut_id::kEditorRedo, "Redo", {Chord(Qt::Key_R, Qt::ControlModifier)});
  add(shortcut_id::kEditorSaveCurrentImage, "Save current image",
      {Chord(Qt::Key_S, Qt::ControlModifier)});
  // Rating of the open photo (#1321): the bare digits, as in the Library (#1240). The viewport
  // zoom takes Ctrl+1 and Home.
  add(shortcut_id::kEditorClearRating, "Clear rating", {Chord(Qt::Key_0)});
  add(shortcut_id::kEditorRate1, "Rate 1 star", {Chord(Qt::Key_1)});
  add(shortcut_id::kEditorRate2, "Rate 2 stars", {Chord(Qt::Key_2)});
  add(shortcut_id::kEditorRate3, "Rate 3 stars", {Chord(Qt::Key_3)});
  add(shortcut_id::kEditorRate4, "Rate 4 stars", {Chord(Qt::Key_4)});
  add(shortcut_id::kEditorRate5, "Rate 5 stars", {Chord(Qt::Key_5)});
  // The color probe (#1388): P pins the live sample, Shift+P removes the pins, Alt+P turns the
  // probe off and on (#1404).
  add(shortcut_id::kEditorPinColorSample, "Pin color sample", {Chord(Qt::Key_P)});
  add(shortcut_id::kEditorClearColorSamples, "Remove color sample pins",
      {Chord(Qt::Key_P, Qt::ShiftModifier)});
  add(shortcut_id::kEditorToggleColorProbe, "Turn color probe on or off",
      {Chord(Qt::Key_P, Qt::AltModifier)});
  // The white balance eyedropper of the shown page (#1458): W arms and disarms it. W had no
  // binding in any scope.
  add(shortcut_id::kEditorWhiteBalanceEyedropper, "White balance eyedropper", {Chord(Qt::Key_W)});
}

void RegisterFilmstripShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults,
                        bool auto_repeat) {
    AddSpec(registry, id, "Filmstrip", description, std::move(defaults),
            shortcut_scope::kEditorFilmstrip, ShortcutInputKind::KeyChord, auto_repeat);
  };
  add(shortcut_id::kFilmstripPreviousImage, "Previous image", {Chord(Qt::Key_Left)}, true);
  add(shortcut_id::kFilmstripNextImage, "Next image", {Chord(Qt::Key_Right)}, true);
  add(shortcut_id::kFilmstripSelectAll, "Select all filmstrip images",
      {Chord(Qt::Key_A, Qt::ControlModifier)}, false);
}

void RegisterVersionsShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  AddSpec(registry, shortcut_id::kVersionsCreateDefaultFromRoot, "Versions",
          "Create default version from root", {Chord(Qt::Key_A, Qt::ControlModifier)},
          shortcut_scope::kEditorVersions, ShortcutInputKind::KeyChord, false);
}

void RegisterLutShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults) {
    AddSpec(registry, id, "LUT", description, std::move(defaults), shortcut_scope::kEditorLut,
            ShortcutInputKind::KeyChord, true);
  };
  // The LUT browser is a tile grid (LUT library plan L6A): Left/Right step one tile,
  // Up/Down one row.
  add(shortcut_id::kLutSelectPrevious, "Select previous LUT", {Chord(Qt::Key_Left)});
  add(shortcut_id::kLutSelectNext, "Select next LUT", {Chord(Qt::Key_Right)});
  add(shortcut_id::kLutSelectAbove, "Select LUT above", {Chord(Qt::Key_Up)});
  add(shortcut_id::kLutSelectBelow, "Select LUT below", {Chord(Qt::Key_Down)});
}

void RegisterMaskShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults) {
    AddSpec(registry, id, "Masks", description, std::move(defaults),
            shortcut_scope::kEditorMaskEdit, ShortcutInputKind::KeyChord, false);
  };
  add(shortcut_id::kMaskFinishEdit, "Finish mask edit", {Chord(Qt::Key_Escape)});
  add(shortcut_id::kMaskDeleteSelection, "Delete selected mask item", {Chord(Qt::Key_Delete)});
  add(shortcut_id::kMaskConfirmEdit, "Confirm mask edit",
      {Chord(Qt::Key_Return), Chord(Qt::Key_Enter)});
}

void RegisterComparisonShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  AddSpec(registry, shortcut_id::kComparisonClose, "Comparison", "Close comparison",
          {Chord(Qt::Key_Escape)}, shortcut_scope::kEditorComparison, ShortcutInputKind::KeyChord,
          false);
}

void RegisterNodesPanelShortcuts(ShortcutRegistry* registry) {
  if (registry == nullptr) {
    return;
  }
  auto add = [registry](const char* id, const char* description, QList<ShortcutInput> defaults,
                        ShortcutInputKind kind        = ShortcutInputKind::KeyChord,
                        bool              auto_repeat = false) {
    AddSpec(registry, id, "Nodes", description, std::move(defaults), shortcut_scope::kEditorNodes,
            kind, auto_repeat);
  };
  add(shortcut_id::kNodesAddColorGrade, "Add Color Grade",
      {Chord(Qt::Key_Plus, Qt::ControlModifier), Chord(Qt::Key_Equal, Qt::ControlModifier),
       Chord(Qt::Key_Plus, Qt::ControlModifier | Qt::ShiftModifier),
       Chord(Qt::Key_Equal, Qt::ControlModifier | Qt::ShiftModifier)});
  add(shortcut_id::kNodesFitGraph, "Fit", {Chord(Qt::Key_0, Qt::ControlModifier)});
  add(shortcut_id::kNodesRenameColorGrade, "Rename Color Grade", {Chord(Qt::Key_F2)});
  add(shortcut_id::kNodesDeleteSelection, "Delete selected nodes", {Chord(Qt::Key_Delete)});
  add(shortcut_id::kNodesBeginConnect, "Connect", {Chord(Qt::Key_C)});
  add(shortcut_id::kNodesCompleteConnect, "Complete Connect",
      {Chord(Qt::Key_Return), Chord(Qt::Key_Enter)});
  add(shortcut_id::kNodesSelectPrevious, "Select previous node", {Chord(Qt::Key_Up)},
      ShortcutInputKind::KeyChord, true);
  add(shortcut_id::kNodesSelectNext, "Select next node", {Chord(Qt::Key_Down)},
      ShortcutInputKind::KeyChord, true);
  add(shortcut_id::kNodesSelectDevelop, "Select Develop", {Chord(Qt::Key_Home)});
  add(shortcut_id::kNodesSelectDrt, "Select DRT/Post", {Chord(Qt::Key_End)});
  add(shortcut_id::kNodesCancel, "Cancel", {Chord(Qt::Key_Escape)});
  add(shortcut_id::kNodesExtendSelection, "Extend node selection", {Modifier(Qt::ShiftModifier)},
      ShortcutInputKind::Modifier);
}

void RegisterBuiltinShortcuts(ShortcutRegistry* registry) {
  RegisterLibraryShortcuts(registry);
  RegisterEditorShortcuts(registry);
  RegisterFilmstripShortcuts(registry);
  RegisterVersionsShortcuts(registry);
  RegisterLutShortcuts(registry);
  RegisterMaskShortcuts(registry);
  RegisterComparisonShortcuts(registry);
  RegisterNodesPanelShortcuts(registry);
}

}  // namespace alcedo::ui
