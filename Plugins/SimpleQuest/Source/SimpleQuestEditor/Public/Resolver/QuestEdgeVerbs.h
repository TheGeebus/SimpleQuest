// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The wiring vocabulary: the verbs a data source writes, and the pin categories they name. ONE list, because there were
// three - a category->verb map in the export path, a verb->category map in the import path, and a bare literal array
// feeding the recipe's picker, with only the first two even referencing each other. Adding a fifth verb meant editing
// three files in two modules with nothing to catch a miss, and a miss would surface as a wire that exports and refuses
// to come back.
// Public because the picker that needs it is a UFUNCTION on a Public header; everything else here follows it.

#include "CoreMinimal.h"

namespace QuestEdgeVerbs
{
	struct FEntry
	{
		const TCHAR* Verb;
		const TCHAR* PinCategory;
		const TCHAR* TargetPinCategory = nullptr;
	};

	/** THE list. Everything below derives from it, and nothing else should spell these strings. */
	inline const TArray<FEntry>& All()
	{
		static const TArray<FEntry> Entries =
		{
			{ TEXT("activates"),    TEXT("QuestActivation")		},
			{ TEXT("outcome"),      TEXT("QuestOutcome")			},
			{ TEXT("feeds-prereq"), TEXT("QuestPrerequisite")	},
			// Output-side category is past-tense "QuestDeactivated" - the input side's "QuestDeactivate" never appears as
			// an edge source, because sources are always output pins.
			{ TEXT("deactivates"),  TEXT("QuestDeactivated")		},
			{ TEXT("on-deactivated-activate"), TEXT("QuestDeactivated"), TEXT("QuestActivation") },
			{ TEXT("on-deactivated-deactivate"), TEXT("QuestDeactivated"), TEXT("QuestDeactivate") },
		};
		return Entries;
	}

	inline FName DefaultTargetCategory(FName SourceCategory)
	{
		if (SourceCategory == TEXT("QuestOutcome")) return TEXT("QuestActivation");
		if (SourceCategory == TEXT("QuestDeactivated")) return TEXT("QuestDeactivate");
		return SourceCategory;
	}

	struct FSelector
	{
		FString PinName;
		FName SourceCategory;
		FName ExplicitTarget;

		FName TargetCategory() const
		{
			return ExplicitTarget.IsNone() ? DefaultTargetCategory(SourceCategory) : ExplicitTarget;
		}
	};

	// The optional @input role preserves the wire's destination without adding a column to JSON or TSV.
	// The explicit deactivation verbs used by existing exports remain valid selectors.
	inline FSelector Parse(const FString& EdgeType)
	{
		FSelector Selector;
		FString Verb = EdgeType;
		int32 Open, Close;
		if (EdgeType.FindChar(TEXT('('), Open) && EdgeType.FindLastChar(TEXT(')'), Close) && Close > Open)
		{
			Verb = EdgeType.Left(Open);
			Selector.PinName = EdgeType.Mid(Open + 1, Close - Open - 1);
		}
		FString BaseVerb, Target;
		const bool bExplicitTarget = Verb.Split(TEXT("@"), &BaseVerb, &Target);
		if (bExplicitTarget && Target.IsEmpty()) return Selector;
		// The wire: form is the exporter's spelling for an extension category.
		// It still requires a named, unambiguous output of exactly that category.
		const FString& Name = bExplicitTarget ? BaseVerb : Verb;
		if (Name.StartsWith(TEXT("wire:")) && Name.Len() > 5 && !Selector.PinName.IsEmpty())
		{
			Selector.SourceCategory = FName(*Name.Mid(5));
			if (bExplicitTarget) Selector.ExplicitTarget = FName(*Target);
			return Selector;
		}
		for (const FEntry& Entry : All())
		{
			if ((bExplicitTarget ? BaseVerb : Verb) != Entry.Verb) continue;
			Selector.SourceCategory = FName(Entry.PinCategory);
			if (bExplicitTarget) Selector.ExplicitTarget = FName(*Target);
			else if (Entry.TargetPinCategory) Selector.ExplicitTarget = FName(Entry.TargetPinCategory);
			break;
		}
		return Selector;
	}

	/** Empty when the category names no known verb; the caller decides how to spell that. */
	inline FString VerbForConnection(FName PinCategory, FName TargetCategory)
	{
		const TCHAR* DefaultVerb = nullptr;
		for (const FEntry& E : All())
		{
			if (PinCategory != FName(E.PinCategory)) continue;
			if (!E.TargetPinCategory) DefaultVerb = E.Verb;
			else if (TargetCategory == FName(E.TargetPinCategory)) return FString(E.Verb);
		}
		if (!DefaultVerb) return FString();
		if (TargetCategory.IsNone() || TargetCategory == DefaultTargetCategory(PinCategory)) return FString(DefaultVerb);
		return FString::Printf(TEXT("%s@%s"), DefaultVerb, *TargetCategory.ToString());
	}

	inline FString VerbForPinCategory(FName PinCategory)
	{
		return VerbForConnection(PinCategory, NAME_None);
	}

	inline FName PinCategoryForVerb(const FString& Verb)
	{
		return Parse(Verb).SourceCategory;
	}

	inline TArray<FString> Options()
	{
		TArray<FString> Out;
		Out.Reserve(All().Num());
		for (const FEntry& E : All()) { Out.Add(E.Verb); }
		return Out;
	}
}

