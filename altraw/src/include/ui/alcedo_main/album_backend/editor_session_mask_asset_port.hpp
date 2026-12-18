//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/editor_session_ports.hpp"
#include "app/pipeline_service.hpp"
#include "edit/mask/mask_asset.hpp"
#include "edit/runtime/mask_asset_reader.hpp"

namespace altraw::ui {

/**
 * @brief AI Mask asset store of the editor over the project PipelineMgmtService (SM5 M18).
 *
 * Owns no state: each call resolves the service of the open project and forwards to it, which
 * takes the database connection at the call. Exceptions become the error text.
 */
class EditorSessionMaskAssetPort final : public altraw::IEditorMaskAssetPort {
 public:
  /// @p pipeline_service resolves the service of the open project; null when no project is open.
  explicit EditorSessionMaskAssetPort(
      std::function<std::shared_ptr<altraw::PipelineMgmtService>()> pipeline_service);

  auto PutMaskAsset(const altraw::MaskAsset& asset, std::string* error) -> bool override;
  auto ReadMaskAsset(const altraw::MaskAssetKey& key, altraw::MaskAsset* asset, std::string* error)
      -> bool override;

 private:
  std::function<std::shared_ptr<altraw::PipelineMgmtService>()> pipeline_service_;
};

/**
 * @brief Mask asset reader of the editor executor: reads from the project that is open now.
 *
 * The editor render port and its executor live for the application, so the reader resolves the
 * PipelineMgmtService of the open project at each read instead of binding one project.
 * Thread: reads may run on the editor render thread while the UI thread opens another project;
 * the resolver returns a shared owner, so the service stays valid for the read.
 */
class CurrentProjectMaskAssetReader final : public altraw::MaskAssetReader {
 public:
  /// @p pipeline_service resolves the service of the open project; null when no project is open.
  explicit CurrentProjectMaskAssetReader(
      std::function<std::shared_ptr<altraw::PipelineMgmtService>()> pipeline_service);

  /**
   * @throws std::runtime_error "No project is open to read Mask asset <key>", or the store error
   *         of PipelineMgmtService::ReadMaskAsset.
   */
  [[nodiscard]] auto Read(const altraw::MaskAssetKey& key) const -> altraw::MaskAsset override;

 private:
  std::function<std::shared_ptr<altraw::PipelineMgmtService>()> pipeline_service_;
};

}  // namespace altraw::ui
