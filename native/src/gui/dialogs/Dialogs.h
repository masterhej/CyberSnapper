#pragma once

#include "core/JsonUtil.h"
#include "gui/AgentClient.h"
#include "gui/AppState.h"
#include "gui/Theme.h"

#include <nuski/core/event_loop.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/layout.h>
#include <nuski/ui/overlays.h>
#include <nuski/ui/text_controls.h>
#include <nuski/ui/ui_context.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

// Narrow interface implemented by AppWindow for views and dialogs.
class AppHost {
public:
  virtual ~AppHost() = default;

  virtual nuski::EventLoop &loop() = 0;
  virtual nuski::ui::UiContext &uiContext() = 0;
  virtual nuski::ui::OverlayStack &overlayStack() = 0;
  virtual AgentClient &agent() = 0;
  virtual AppState &state() = 0;
  virtual bool headlessScreenshotMode() const noexcept = 0;

  virtual void requestRepaint() = 0;
  virtual void showToast(const std::string &title, const std::string &body = {},
                         nuski::ui::ToastSeverity severity = nuski::ui::ToastSeverity::Info,
                         int durationMs = 3500) = 0;
  virtual void setStatusMessage(const std::string &message, int durationMs = 4000) = 0;

  virtual void navigateToTab(int tabIndex) = 0;
  virtual void openReviewComparison(const std::string &comparisonId) = 0;
  virtual void openTargetSet(const std::string &targetSetId) = 0;

  virtual void refreshAll() = 0;
  virtual void refreshProjects() = 0;
  virtual void refreshProfiles() = 0;
  virtual void refreshDashboard() = 0;
  virtual void refreshTargetSets() = 0;
  virtual void refreshJobs() = 0;
  virtual void refreshComparisons() = 0;
  virtual void refreshBaselines() = 0;
  virtual void refreshSchedules() = 0;
  virtual void refreshSettings() = 0;

  virtual void requestBrowserInstall(const std::string &engine, bool force = false) = 0;
  virtual void requestBrowserVerification(const std::string &engine) = 0;

  virtual void applyToolbarPreferences() = 0;
  virtual void resetSavedLayout() = 0;
  virtual void openToolbarCustomizer() = 0;
  virtual void openProfileManager(const JsonObj &profileDraft,
                                  std::string initialTab = {},
                                  bool tightPresentationCapture = false) = 0;
  virtual void openContentBlockingDialog(const JsonObj &settingsDraft,
                                         std::function<void(const JsonObj &)> onAccepted) = 0;
  virtual void openScheduleEditor(const JsonObj &existingSchedule = {}) = 0;

  virtual void showConfirm(const std::string &title, const std::string &message,
                           const std::string &confirmLabel,
                           std::function<void()> onConfirm, bool danger = false) = 0;
  virtual void showMessage(const std::string &title, const std::string &message) = 0;
  virtual void showTextInput(const std::string &title, const std::string &prompt,
                             const std::string &initial,
                             std::function<void(const std::string &)> onAccepted,
                             bool multiline = false) = 0;
  virtual void promptForAutostart() = 0;
};

// Reusable modal for configuring profile content blocking: curated subscription
// filter lists, consent strategy, site exceptions, and project custom rulesets.
class ContentBlockingDialog final : public nuski::ui::ModalDialog {
public:
  ContentBlockingDialog(const JsonObj &settings, RpcInvoker rpc);

  JsonObj settings() const;
  std::size_t rulesetCount() const noexcept { return m_rulesets.size(); }
  bool isRulesetChecked(std::size_t index) const noexcept;
  bool isEditorEnabled() const noexcept;

  bool onKey(const nuski::ui::KeyEvent &e, nuski::ui::UiContext &c) override;

  nuski::Signal<JsonObj> settingsAccepted;

private:
  struct RulesetEntry {
    std::string id;
    bool checked = false;
    bool staged = false;
    JsonObj data;
    nuski::ui::CheckBox *check = nullptr;
    nuski::ui::Button *selectBtn = nullptr;
  };

  struct ActionRowWidgets {
    nuski::ui::LineEdit *domains = nullptr;
    nuski::ui::LineEdit *selector = nullptr;
    SelectBox *action = nullptr;
    nuski::ui::LineEdit *delayMs = nullptr;
  };

  void refreshSubscriptionStatus();
  void loadRulesets();
  void rebuildRulesetList();
  void showRulesetRow(int index);
  void addNewRuleset();
  void addActionRow(const JsonObj &action = {});
  void removeLastActionRow();
  void markDirty();
  JsonObj editorRuleset() const;
  std::string validateRuleset(const JsonObj &ruleset) const;
  void showError(const std::string &msg);
  void acceptDialog();

  RpcInvoker m_rpc;
  bool m_enabled = true;
  bool m_filling = false;
  std::vector<std::string> m_initialSelectedRulesetIds;

  std::vector<std::string> m_subscriptionIds;
  std::vector<nuski::ui::CheckBox *> m_subscriptionChecks;
  SelectBox *m_consentStrategy = nullptr;
  nuski::ui::LineEdit *m_disabledDomains = nullptr;

  nuski::ui::FlexBox *m_rulesetsSection = nullptr;
  nuski::ui::FlexBox *m_rulesetListBox = nullptr;
  nuski::ui::Button *m_addRulesetBtn = nullptr;
  nuski::ui::FlexBox *m_editorBox = nullptr;
  nuski::ui::LineEdit *m_rulesetName = nullptr;
  nuski::ui::TextEdit *m_rulesText = nullptr;
  nuski::ui::FlexBox *m_actionsListBox = nullptr;
  StyledLabel *m_errorLabel = nullptr;

  std::vector<RulesetEntry> m_rulesets;
  std::vector<ActionRowWidgets> m_actionRows;
  int m_currentRulesetIndex = -1;
};

// Dialog factories pushed onto AppHost::overlayStack().
std::unique_ptr<nuski::ui::ModalDialog> createProfileManagerDialog(
    AppHost &host, const JsonObj &profileDraft, std::string initialTab,
    bool tightPresentationCapture, std::function<void()> onSaved = {});

std::unique_ptr<nuski::ui::ModalDialog> createScheduleEditorDialog(
    AppHost &host, const JsonObj &existingSchedule, std::function<void()> onSaved = {});

std::unique_ptr<nuski::ui::ModalDialog> createToolbarCustomizerDialog(AppHost &host);
std::unique_ptr<nuski::ui::ModalDialog> createFirstRunDialog(AppHost &host);
std::unique_ptr<nuski::ui::ModalDialog> createAboutDialog(AppHost &host);
std::unique_ptr<nuski::ui::ModalDialog> createTextInputDialog(
    std::string title, std::string prompt, std::string initial, bool multiline,
    std::function<void(const std::string &)> onAccepted);
std::unique_ptr<nuski::ui::ModalDialog> createMessageDialog(std::string title,
                                                            std::string message);

} // namespace CyberSnapper::Gui
