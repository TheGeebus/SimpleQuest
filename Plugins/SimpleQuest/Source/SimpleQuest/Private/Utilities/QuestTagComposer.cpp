// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Utilities/QuestTagComposer.h"
#include "Algo/AnyOf.h"

#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"




const FString& FQuestTagComposer::LeafToString(EQuestStateLeaf Leaf)
{
	static const FString S_Live         = TEXT("Live");
	static const FString S_Started      = TEXT("Started");
	static const FString S_Completed    = TEXT("Completed");
	static const FString S_PendingGiver = TEXT("PendingGiver");
	static const FString S_Deactivated  = TEXT("Deactivated");
	static const FString S_Blocked      = TEXT("Blocked");
	static const FString S_Held         = TEXT("Held");
	static const FString S_Unknown      = TEXT("Unknown");

	switch (Leaf)
	{
	case EQuestStateLeaf::Live:         return S_Live;
	case EQuestStateLeaf::Started:      return S_Started;
	case EQuestStateLeaf::Completed:    return S_Completed;
	case EQuestStateLeaf::PendingGiver: return S_PendingGiver;
	case EQuestStateLeaf::Deactivated:  return S_Deactivated;
	case EQuestStateLeaf::Blocked:      return S_Blocked;
	case EQuestStateLeaf::Held:         return S_Held;
	}
	return S_Unknown;
}

EQuestTagKind FQuestTagComposer::ClassifyTag(FName TagName)
{
	if (TagName.IsNone()) return EQuestTagKind::Unknown;
	const FString TagStr = TagName.ToString();
	if (TagStr.StartsWith(StateNamespace))           return EQuestTagKind::State;
	if (TagStr.StartsWith(OutcomeNamespace))         return EQuestTagKind::Outcome;
	if (TagStr.StartsWith(PrereqRuleNamespace))      return EQuestTagKind::PrereqRule;
	if (TagStr.StartsWith(ActivationGroupNamespace)) return EQuestTagKind::ActivationGroup;
	if (TagStr.StartsWith(IdentityNamespace))        return EQuestTagKind::Identity;
	return EQuestTagKind::Unknown;
}

bool FQuestTagComposer::IsIdentityTag(FName TagName)        { return ClassifyTag(TagName) == EQuestTagKind::Identity; }
bool FQuestTagComposer::IsStateTag(FName TagName)           { return ClassifyTag(TagName) == EQuestTagKind::State; }
bool FQuestTagComposer::IsOutcomeTag(FName TagName)         { return ClassifyTag(TagName) == EQuestTagKind::Outcome; }
bool FQuestTagComposer::IsPrereqRuleTag(FName TagName)      { return ClassifyTag(TagName) == EQuestTagKind::PrereqRule; }
bool FQuestTagComposer::IsActivationGroupTag(FName TagName) { return ClassifyTag(TagName) == EQuestTagKind::ActivationGroup; }

FName FQuestTagComposer::MakeIdentityTag(const FString& AssetPrefix, TArrayView<const FString> Segments)
{
	FString Result = IdentityNamespace + AssetPrefix;
	for (const FString& Segment : Segments)
	{
		Result += TEXT(".");
		Result += Segment;
	}
	return FName(*Result);
}

FName FQuestTagComposer::MakeStateFact(FName IdentityTagName, EQuestStateLeaf Leaf)
{
	if (IdentityTagName.IsNone()) return NAME_None;
	FString TagStr = IdentityTagName.ToString();
	if (TagStr.StartsWith(IdentityNamespace))
	{
		TagStr = StateNamespace + TagStr.RightChop(IdentityNamespace.Len());
	}
	return FName(*(TagStr + TEXT(".") + LeafToString(Leaf)));
}

FName FQuestTagComposer::MakeStateFact(FGameplayTag IdentityTag, EQuestStateLeaf Leaf)
{
	return MakeStateFact(IdentityTag.GetTagName(), Leaf);
}

FName FQuestTagComposer::MakeNodePathFact(FName IdentityTagName, FName PathIdentity)
{
	if (PathIdentity.IsNone()) return NAME_None;
	FString NodeStr = IdentityTagName.ToString();
	if (NodeStr.StartsWith(IdentityNamespace))
	{
		NodeStr = StateNamespace + NodeStr.RightChop(IdentityNamespace.Len());
	}
	FString PathStr = PathIdentity.ToString();
	TryStripOutcomePrefix(PathStr);
	return FName(*(NodeStr + TEXT(".") + PathSubSuffix + TEXT(".") + PathStr));
}

FGameplayTag FQuestTagComposer::ResolveStateFactTag(FGameplayTag IdentityTag, EQuestStateLeaf Leaf)
{
	const FName FactName = MakeStateFact(IdentityTag, Leaf);
	if (FactName.IsNone()) return FGameplayTag();
	return UGameplayTagsManager::Get().RequestGameplayTag(FactName, false);
}

FGameplayTag FQuestTagComposer::ResolveStateFactRedirect(FGameplayTag Fact)
{
	if (!IsStateTag(Fact.GetTagName())) return Fact;
	const FString Name = Fact.ToString();
	static const FString PathSuffixes[] = {TEXT(".") + PathSubSuffix + TEXT("."), TEXT(".") + EntryPathSubSuffix + TEXT(".")};
	UGameplayTagsManager& Tags = UGameplayTagsManager::Get();

	int32 LeafStart = INDEX_NONE;
	Name.FindLastChar(TEXT('.'), LeafStart);
	for (int32 OwnerEnd = LeafStart; OwnerEnd > StateNamespace.Len(); --OwnerEnd)
	{
		if (Name[OwnerEnd] != TEXT('.')) continue;
		const FStringView Suffix = FStringView(Name).Mid(OwnerEnd);
		const bool bStateLeaf = OwnerEnd == LeafStart && Algo::AnyOf(AllStateLeaves,
			[Suffix](EQuestStateLeaf Leaf) { return Suffix.Mid(1) == LeafToString(Leaf); });
		const bool bPath = Algo::AnyOf(PathSuffixes, [Suffix](FStringView Prefix) { return Suffix.StartsWith(Prefix); });
		if (!bStateLeaf && !bPath) continue;

		// Path is also a legal asset or node name. Only a real redirect with a registered target can establish
		// the boundary between its owner and suffix. Consider the longest possible owner first.
		const FName OldOwner(*(IdentityNamespace + Name.Mid(StateNamespace.Len(), OwnerEnd - StateNamespace.Len())));
		FGameplayTag NewOwner;
		if (!Tags.ImportSingleGameplayTag(NewOwner, OldOwner) || NewOwner.GetTagName() == OldOwner
			|| !IsIdentityTag(NewOwner.GetTagName())) continue;
		const FName NewStateOwner = SwapNamespacePrefix(NewOwner.GetTagName(), IdentityNamespace, StateNamespace);
		const FGameplayTag Current = Tags.RequestGameplayTag(FName(*(NewStateOwner.ToString() + Name.Mid(OwnerEnd))), false);
		if (Current.IsValid()) return Current;
	}
	return Fact;
}

FGameplayTag FQuestTagComposer::ResolvePathFactTag(FGameplayTag IdentityTag, FName PathIdentity)
{
	const FName FactName = MakeNodePathFact(IdentityTag.GetTagName(), PathIdentity);
	if (FactName.IsNone()) return FGameplayTag();
	return UGameplayTagsManager::Get().RequestGameplayTag(FactName, false);
}

FName FQuestTagComposer::SwapNamespacePrefix(FName InTagName, const FString& From, const FString& To)
{
	if (InTagName.IsNone()) return NAME_None;
	const FString TagStr = InTagName.ToString();
	if (!TagStr.StartsWith(From)) return InTagName;
	return FName(*(To + TagStr.RightChop(From.Len())));
}

FString FQuestTagComposer::GetLeafSegment(FName TagName)
{
	const FString Full = TagName.ToString();
	int32 LastDot = INDEX_NONE;
	if (Full.FindLastChar(TEXT('.'), LastDot))
	{
		return Full.Mid(LastDot + 1);
	}
	return Full;
}

bool FQuestTagComposer::TryGetParentTag(FName TagName, FName& OutParentTag)
{
	const FString Full = TagName.ToString();
	int32 LastDot = INDEX_NONE;
	if (!Full.FindLastChar(TEXT('.'), LastDot)) return false;
	OutParentTag = FName(*Full.Left(LastDot));
	return true;
}

void FQuestTagComposer::EnumerateAncestors(FName TagName, TFunctionRef<bool(FName)> Visitor)
{
	FName Cursor = TagName;
	FName Parent;
	while (TryGetParentTag(Cursor, Parent))
	{
		if (!Visitor(Parent)) return;
		Cursor = Parent;
	}
}

bool FQuestTagComposer::TryStripOutcomePrefix(FString& InOutPathString)
{
	if (InOutPathString.StartsWith(OutcomeNamespace))
	{
		InOutPathString.RightChopInline(OutcomeNamespace.Len());
		return true;
	}
	return false;
}

FText FQuestTagComposer::FormatOutcomeForDisplay(FName OutcomeTagName)
{
	FString Remainder = OutcomeTagName.ToString();
	TryStripOutcomePrefix(Remainder);

	TArray<FString> Segments;
	Remainder.ParseIntoArray(Segments, TEXT("."));
	for (FString& Seg : Segments)
	{
		Seg = FName::NameToDisplayString(Seg, false);
	}
	return FText::FromString(FString::Join(Segments, TEXT(": ")));
}

FText FQuestTagComposer::FormatTagForDisplay(FName TagName)
{
	if (TagName.IsNone()) return FText::GetEmpty();

	const FString TagStr = TagName.ToString();
	const FString PrefixWithDot = PluginPrefix + TEXT(".");

	if (TagStr.StartsWith(PrefixWithDot))
	{
		return FText::FromString(TagStr.RightChop(PrefixWithDot.Len()));
	}
	return FText::FromString(TagStr);
}

bool FQuestTagComposer::IsTagRegisteredInRuntime(const FGameplayTag& Tag)
{
	if (!Tag.IsValid()) return false;
	return UGameplayTagsManager::Get().RequestGameplayTag(Tag.GetTagName(), false).IsValid();
}

FGameplayTagContainer FQuestTagComposer::FilterToRegisteredTags(const FGameplayTagContainer& Container, const FString& ContextLabel)
{
	FGameplayTagContainer Result;
	for (const FGameplayTag& Tag : Container)
	{
		if (IsTagRegisteredInRuntime(Tag)) { Result.AddTag(Tag); continue; }
		UE_LOG(LogSimpleQuestCompiler, Warning,
			TEXT("%s : filtering stale tag '%s' - no longer registered. ")
			TEXT("Use Stale Quest Tags (Window → Developer Tools → Debug) to clean up."),
			*ContextLabel, *Tag.ToString());
	}
	return Result;
}

