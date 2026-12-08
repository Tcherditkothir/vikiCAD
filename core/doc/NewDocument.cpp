#include "doc/NewDocument.h"

#include "pcb/CrossSelect.h"

namespace viki {

NewDocumentResult newDocument(const QString& kind)
{
    const pcb::DocSide side = pcb::sideFromDocKey(kind);
    if (side == pcb::DocSide::None)
        return {nullptr, QStringLiteral("unknown document kind '%1' (expected schematic or pcb)")
                             .arg(kind)};

    auto doc = std::make_unique<Document>();
    // modeDocKey() is the ONE spelling of a side in a machine-readable field;
    // storing its result here makes `query ui`, the chip, the title and the CLI
    // reply agree without any of them knowing how a document was created.
    doc->setDocKind(QLatin1String(pcb::modeDocKey(side)));
    return {std::move(doc), QString()};
}

} // namespace viki
