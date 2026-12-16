#pragma once

#include "Graph/QuestlineGraphSchema.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"

namespace QuestTopology
{
    inline bool IsConditionSlot(const UEdGraphPin& Pin)
    {
        return Pin.Direction == EGPD_Input && Pin.PinType.PinCategory == TEXT("QuestPrerequisite")
            && Pin.PinName.ToString().StartsWith(TEXT("Condition_"));
    }

    inline bool ExceedsDefaultCapacity(const UEdGraphPin& Input, int32 WireCount)
    {
        return Input.Direction == EGPD_Input && Input.PinType.PinCategory == TEXT("QuestPrerequisite")
            && WireCount > 1;
    }

    // CanCreateConnection describes the NEXT operation. An existing edge must
    // never be proposed again to a schema that may already be at capacity.
    // Check the stock invariant statically. For an extension, Connect and
    // CompilePrerequisiteExpression own the actual edit and its interpretation.
    inline bool OverCapacity(const UEdGraphPin& Input, int32 WireCount)
    {
        if (!ExceedsDefaultCapacity(Input, WireCount)) return false;
        const auto* Schema = Input.GetOwningNode()->GetSchema();
        return !Schema || Schema->GetClass() == UQuestlineGraphSchema::StaticClass();
    }

    inline bool Connect(UEdGraphPin* From, UEdGraphPin* To, FString& Why)
    {
        if (!From || !To || From->GetOwningNode()->GetGraph() != To->GetOwningNode()->GetGraph())
        {
            Why = TEXT("Missing pin or endpoints in different graphs");
            return false;
        }
        if (From->LinkedTo.Contains(To)) return To->LinkedTo.Contains(From);
        const UEdGraphSchema* Schema = From->GetOwningNode()->GetSchema();
        if (!Schema) { Why = TEXT("Missing graph schema"); return false; }
        const FPinConnectionResponse Response = Schema->CanCreateConnection(From, To);
        if (Response.Response == CONNECT_RESPONSE_MAKE && Schema->TryCreateConnection(From, To)) return true;
        Why = Response.Message.IsEmpty() ? TEXT("Schema declined connection") : Response.Message.ToString();
        return false;
    }
}
