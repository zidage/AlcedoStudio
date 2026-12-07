//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/vblank_update_gate.hpp"

#include <QQuickWindow>

#ifdef _WIN32

#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

#include <QCoreApplication>
#include <QEvent>
#include <QSurfaceFormat>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace alcedo::editor_rhi {
namespace {

using Microsoft::WRL::ComPtr;

/// The DXGI output that shows a monitor; null when no adapter reports it.
auto FindOutput(HMONITOR monitor) -> ComPtr<IDXGIOutput> {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
      DXGI_OUTPUT_DESC desc{};
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
        return output;
      }
    }
  }
  return nullptr;
}

/// Holds the update requests of one window and delivers them at the vertical blank.
class VblankUpdateGate final : public QObject {
 public:
  explicit VblankUpdateGate(QQuickWindow* window) : QObject(window), window_(window) {
    window_->installEventFilter(this);
    thread_ = std::thread([this] { Run(); });
  }

  ~VblankUpdateGate() override {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  auto eventFilter(QObject* watched, QEvent* event) -> bool override {
    if (watched != window_ || event->type() != QEvent::UpdateRequest || delivering_) {
      return false;
    }
    if (!held_) {
      held_ = true;
      {
        std::lock_guard lock(mutex_);
        // The native window can change (QWindow::destroy and create), so it is read each time.
        hwnd_  = reinterpret_cast<HWND>(window_->winId());
        armed_ = true;
      }
      wake_.notify_all();
    }
    return true;
  }

 private:
  /// GUI thread, after a vertical blank: starts the held frame.
  void Deliver() {
    if (!held_) {
      return;
    }
    held_       = false;
    delivering_ = true;
    QEvent request(QEvent::UpdateRequest);
    QCoreApplication::sendEvent(window_, &request);
    delivering_ = false;
  }

  void Run() {
    HMONITOR            monitor = nullptr;
    ComPtr<IDXGIOutput> output;
    for (;;) {
      HWND hwnd = nullptr;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return armed_ || stop_; });
        if (stop_) {
          return;
        }
        armed_ = false;
        hwnd   = hwnd_;
      }
      const HMONITOR current = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
      if (current != monitor || !output) {
        monitor = current;
        output  = FindOutput(monitor);
      }
      if (!output || FAILED(output->WaitForVBlank())) {
        // A monitor that sleeps or was removed has no vertical blank: one 60 Hz period instead.
        output.Reset();
        Sleep(16);
      }
      QMetaObject::invokeMethod(this, [this] { Deliver(); }, Qt::QueuedConnection);
    }
  }

  QQuickWindow*           window_     = nullptr;
  /// GUI thread: a request waits for the vertical blank; the gate sends the request itself.
  bool                    held_       = false;
  bool                    delivering_ = false;

  std::mutex              mutex_;
  std::condition_variable wake_;
  bool                    armed_ = false;
  bool                    stop_  = false;
  HWND                    hwnd_  = nullptr;
  std::thread             thread_;
};

}  // namespace

void PrepareVblankUpdateGate() {
  // QWindow::requestUpdate() delivers the request after this idle time (5 ms by default); the
  // gate decides the time of the frame, so the request reaches it at once.
  if (!qEnvironmentVariableIsSet("QT_QPA_UPDATE_IDLE_TIME")) {
    qputenv("QT_QPA_UPDATE_IDLE_TIME", "0");
  }
}

void InstallVblankUpdateGate(QQuickWindow* window) {
  if (!window) {
    return;
  }
  // Swap interval 0: Qt presents with a mode that does not wait (mailbox where the driver has
  // it), so beginFrame returns at once and the gate alone sets the frame rate.
  QSurfaceFormat format = window->requestedFormat();
  format.setSwapInterval(0);
  window->setFormat(format);
  new VblankUpdateGate(window);
}

}  // namespace alcedo::editor_rhi

#else

namespace alcedo::editor_rhi {

void PrepareVblankUpdateGate() {}

void InstallVblankUpdateGate(QQuickWindow* /*window*/) {}

}  // namespace alcedo::editor_rhi

#endif
