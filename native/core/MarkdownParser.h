#pragma once

#include "PreviewModel.h"

#include <string_view>

namespace fp {

// parseMarkdownDocument reduces supported README HTML to the same inline
// Markdown used by the renderer: strong, code, line breaks, and image labels.
// Generated image labels use the inert destination `badge`, never a source URL.

enum class MermaidKind { Unknown, Flowchart, Sequence, State, Class, EntityRelationship, Pie };
struct MermaidNode {
    std::wstring id, label;
    std::wstring value; // Pie slice value; otherwise empty.
};
struct MermaidEdge {
    uint32_t from = 0, to = 0; // Indexes in MermaidDiagram::nodes.
    std::wstring label, connector;
};
struct MermaidDiagram {
    MermaidKind kind = MermaidKind::Unknown;
    std::wstring title, direction;
    std::vector<MermaidNode> nodes;
    std::vector<MermaidEdge> edges; // In source order, including sequence steps.
    bool partial = false;         // Unsupported syntax or limits; use the inert block.text as fallback.
};

std::wstring prettifyMarkdownMath(std::wstring_view formula);
MermaidDiagram parseMermaidDiagram(std::wstring_view source);

} // namespace fp
