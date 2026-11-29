#include "chat_markdown.h"

#include "pr/markdown.h"

#include <algorithm>
#include <memory>

namespace nexus {
namespace {

struct Writer {
    ChatMarkdown paragraphs;
    struct List { bool ordered; uint64_t next; size_t firstParagraph, columns; };
    std::vector<List> lists;
    std::string marker, href;
    int strong = 0, emphasis = 0, code = 0, codeBlock = 0, quote = 0;
    unsigned heading = 0;
    bool preserveBreaks = false;
    bool newParagraph = true;
    bool inTable = false;

    bool inImage = false;       // inside a path image: its description goes to its alt, not the text
    std::string alt;

    void put(std::string_view text) {
        if (text.empty()) return;
        if (inImage) {
            alt.append(text);
            return;
        }
        if (newParagraph && !inTable) {
            paragraphs.emplace_back();
            newParagraph = false;
            auto& paragraph = paragraphs.back();
            paragraph.depth = lists.size();
            paragraph.marker.swap(marker);
            if (quote) paragraph.runs.push_back({"│ ", PrKitTextRole_Body, {}});

        }
        const auto role = code || codeBlock ? PrKitTextRole_Mono : heading == 1 ? PrKitTextRole_Title :
            heading ? PrKitTextRole_Heading : strong ? PrKitTextRole_Strong :
            emphasis ? PrKitTextRole_BodyItalic : PrKitTextRole_Body;
        auto& runs = inTable ? paragraphs.back().tableRows.back().back().runs : paragraphs.back().runs;
        if (!runs.empty() && runs.back().role == role && runs.back().href == href && runs.back().inlineCode == (code > 0)) runs.back().text.append(text);
        else runs.push_back({std::string(text), static_cast<PrKitTextRole>(role), href, code > 0});
    }

    void visit(const PrMarkdownStep& s) {
        if (s.kind == PrMarkdownStepKind_Text) {
            put({s.text.data, s.text.size});
            return;
        }
        const bool enter = s.kind == PrMarkdownStepKind_Enter;
        const int delta = enter ? 1 : -1;
        switch (s.node) {
        case PrMarkdownNodeKind_CodeBlock: newParagraph = true; codeBlock += delta; break;
        case PrMarkdownNodeKind_Code: code += delta; break;
        case PrMarkdownNodeKind_Heading: heading = enter ? s.level : 0; newParagraph = true; break;
        case PrMarkdownNodeKind_BlockQuote: quote += delta; newParagraph = true; break;
        case PrMarkdownNodeKind_Strong: strong += delta; break;
        case PrMarkdownNodeKind_Emphasis: emphasis += delta; break;
        case PrMarkdownNodeKind_Paragraph:
        case PrMarkdownNodeKind_HtmlBlock: newParagraph = true; break;
        case PrMarkdownNodeKind_ThematicBreak:
            newParagraph = true;
            if (enter) put("────");
            break;
        case PrMarkdownNodeKind_List:
            if (enter) lists.push_back({s.list == PrMarkdownListKind_Ordered, s.start, paragraphs.size(), 1});
            else {
                const auto list = lists.back();
                for (size_t i = list.firstParagraph; i < paragraphs.size(); ++i) {
                    auto& p = paragraphs[i];
                    if (p.depth == lists.size()) p.markerColumns = list.columns;
                    else p.ancestorColumns += list.columns;
                }
                lists.pop_back();
            }
            break;
        case PrMarkdownNodeKind_Item:
            newParagraph = true;
            if (enter && !lists.empty()) {
                auto& list = lists.back();
                marker = list.ordered ? std::to_string(list.next++) + "." : "•";
                size_t columns = list.ordered ? marker.size() : 1;
                if (s.task != PrMarkdownTask_None) {
                    marker += s.task == PrMarkdownTask_Checked ? " ☑" : " ☐";
                    columns += 2;
                }
                marker += " ";
                list.columns = std::max(list.columns, columns);
            } else marker.clear();
            break;
        case PrMarkdownNodeKind_Table:
            if (enter) paragraphs.emplace_back();
            inTable = enter;
            newParagraph = true;
            break;
        case PrMarkdownNodeKind_TableRow:
            if (enter) paragraphs.back().tableRows.emplace_back();
            break;
        case PrMarkdownNodeKind_TableCell:
            if (enter) {
                auto& cell = paragraphs.back().tableRows.back().emplace_back();
                cell.align = s.alignment == PrMarkdownAlignment_Right ? PrKitTextAlign_End :
                    s.alignment == PrMarkdownAlignment_Center ? PrKitTextAlign_Center : PrKitTextAlign_Start;
            }
            if (s.header) strong += delta;
            break;
        case PrMarkdownNodeKind_SoftBreak: if (enter) put(preserveBreaks ? "\n" : " "); break;
        case PrMarkdownNodeKind_HardBreak: if (enter) put("\n"); break;
        case PrMarkdownNodeKind_Link: {
            href.clear();
            if (enter && s.destination.size) {
                const std::string_view url{s.destination.data, s.destination.size};
                if (url.starts_with("https://") || url.starts_with("http://")) href = url;
            }
            break;
        }
        case PrMarkdownNodeKind_Image:
            // A local file by its absolute path: its own paragraph, the image itself (the server reads it).
            if (s.destination.size && s.destination.data[0] == '/' && (enter || inImage)) {
                if (enter) {
                    inImage = true;
                    alt.clear();
                } else {
                    inImage = false;
                    paragraphs.emplace_back();
                    auto& p = paragraphs.back();
                    p.image.assign(s.destination.data, s.destination.size);
                    p.alt.swap(alt);
                    newParagraph = true;
                }
            } else if (!enter && s.destination.size) {
                put(" ("); put({s.destination.data, s.destination.size}); put(")");
            }
            break;
        default: break;
        }
    }
};

} // namespace

const ChatMarkdown& ChatMarkdownCache::get(std::string_view source, bool preserveBreaks) {
    const auto found = std::find_if(messages_.begin(), messages_.end(),
        [&](const Message& message) { return message.source == source && message.preserveBreaks == preserveBreaks; });
    if (found != messages_.end()) {
        messages_.splice(messages_.begin(), messages_, found);
        return messages_.front().paragraphs;
    }
    PrMarkdownOptions options{};
    options.extensions = PrMarkdownExtensionFlag_TaskLists | PrMarkdownExtensionFlag_Tables | PrMarkdownExtensionFlag_Autolinks;
    options.rawHtml = PrMarkdownRawHtml_Escape;
    options.destinations = PrMarkdownDestinations_Safe;
    std::unique_ptr<PrMarkdown, decltype(&prMarkdownDestroy)> doc(prMarkdownCreate(&options), prMarkdownDestroy);
    prMarkdownParse(doc.get(), {source.data(), source.size()});
    Writer writer;
    writer.preserveBreaks = preserveBreaks;
    prMarkdownWalk(doc.get(), 0, prMarkdownBlockCount(doc.get()),
        [](void* out, const PrMarkdownStep* step) { static_cast<Writer*>(out)->visit(*step); }, &writer);
    messages_.push_front({std::string(source), std::move(writer.paragraphs), preserveBreaks});
    if (messages_.size() > 32) messages_.pop_back();
    return messages_.front().paragraphs;
}

} // namespace nexus
