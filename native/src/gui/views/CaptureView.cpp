#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct CaptureView::Impl {};
CaptureView::CaptureView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
CaptureView::~CaptureView() = default;
void CaptureView::refreshProfiles() {}
void CaptureView::refreshTargetSets() {}
void CaptureView::refreshJobs() {}
void CaptureView::refreshBrowserStates() {}
void CaptureView::applyCaptureEventUi(const std::string &) {}
void CaptureView::resetForProjectChange() {}
void CaptureView::seedUrlsIfEmpty(const std::string &) {}
bool CaptureView::hasProfilesAndViewports() const { return false; }
bool CaptureView::isReadyForScreenshot() const { return false; }
JsonObj CaptureView::currentProfileDraft() const { return {}; }
JsonObj CaptureView::currentContentBlockingDraft() const { return {}; }
void CaptureView::setContentBlockingDraft(const JsonObj &) {}
void CaptureView::saveLayoutState(AppSettings &) const {}
void CaptureView::restoreLayoutState(const AppSettings &) {}
void CaptureView::resetLayoutState() {}

} // namespace CyberSnapper::Gui
