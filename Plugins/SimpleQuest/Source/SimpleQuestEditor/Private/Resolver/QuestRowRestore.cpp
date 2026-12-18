// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestRowRestore.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Blueprint/BlueprintSupport.h"
#include "Engine/Blueprint.h"
#include "GameplayTagContainer.h"
#include "GameplayTagsManager.h"
#include "Internationalization/Text.h"
#include "Misc/PackageName.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestDataValueBuilder.h"
#include "SimpleQuestLog.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "Utilities/QuestTagComposer.h"

// Declared ahead of RestoreQuestCell because the two are mutually recursive: a cell whose Kind is Array dispatches here,
// and each element goes back through the public entry point so container elements get the identical typed-write treatment
// as a top-level cell.
static bool RestoreArrayCell(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, FString* Error);

/**
 * Returns whether it actually WROTE. Void was the bug: ApplyQuestChangesToObject did Modify() -> RestoreQuestCell() ->
 * ++Written with nothing between, so every decline below still dirtied the package and counted a change that did
 * not happen. A plan/apply pipeline reporting work it did not do is the failure this whole arc exists to prevent.
 * The Array arm reports through RestoreArrayCell, which fails the whole call if any element declined - a container
 * rebuilt into something other than what the source asked for is not a clean write.
 */
bool RestoreQuestCell(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, FString* Error)
{
	if (Value.Kind == EQuestDataValueKind::Invalid) return false;
	if (Value.Kind == EQuestDataValueKind::Null)
	{
		if (!CastField<FSoftObjectProperty>(Prop)) return false;
		Prop->ClearValue(ValuePtr);
		return true;
	}
	if (const auto* Numeric = CastField<FNumericProperty>(Prop); Numeric && Numeric->IsInteger() && !Numeric->IsEnum())
	{
		if (Value.Kind != EQuestDataValueKind::Number && Value.Kind != EQuestDataValueKind::String) return false;
		const auto Input = Value.StringForm.TrimStartAndEnd();
		const bool Negative = Input.StartsWith(TEXT("-"));
		int32 Index = (Negative || Input.StartsWith(TEXT("+"))) ? 1 : 0;
		if (Index == Input.Len()) return false;
		uint64 Magnitude = 0;
		for (; Index < Input.Len(); ++Index)
		{
			const uint64 Digit = Input[Index] - TEXT('0');
			if (Digit > 9 || Magnitude > (MAX_uint64 - Digit) / 10) return false;
			Magnitude = Magnitude * 10 + Digit;
		}
		if (Negative)
		{
			constexpr uint64 Limit = uint64(MAX_int64) + 1;
			if (Magnitude > Limit) return false;
			const int64 Signed = Magnitude == Limit ? MIN_int64 : -int64(Magnitude);
			if (!Numeric->CanHoldValue(Signed)) return false;
			Numeric->SetIntPropertyValue(ValuePtr, Signed);
		}
		else
		{
			if (!Numeric->CanHoldValue(Magnitude)) return false;
			Numeric->SetIntPropertyValue(ValuePtr, Magnitude);
		}
		return true;
	}
	switch (Value.Kind)
	{
	case EQuestDataValueKind::Empty:
		{
			return false;   // leave the constructed default (Q6 symmetry). Not a failure - the source said nothing.
		}

	case EQuestDataValueKind::Tag:
		{
			// A cell's Kind and its destination are paired by NAME alone - a mapping binds any column onto any property and
			// nothing type-checks the pair - so "it is a struct" does not justify the cast. Writing a tag over an unrelated
			// struct is type confusion, and a caller restoring onto an exactly-sized buffer turns the larger write into a heap
			// overflow. Same identity test the array path applies. A mismatch is an authoring error: report it, change nothing.
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				if (StructProp->Struct == TBaseStructure<FGameplayTag>::Get())
				{
					*static_cast<FGameplayTag*>(ValuePtr) = Value.Tag;   // typed; inverse of the export reinterpret read
					return true;
				}
			}
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("RestoreCell: a tag value was bound to '%s', which is not an FGameplayTag - left at its default."),
				*Prop->GetName());
			return false;
		}

	case EQuestDataValueKind::TagContainer:
		{
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				if (StructProp->Struct == TBaseStructure<FGameplayTagContainer>::Get())
				{
					*static_cast<FGameplayTagContainer*>(ValuePtr) = Value.TagContainer;
					return true;
				}
			}
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("RestoreCell: a tag-container value was bound to '%s', which is not an FGameplayTagContainer - left at its default."),
				*Prop->GetName());
			return false;
		}

	case EQuestDataValueKind::Text:
		{
			if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
			{
				TextProp->SetPropertyValue(ValuePtr, Value.Text);   // typed - carries loc ns/key, no buffer round-trip
				return true;
			}
			return false;
		}

	case EQuestDataValueKind::Bool:
		{
			if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
			{
				BoolProp->SetPropertyValue(ValuePtr, Value.bBool);
				return true;
			}
			return false;
		}

	case EQuestDataValueKind::Array:
		{
			// container-type branch handled inside (array/set); recurses, and reports a partial element write as failure
			return RestoreArrayCell(Prop, ValuePtr, Value, Error);
		}

	case EQuestDataValueKind::Number:
	case EQuestDataValueKind::String:
	case EQuestDataValueKind::Enum:
	case EQuestDataValueKind::Reference:
	case EQuestDataValueKind::StructLiteral:
	default:
		{
			// TSV can carry localized text literals. The remaining properties must
			// consume the complete value, including any structured delimiters.
			if (Value.StringForm.IsEmpty())
			{
				// An explicit null (including a normalized class default) is distinct from an absent cell.
				if (Value.Kind == EQuestDataValueKind::String && CastField<FStrProperty>(Prop))
				{
					Prop->ClearValue(ValuePtr);
					return true;
				}
				if (Value.Kind != EQuestDataValueKind::Reference || !CastField<FSoftObjectProperty>(Prop)) return false;
				Prop->ClearValue(ValuePtr);
				return true;
			}
			if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
			{
				FText Parsed;
				const TCHAR* Buffer = *Value.StringForm;
				// The TSV exporter writes full UE text literals. Hand-authored cells can still carry bare text.
				const TCHAR* End = FTextStringHelper::ReadFromBuffer(Buffer, Parsed, nullptr, nullptr, true);
				if ((End && *End == 0) || FTextStringHelper::ReadFromBuffer(Buffer, Parsed))
				{
					TextProp->SetPropertyValue(ValuePtr, Parsed);
					return true;
				}
				return false;
			}
			// ImportText_Direct returns null when it could not parse the string against this property - the one decline
			// on this path that was previously indistinguishable from a successful write. PPF_SerializedAsImportText says
			// what a source cell is: import text saved to disk. The engine passes the same flag when it reads a config
			// file. It keeps the name of a tag the project doesn't register, as loading an asset does, where PPF_None
			// refused the bare name a JSON source writes; it also lets an object reference follow a redirector.
			const TCHAR* End = Prop->ImportText_Direct(*Value.StringForm, ValuePtr, nullptr, PPF_SerializedAsImportText);
			if (!End) return false;
			while (FChar::IsWhitespace(*End)) ++End;
			return *End == 0;
		}
	}
}

/**
 * Returns whether it wrote. An element that declines makes the whole call report FALSE even though the container was
 * structurally rebuilt: the array did change, but not into what the source asked for, and a caller that counted it as
 * a clean write would be reporting a value it does not hold. Over-reporting failure is the safe direction for a
 * signal whose entire job is to stop silent partial success.
 */
static bool RestoreArrayCell(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, FString* Error)
{
	// A structured provider (JSON) delivers an FGameplayTagContainer as a Kind=Array of tag-string elements. The
	// destination property's type decides: a container gets the elements imported as tags + assigned directly (the
	// wrapped "(GameplayTags=..)" ImportText form can't be reconstructed from bare tag strings, so type it here).
	if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
	{
		if (StructProp->Struct == TBaseStructure<FGameplayTagContainer>::Get())
		{
			FGameplayTagContainer Container;
			for (int32 Index = 0; Index < Value.Elements.Num(); ++Index)
			{
				const auto& Elem = Value.Elements[Index];
				FGameplayTag Tag;
				if (Elem.Kind == EQuestDataValueKind::Tag)
				{
					Tag = Elem.Tag;
				}
				else if (Elem.Kind == EQuestDataValueKind::String)
				{
					// Honor redirects and retain unregistered names just as for a single serialized tag.
					UGameplayTagsManager::Get().ImportSingleGameplayTag(Tag, FName(*Elem.StringForm), /*bImportFromSerialize*/ true);
				}
				if (!Tag.IsValid())
				{
					if (Error) *Error = FString::Printf(TEXT("invalid gameplay tag at [%d]"), Index);
					return false;
				}
				Container.AddTag(Tag);
			}
			*static_cast<FGameplayTagContainer*>(ValuePtr) = Container;
			return true;
		}
	}
	if (const FArrayProperty* ArrProp = CastField<FArrayProperty>(Prop))
	{
		FScriptArrayHelper Helper(ArrProp, ValuePtr);
		Helper.EmptyValues();
		bool bAllWrote = true;
		for (const FQuestDataValue& Elem : Value.Elements)
		{
			const int32 Idx = Helper.AddValue();
			bAllWrote &= RestoreQuestCell(ArrProp->Inner, Helper.GetRawPtr(Idx), Elem);
		}
		return bAllWrote;
	}
	if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
	{
		FScriptSetHelper Helper(SetProp, ValuePtr);
		Helper.EmptyElements();
		bool bAllWrote = true;
		for (const FQuestDataValue& Elem : Value.Elements)
		{
			const int32 Idx = Helper.AddDefaultValue_Invalid_NeedsRehash();
			bAllWrote &= RestoreQuestCell(SetProp->ElementProp, Helper.GetElementPtr(Idx), Elem);
		}
		Helper.Rehash();
		return bAllWrote;
	}
	// Unexpected destination for an Array Kind - leave default (defensive; a structured provider shouldn't emit this).
	return false;
}

/**
 * Adds to OutTags every tag in a written value that the project doesn't register: a tag, each tag in a container, and the
 * same inside arrays, sets, and nested structs. Maps aren't walked, since no restore arm rebuilds one.
 */
static void CollectUnregisteredTags(const FProperty* Prop, const void* ValuePtr, TArray<FGameplayTag>& OutTags)
{
	if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
	{
		if (StructProp->Struct == TBaseStructure<FGameplayTag>::Get())
		{
			const FGameplayTag& Tag = *static_cast<const FGameplayTag*>(ValuePtr);
			if (Tag.IsValid() && !FQuestTagComposer::IsTagRegisteredInRuntime(Tag)) OutTags.Add(Tag);
			return;
		}
		if (StructProp->Struct == TBaseStructure<FGameplayTagContainer>::Get())
		{
			for (const FGameplayTag& Tag : *static_cast<const FGameplayTagContainer*>(ValuePtr))
			{
				if (!FQuestTagComposer::IsTagRegisteredInRuntime(Tag)) OutTags.Add(Tag);
			}
			return;
		}
		for (TFieldIterator<FProperty> It(StructProp->Struct); It; ++It)
		{
			for (int32 Index = 0; Index < It->ArrayDim; ++Index)
			{
				CollectUnregisteredTags(*It, It->ContainerPtrToValuePtr<void>(ValuePtr, Index), OutTags);
			}
		}
		return;
	}
	if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
	{
		FScriptArrayHelper Helper(ArrayProp, ValuePtr);
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			CollectUnregisteredTags(ArrayProp->Inner, Helper.GetRawPtr(Index), OutTags);
		}
		return;
	}
	if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
	{
		FScriptSetHelper Helper(SetProp, ValuePtr);
		for (FScriptSetHelper::FIterator It(Helper); It; ++It)
		{
			CollectUnregisteredTags(SetProp->ElementProp, Helper.GetElementPtr(It), OutTags);
		}
	}
}

bool RestoreQuestCellForTable(const FProperty* Prop, void* Scratch, const FQuestDataValue& Value, FString* Error)
{
	if (!RestoreQuestCell(Prop, Scratch, Value, Error)) return false;

	// A questline keeps names it may register later. Exporting to an external table requires resolved tags.
	TArray<FGameplayTag> Unregistered;
	CollectUnregisteredTags(Prop, Scratch, Unregistered);
	if (Unregistered.IsEmpty()) return true;

	if (Error) *Error = FString::Printf(TEXT("unregistered gameplay tag '%s'"), *Unregistered[0].ToString());
	return false;
}

// The cell as its author wrote it, for a warning that has to show them. A JSON array has no text of its own, so its
// elements are joined the way a TSV cell would show them.
static FString QuestCellText(const FQuestDataValue& Value)
{
	if (Value.Kind == EQuestDataValueKind::Text) return Value.Text.ToString();
	if (Value.Kind != EQuestDataValueKind::Array) return Value.StringForm;
	TArray<FString> Parts;
	for (const FQuestDataValue& Element : Value.Elements) Parts.Add(QuestCellText(Element));
	return FString::Printf(TEXT("(%s)"), *FString::Join(Parts, TEXT(",")));
}

bool RestoreQuestCellForImport(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, const FString& RowKey,
	const FString& Column, TArray<FString>& OutWarnings, FString* Error)
{
	if (!RestoreQuestCell(Prop, ValuePtr, Value, Error))
	{
		// A cell with no text said nothing, and RestoreQuestCell leaves the destination alone for it by design. Only a value
		// the import had and could not use is worth a warning.
		const FString Written = QuestCellText(Value);
		if (!Written.IsEmpty())
		{
			FString ExtendedType;
			const FString Type = Prop->GetCPPType(&ExtendedType) + ExtendedType;
			OutWarnings.AddUnique(FString::Printf(TEXT("row '%s' column '%s': '%s' does not read as %s - the import skips what it can't read"),
				*RowKey, *Column, *Written, *Type));
		}
		return false;
	}

	TArray<FGameplayTag> Unregistered;
	CollectUnregisteredTags(Prop, ValuePtr, Unregistered);
	for (const FGameplayTag& Tag : Unregistered)
	{
		OutWarnings.AddUnique(FString::Printf(TEXT("row '%s' column '%s': '%s' is not a registered tag - kept as written"),
			*RowKey, *Column, *Tag.ToString()));
	}
	return true;
}

bool IsQuestStructuralColumn(const FString& Column)
{
	return Column == TEXT("class") || Column == TEXT("struct") || Column == TEXT("graph") || Column == TEXT("index");
}

// Apply every cell in Row to Target's matching UPROPERTY by column name. Skips structural columns (see
// IsQuestStructuralColumn) and any column with no matching property (defensive - a stale table column shouldn't abort
// the import).
void RestoreQuestRowProperties(const UStruct* Layout, void* Memory, const FQuestDataRow& Row, TArray<FString>& OutWarnings)
{
	if (!Layout || !Memory) return;

	for (const TPair<FString, FQuestDataValue>& Cell : Row.Cells)
	{
		const FString& Col = Cell.Key;
		// Structural cells, never properties. All are read by the caller before it ever gets here.
		if (IsQuestStructuralColumn(Col)) continue;
		FProperty* Prop = Layout->FindPropertyByName(FName(*Col));
		if (!Prop) continue;
		// Types the value against the property (see the switch(Kind) in RestoreQuestCell) and reports what didn't land as
		// written. Ignoring that is how a round trip once dropped three tags and still printed "0 warning(s)".
		RestoreQuestCellForImport(Prop, Prop->ContainerPtrToValuePtr<void>(Memory), Cell.Value, Row.Key, Col, OutWarnings);
	}
}

void RestoreQuestRowProperties(UObject* Target, const FQuestDataRow& Row, TArray<FString>& OutWarnings)
{
	if (!Target) return;
	RestoreQuestRowProperties(Target->GetClass(), Target, Row, OutWarnings);
}

FString GetQuestBundleClassName(const UClass& Class)
{
	return Class.HasAnyClassFlags(CLASS_CompiledFromBlueprint) ? Class.GetPathName() : Class.GetName();
}

// Old Blueprint exports identified classes by their generated name alone. Include unloaded assets in the
// unambiguity check, so opening a different Blueprint does not change which class an old row imports.
static UClass* ResolveLegacyBlueprintClass(const FString& ClassName)
{
	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	if (Registry.IsLoadingAssets()) return nullptr;

	TSet<FString> Candidates;
	TArray<FAssetData> Blueprints;
	Registry.GetAssetsByClass(UBlueprint::StaticClass()->GetClassPathName(), Blueprints, true);
	for (const auto& Blueprint : Blueprints)
	{
		FString GeneratedPath;
		if (!Blueprint.GetTagValue(FBlueprintTags::GeneratedClassPath, GeneratedPath)) continue;
		const FString ObjectPath = FPackageName::ExportTextPathToObjectPath(GeneratedPath);
		if (FPackageName::ObjectPathToObjectName(ObjectPath) == ClassName) Candidates.Add(ObjectPath);
	}
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->GetName() == ClassName && It->HasAnyClassFlags(CLASS_CompiledFromBlueprint))
			Candidates.Add(It->GetPathName());
	}
	if (Candidates.Num() != 1) return nullptr;
	return FSoftClassPath(*Candidates.CreateConstIterator()).TryLoadClass<UObject>();
}

UClass* ResolveQuestBundleClass(const FString& ClassName)
{
	if (ClassName.IsEmpty()) return nullptr;

	if (!FPackageName::IsShortPackageName(ClassName))
	{
		if (UClass* Direct = FindObject<UClass>(nullptr, *ClassName)) return Direct;
		return LoadObject<UClass>(nullptr, *ClassName);
	}

	static const TCHAR* ScriptPackages[] = { TEXT("/Script/SimpleQuest"), TEXT("/Script/SimpleQuestEditor"), TEXT("/Script/SimpleCore") };
	for (const TCHAR* Package : ScriptPackages)
	{
		if (UClass* Found = FindObject<UClass>(nullptr, *FString::Printf(TEXT("%s.%s"), Package, *ClassName))) return Found;
	}

	if (ClassName.EndsWith(TEXT("_C"))) return ResolveLegacyBlueprintClass(ClassName);
	if (UClass* Found = UClass::TryFindTypeSlow<UClass>(ClassName, EFindFirstObjectOptions::EnsureIfAmbiguous)) return Found;
	return LoadObject<UClass>(nullptr, *ClassName);
}

// Re-express an incoming cell in the SAME typed form a live property produces, so the two can be compared meaningfully.
// A text provider hands us Kind::String for a tag, enum or reference property, while the node's current value builds as
// Kind::Tag / Kind::Enum / Kind::Reference. Comparing those directly would mark every property changed on every import.
// Routing the cell through the real restore path onto scratch memory and rebuilding it from the property normalizes both
// sides through one definition, whatever representation the provider happened to use.
FQuestDataValue TypeQuestCellLikeProperty(const FProperty* Prop, const FQuestDataValue& Cell, const void* SeedPtr)
{
	void* Scratch = FMemory::Malloc(Prop->GetSize(), Prop->GetMinAlignment());
	Prop->InitializeValue(Scratch);
	// Start from what the apply step would start from. RestoreQuestCell's non-writing arms leave the seed in place, which is
	// what makes an absent cell mean "unchanged" rather than "reset to zero" - and zero is not even the right default,
	// since a property with an in-class initializer is non-zero on a freshly constructed object.
	// CopyCompleteValue, not CopySingleValue: the buffer is sized at GetSize(), which includes ArrayDim.
	if (SeedPtr) { Prop->CopyCompleteValue(Scratch, SeedPtr); }
	RestoreQuestCell(Prop, Scratch, Cell);
	// Null default: we want the value the source would actually produce, never collapsed to Empty for being at-default.
	FQuestDataValue Typed = BuildQuestDataValue(Prop, Scratch, nullptr);
	Prop->DestroyValue(Scratch);
	FMemory::Free(Scratch);
	return Typed;
}

void BuildQuestPropertyIndexByAuthoredName(const UStruct* Layout, TMap<FString, FProperty*>& OutByName)
{
	if (!Layout) { return; }
	for (TFieldIterator<FProperty> It(Layout); It; ++It)
	{
		OutByName.Add(Layout->GetAuthoredNameForField(*It), *It);
	}
}

