#include "p3_draft.hpp"

namespace rivive::p3_draft {

DesktopPresenter::DesktopPresenter(DesktopView& view, IncidentOrchestrator& core,
                                   ControllerRuntime& runtime)
    : view_(view), core_(core), runtime_(runtime) {}

Status DesktopPresenter::saveSettings(const TargetConfiguration& configuration) {
    return runtime_.requestSettingsSave(configuration);
}

Status DesktopPresenter::submitDecision(const IncidentEvent& approvalEvent) {
    if (!std::holds_alternative<Approval>(approvalEvent.payload)) {
        return Error{ErrorCode::InvalidArgument, "Expected an approval or rejection."};
    }
    return core_.enqueue(approvalEvent);
}

// UI thread. The core publishes a value copy and retains all decision authority.
void DesktopPresenter::refresh() {
    const auto snapshot = core_.view();
    if (const auto* value = std::get_if<OperatorView>(&snapshot)) {
        view_.render(*value);
    } else {
        view_.showError(std::get<Error>(snapshot));
    }
}

Status DesktopPresenter::requestHistory(std::size_t offset, std::size_t limit) {
    return core_.requestHistory(offset, limit);
}

} // namespace rivive::p3_draft
