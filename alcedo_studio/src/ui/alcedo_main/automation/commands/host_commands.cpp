//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <utility>

#include "app/editor_session_types.hpp"
#include "ui/alcedo_main/automation/automation_command_support.hpp"
#include "ui/alcedo_main/automation/automation_control_commands.hpp"
#include "ui/alcedo_main/automation/automation_host_commands.hpp"

namespace alcedo::automation {
namespace {

auto ObjectSchema(QJsonObject properties = {}, QJsonArray required = {}) -> QJsonObject {
  QJsonObject schema{{"type", "object"}, {"properties", properties}};
  if (!required.isEmpty()) {
    schema.insert("required", required);
  }
  return schema;
}

auto ClosedParamsSchema(QJsonObject properties = {}) -> QJsonObject {
  QJsonObject schema = ObjectSchema(std::move(properties));
  schema.insert("additionalProperties", false);
  return schema;
}

auto ReadProjectState(ui::ApplicationModuleHost& host) -> QJsonObject {
  ui::ProjectModule* project = host.project();
  if (project == nullptr) {
    return QJsonObject{{"loaded", false}, {"entered", false}, {"loading", false}, {"path", ""}};
  }
  const auto& handler = project->handler();
  return QJsonObject{{"loaded", project->ServiceReady()},
                     {"entered", project->ProjectEntered()},
                     {"loading", project->ProjectLoading()},
                     {"path", QString::fromStdWString(handler.package_path().generic_wstring())},
                     {"message", project->ServiceMessage()}};
}

auto ReadEditorState(ui::ApplicationModuleHost& host) -> QJsonObject {
  alcedo::EditorSessionService* service = host.editor_session_service();
  if (service == nullptr) {
    return QJsonObject{
        {"state", alcedo::EditorSessionStateName(alcedo::EditorSessionState::NoImage)},
        {"element_id", 0},
        {"image_id", 0}};
  }
  const alcedo::EditorSessionIdentity identity = service->identity();
  return QJsonObject{{"state", alcedo::EditorSessionStateName(service->state())},
                     {"element_id", static_cast<double>(identity.element_id)},
                     {"image_id", static_cast<double>(identity.image_id)}};
}

}  // namespace

auto ReadAutomationSessionState(ui::ApplicationModuleHost& host, const QString& host_mode)
    -> QJsonObject {
  QJsonArray tasks;
  if (ui::BackgroundTaskController* background_tasks = host.background_tasks()) {
    tasks = QJsonArray::fromVariantList(background_tasks->Tasks());
  }
  const QString workspace =
      host.workspace_router() != nullptr ? host.workspace_router()->workspace() : QString();
  // The headless host has no user, so the agent always holds control there.
  const bool headless = host_mode == QStringLiteral("headless");
  return QJsonObject{{"host_mode", host_mode},
                     {"project", ReadProjectState(host)},
                     {"workspace", workspace},
                     {"editor", ReadEditorState(host)},
                     {"control", AutomationControlState(headless ? nullptr : host.agent_control())},
                     {"tasks", tasks},
                     {"idle", host.IsIdle()}};
}

auto RegisterAutomationHostCommands(AutomationCommandRegistry&   registry,
                                    AutomationHostCommandContext context, QString* error) -> bool {
  if (context.host == nullptr) {
    if (error != nullptr) {
      *error = QStringLiteral("the host commands need an application module host");
    }
    return false;
  }

  AutomationCommandSpec state;
  state.method      = QStringLiteral("state.get");
  state.description = QStringLiteral(
      "Returns the project, workspace, editor session, control state, running tasks, and "
      "whether all application work is idle.");
  state.params_schema = ClosedParamsSchema();
  state.result_schema = ObjectSchema(
      QJsonObject{{"host_mode", QJsonObject{{"type", "string"}}},
                  {"project",
                   ObjectSchema(
                       QJsonObject{
                           {"loaded",
                            QJsonObject{{"type", "boolean"},
                                        {"description", "A project file is loaded."}}},
                           {"entered",
                            QJsonObject{
                                {"type", "boolean"},
                                {"description",
                                 "The loaded project is open in the window. Project and editor "
                                 "commands need it. A loaded project that is not entered (the "
                                 "window shows the start screen) is opened with project.open and "
                                 "its path."}}},
                           {"loading", QJsonObject{{"type", "boolean"},
                                                   {"description", "A project load runs."}}},
                           {"path", QJsonObject{{"type", "string"},
                                                {"description", "The loaded project file."}}},
                           {"message", QJsonObject{{"type", "string"}}}},
                       QJsonArray{"loaded", "entered", "loading", "path"})},
                  {"workspace", QJsonObject{{"type", "string"}}},
                  {"editor", QJsonObject{{"type", "object"}}},
                  {"control", QJsonObject{{"type", "object"}}},
                  {"tasks", QJsonObject{{"type", "array"}}},
                  {"idle", QJsonObject{{"type", "boolean"}}}},
      QJsonArray{"host_mode", "project", "workspace", "editor", "control", "tasks", "idle"});
  state.handler = [host = context.host, host_mode = context.host_mode](const QJsonObject&,
                                                                       AutomationReply reply) {
    reply.SendResult(ReadAutomationSessionState(*host, host_mode));
  };
  if (!registry.Register(std::move(state), error)) {
    return false;
  }

  AutomationCommandSpec shutdown;
  shutdown.method      = QStringLiteral("session.shutdown");
  shutdown.description = QStringLiteral(
      "Shuts the application modules down, which persists the open project, and then ends the "
      "session process. The response arrives after the shutdown.");
  shutdown.changes_state = true;
  // Closing without persistence belongs to project.close. The session shutdown always persists.
  shutdown.params_schema = ClosedParamsSchema(QJsonObject{
      {"persist", QJsonObject{{"type", "boolean"},
                              {"enum", QJsonArray{true}},
                              {"default", true},
                              {"description", "Persist the open project before the exit."}}}});
  shutdown.result_schema = ObjectSchema(
      QJsonObject{{"shut_down", QJsonObject{{"type", "boolean"}}}}, QJsonArray{"shut_down"});
  shutdown.handler = [host = context.host, after_shutdown = std::move(context.after_shutdown)](
                         const QJsonObject&, AutomationReply reply) {
    auto* wait = new AutomationCommandWait(std::move(reply), host);
    if (!host->application_close()->RequestSessionShutdown(
            [host, wait, after_shutdown](bool saved, const QString& message) {
              if (!saved) {
                wait->SendOwnerError(AutomationErrorCode::Failed, message);
                return;
              }
              QMetaObject::invokeMethod(wait, [host, wait, after_shutdown] {
                host->Shutdown();
                wait->SendResult(QJsonObject{{"shut_down", true}});
                if (after_shutdown) {
                  after_shutdown();
                }
              }, Qt::QueuedConnection);
            })) {
      wait->SendOwnerError(AutomationErrorCode::Busy,
                           QStringLiteral("Another close is in progress."));
    }
  };
  return registry.Register(std::move(shutdown), error);
}

}  // namespace alcedo::automation
