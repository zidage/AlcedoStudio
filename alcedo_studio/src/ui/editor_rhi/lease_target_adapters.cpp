//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/lease_target_adapters.hpp"

#include <QtGui/rhi/qrhi.h>
#include <QtGui/rhi/qrhi_platform.h>

#include <QDebug>
#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "ui/editor_rhi/native_resource_counters.hpp"

namespace alcedo::editor_rhi {

auto MakeLeaseTargetAdapter(EditorBackend backend) -> std::unique_ptr<ILeaseTargetAdapter> {
  switch (backend) {
    case EditorBackend::Cuda:
    case EditorBackend::OpenCl:
    case EditorBackend::Metal:
      return std::make_unique<UnsupportedLeaseTargetAdapter>(backend);
    case EditorBackend::Vulkan:
      return std::make_unique<VulkanLeaseAdapter>();
  }
  return std::make_unique<UnsupportedLeaseTargetAdapter>(backend);
}

auto ProducerAcquireWritable(const WritableTargetLease& lease) -> bool {
  if (lease.writable_kind == LeaseWritableResourceKind::VulkanImage) {
    return VulkanProducerWaitReusable(lease.writable_resource);
  }
  return lease.writable_resource != 0;
}

auto ProducerReleaseWritable(const WritableTargetLease& lease) -> bool {
  (void)lease;
  return true;
}

auto ProducerWritableIdle(LeaseWritableResourceKind kind, std::uintptr_t writable_resource)
    -> bool {
  if (kind == LeaseWritableResourceKind::VulkanImage) {
    return VulkanProducerWritableIdle(writable_resource);
  }
  return true;
}

auto ProducerWaitWritableComplete(const WritableTargetLease& lease) -> bool {
  if (lease.writable_kind == LeaseWritableResourceKind::CudaArray) {
    return false;
  }
  return true;
}

}  // namespace alcedo::editor_rhi
