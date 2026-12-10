#pragma once
#include "RichSupport.h"
#include "../core/Phase3Models.h"

namespace fp::ui {
bool isHostRequest(std::wstring_view path) noexcept;
void setPhase3Notice(PreviewDocument& doc, std::wstring code);
MarkdownDocument notebookMarkdown(NotebookPreview book, bool zh);
GraphvizPreview stagedGraph(std::wstring_view body, bool truncated);
std::wstring graphSummary(const GraphvizPreview& graph, bool zh);
PreviewDocument hostDocument(HostProtocolRequest& request);
OverviewDocument hostOverview(HostOverview data);
struct StagedInput {
    std::vector<std::unique_ptr<void, LocalInput::Close>> pins;
    bool open(const HostProtocolRequest& request, PreviewDocument& doc);
};
}
