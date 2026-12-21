// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/JsonQuestDataFormat.h"

#include "Resolver/QuestDataBundle.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Internationalization/Text.h"
#include "SimpleQuestLog.h"

namespace
{
	// ---- WRITE: render a structured FQuestDataValue to native JSON (from TYPED FIELDS, never CanonicalText) ----

	TSharedPtr<FJsonValue> RenderValueToJson(const FQuestDataValue& V)
	{
		switch (V.Kind)
		{
		case EQuestDataValueKind::Null: return MakeShared<FJsonValueNull>();
		case EQuestDataValueKind::Empty:
			return nullptr;   // caller OMITS the key — JSON-natural absence

		case EQuestDataValueKind::Tag:
			return MakeShared<FJsonValueString>(V.Tag.ToString());

		case EQuestDataValueKind::TagContainer:
		{
			TArray<TSharedPtr<FJsonValue>> Tags;
			for (const FGameplayTag& Tag : V.TagContainer)
			{
				Tags.Add(MakeShared<FJsonValueString>(Tag.ToString()));
			}
			return MakeShared<FJsonValueArray>(Tags);
		}

		case EQuestDataValueKind::Text:
		{
			// Object { ns?, key?, src } — preserve loc identity (ns+key = the NSLOCTEXT identity the census flagged as
			// must-survive). src alone is a lossy downgrade. Emit ns/key only when present (FromString texts have none).
			TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
			const TOptional<FString> Ns = FTextInspector::GetNamespace(V.Text);
			const TOptional<FString> Key = FTextInspector::GetKey(V.Text);
			const FString* Src = FTextInspector::GetSourceString(V.Text);
			if (Ns.IsSet())  Obj->SetStringField(TEXT("ns"),  Ns.GetValue());
			if (Key.IsSet()) Obj->SetStringField(TEXT("key"), Key.GetValue());
			Obj->SetStringField(TEXT("src"), Src ? *Src : FString());
			return MakeShared<FJsonValueObject>(Obj);
		}

		case EQuestDataValueKind::Bool:
			return MakeShared<FJsonValueBoolean>(V.bBool);

		case EQuestDataValueKind::Array:
		{
			TArray<TSharedPtr<FJsonValue>> Elems;
			for (const FQuestDataValue& Elem : V.Elements)
			{
				TSharedPtr<FJsonValue> ElemJson = RenderValueToJson(Elem);
				// Array position is significant — an Empty element holds its slot as json null (unlike an omitted key).
				Elems.Add(ElemJson.IsValid() ? ElemJson : MakeShared<FJsonValueNull>());
			}
			return MakeShared<FJsonValueArray>(Elems);
		}

		case EQuestDataValueKind::Number:
			// Native JSON number (unquoted), but BYTE-PRESERVING: FJsonValueNumberString is typed EJson::Number yet
			// serializes its stored string verbatim (PreferStringRepresentation -> WriteRawJSONValue), so we never round-
			// trip through a lossy double. "42" -> 42, "42.5" -> 42.5, exact. StringForm holds the numeric text.
			return MakeShared<FJsonValueNumberString>(V.StringForm);

		case EQuestDataValueKind::String:
		case EQuestDataValueKind::Enum:
		case EQuestDataValueKind::Reference:
		case EQuestDataValueKind::StructLiteral:
		default:
			return MakeShared<FJsonValueString>(V.StringForm);
		}
	}

	// One row -> a JSON object { "key": <rowkey>, "cells": { <col>: <value>, ... } }. Cells whose value renders null
	// (Kind==Empty) are OMITTED (JSON-natural absence; import leaves the property at its default).
	TSharedPtr<FJsonObject> RenderRow(const FQuestDataRow& Row)
	{
		TSharedPtr<FJsonObject> RowObj = MakeShared<FJsonObject>();
		RowObj->SetStringField(TEXT("key"), Row.Key);

		TSharedPtr<FJsonObject> Cells = MakeShared<FJsonObject>();
		// Deterministic key order: sort column names.
		TArray<FString> Cols;
		Row.Cells.GetKeys(Cols);
		Cols.Sort();
		for (const FString& Col : Cols)
		{
			const TSharedPtr<FJsonValue> CellJson = RenderValueToJson(Row.Cells[Col]);
			if (CellJson.IsValid())   // skip Empty (null) cells
			{
				Cells->SetField(Col, CellJson);
			}
		}
		RowObj->SetObjectField(TEXT("cells"), Cells);
		return RowObj;
	}

	// ---- READ: parse native JSON -> structured FQuestDataValue (Kind proposed shallow; routing types against property) ----

	// Read a string field HONESTLY: verify the field exists AND its value is genuinely an EJson::String, rather than
	// relying on TryGetStringField's lenient coercion (which would silently stringify a number/bool from malformed or
	// hand-edited JSON). Returns false + warns on a wrong-typed or missing field; leaves Out untouched then.
	bool GetStringFieldChecked(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field, FString& Out, const TCHAR* Context)
	{
		const TSharedPtr<FJsonValue> Val = Obj->TryGetField(Field);
		if (!Val.IsValid())
		{
			return false;   // absent — caller decides if that's fatal (often it's a legitimately optional field)
		}
		if (Val->Type != EJson::String)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("JsonQuestDataFormat: field '%s' in %s is not a string (EJson=%d) — ignored."),
				Field, Context, (int32)Val->Type);
			return false;
		}
		Out = Val->AsString();
		return true;
	}

	FQuestDataValue ParseValueFromJson(const TSharedPtr<FJsonValue>& Json)
	{
		FQuestDataValue V;
		if (!Json.IsValid() || Json->IsNull())
		{
			V.Kind = EQuestDataValueKind::Null;
			return V;   // Kind::Empty
		}

		// Dispatch on the ACTUAL JSON type, NOT the TryGet* coercions: FJsonValueString::TryGetBool/TryGetNumber return
		// TRUE for ANY string (lenient ToBool coercion), so a "which TryGet succeeds" cascade misfiles every string cell
		// as Bool. EJson::Type is the honest discriminator.
		switch (Json->Type)
		{
		case EJson::Boolean:
		{
			V.Kind = EQuestDataValueKind::Bool;
			V.bBool = Json->AsBool();
			return V;
		}
		case EJson::Array:
		{
			// EVERY array -> Kind=Array (dumb — no type guess). The destination property decides array-vs-tag-container
			// at restore time (RestoreQuestCell's array arm branches on FGameplayTagContainer vs FArray/FSetProperty).
			V.Kind = EQuestDataValueKind::Array;
			for (const TSharedPtr<FJsonValue>& Elem : Json->AsArray())
			{
				V.Elements.Add(ParseValueFromJson(Elem));
			}
			return V;
		}
		case EJson::Object:
		{
			// An object with "src" = an FText { ns?, key?, src }. Reassemble via the NSLOCTEXT buffer + ReadFromBuffer.
			const TSharedPtr<FJsonObject>& Obj = Json->AsObject();
			FString Src, Ns, Key;
			if (!Obj->HasTypedField<EJson::String>(TEXT("src")) ||
				(Obj->HasField(TEXT("ns")) && !Obj->HasTypedField<EJson::String>(TEXT("ns"))) ||
				(Obj->HasField(TEXT("key")) && !Obj->HasTypedField<EJson::String>(TEXT("key"))))
			{
				V.Kind = EQuestDataValueKind::Invalid;
				V.StringForm = TEXT("expected a text object with string src");
				return V;
			}
			Obj->TryGetStringField(TEXT("src"), Src);
			Obj->TryGetStringField(TEXT("ns"), Ns);
			Obj->TryGetStringField(TEXT("key"), Key);
			V.Kind = EQuestDataValueKind::Text;
			V.Text = FText::FromString(Src);
			if (!Key.IsEmpty()) V.Text = FText::ChangeKey(Ns,Key,V.Text);
			return V;
		}
		case EJson::Number:
			{
				// With StoreNumbersAsStrings the reader retains the original token. TryGetString on a
				// number value returns its source text without rounding through double.
				V.Kind = EQuestDataValueKind::Number;
				Json->TryGetString(V.StringForm);
				return V;
			}
		case EJson::String:
			{
				// Bare string -> Kind::String. The property types it: tags (bare dotted form), soft-refs, enum tokens, plain
				// strings, struct-literals all ImportText fine.
				V.Kind = EQuestDataValueKind::String;
				V.StringForm = Json->AsString();
				return V;
			}
		default:
			return V;   // Kind::Empty (Null/None/unrecognized)
		}
		return V;   // Kind::Empty (unrecognized)
	}
}

bool FJsonQuestDataFormat::WriteBundle(const FQuestDataBundle& Bundle, TMap<FString, FString>& OutFiles)
{
	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();

	// tablesByType: { "<stem>": { "columns": [...], "rows": [ {key, cells}, ... ] } }  — stems sorted for determinism.
	TSharedPtr<FJsonObject> TablesObj = MakeShared<FJsonObject>();
	TArray<FString> Stems;
	Bundle.TablesByType.GetKeys(Stems);
	Stems.Sort();
	for (const FString& Stem : Stems)
	{
		const FQuestDataTable& Table = Bundle.TablesByType[Stem];
		TSharedPtr<FJsonObject> TableObj = MakeShared<FJsonObject>();

		TArray<TSharedPtr<FJsonValue>> ColsJson;
		for (const FString& Col : Table.Columns)
		{
			ColsJson.Add(MakeShared<FJsonValueString>(Col));
		}
		TableObj->SetArrayField(TEXT("columns"), ColsJson);

		// Rows sorted by key for determinism (mirrors the TSV provider).
		TArray<FQuestDataRow> SortedRows = Table.Rows;
		SortedRows.Sort([](const FQuestDataRow& A, const FQuestDataRow& B) { return A.Key < B.Key; });
		TArray<TSharedPtr<FJsonValue>> RowsJson;
		for (const FQuestDataRow& Row : SortedRows)
		{
			RowsJson.Add(MakeShared<FJsonValueObject>(RenderRow(Row)));
		}
		TableObj->SetArrayField(TEXT("rows"), RowsJson);

		TablesObj->SetObjectField(Stem, TableObj);
	}
	Root->SetObjectField(TEXT("tablesByType"), TablesObj);

	// edges: [ {from, type, to}, ... ] — sorted for determinism (mirror the TSV edge sort).
	TArray<FQuestDataEdge> SortedEdges = Bundle.Edges;
	SortedEdges.Sort([](const FQuestDataEdge& A, const FQuestDataEdge& B)
	{
		if (A.From != B.From) return A.From < B.From;
		if (A.Type != B.Type) return A.Type < B.Type;
		return A.To < B.To;
	});
	TArray<TSharedPtr<FJsonValue>> EdgesJson;
	for (const FQuestDataEdge& E : SortedEdges)
	{
		TSharedPtr<FJsonObject> EdgeObj = MakeShared<FJsonObject>();
		EdgeObj->SetStringField(TEXT("from"), E.From);
		EdgeObj->SetStringField(TEXT("type"), E.Type);
		EdgeObj->SetStringField(TEXT("to"),   E.To);
		EdgesJson.Add(MakeShared<FJsonValueObject>(EdgeObj));
	}
	Root->SetArrayField(TEXT("edges"), EdgesJson);

	// knotsCollapsed is NOT written. It describes the export RUN, not the questline - the bundle header calls it a
	// produce-time provenance stat "for its summary log", and the summary log is where it goes. Writing it into the
	// payload made it content, and content is what the round-trip oracle diffs: a source with knots reports N, the
	// reimported copy has no knots left to collapse and reports 0, and every knotted questline failed forever. The TSV
	// provider never wrote it, so the two providers disagreed about what an export file holds. The reader below still
	// accepts it, so a file written by an older version still loads.
	
	FString Out;
	const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Out);
	if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
	{
		UE_LOG(LogSimpleQuestResolver, Warning, TEXT("JsonQuestDataFormat: failed to serialize bundle."));
		return false;
	}

	OutFiles.Add(BundleFileName(), MoveTemp(Out));
	UE_LOG(LogSimpleQuestResolver, Verbose, TEXT("JsonQuestDataFormat: serialized '%s'."), *BundleFileName());
	return true;
}

bool FJsonQuestDataFormat::ReadBundle(const TMap<FString, FString>& Files, FQuestDataBundle& OutBundle)
{
	// One file, by name. A folder gather hands over everything with a .json extension, so an unrelated .json sitting
	// beside ours is ignored rather than parsed and rejected.
	const FString* Found = Files.Find(BundleFileName());
	if (!Found)
	{
		UE_LOG(LogSimpleQuestResolver, Warning, TEXT("JsonQuestDataFormat: no '%s' among %d file(s)."),
			*BundleFileName(), Files.Num());
		return false;
	}
	const FString& Text = *Found;

	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
	if (!FJsonSerializer::Deserialize(Reader, Root, FJsonSerializer::EFlags::StoreNumbersAsStrings) || !Root.IsValid())
	{
		UE_LOG(LogSimpleQuestResolver, Warning, TEXT("JsonQuestDataFormat: failed to parse '%s' (%d character(s))."),
			*BundleFileName(), Text.Len());
		return false;
	}

	// tablesByType -> TablesByType
	const TSharedPtr<FJsonObject>* TablesObj = nullptr;
	if (Root->TryGetObjectField(TEXT("tablesByType"), TablesObj) && TablesObj && TablesObj->IsValid())
	{
		for (const TPair<FString, TSharedPtr<FJsonValue>>& TablePair : (*TablesObj)->Values)
		{
			const TSharedPtr<FJsonObject>* TableObj = nullptr;
			if (!TablePair.Value->TryGetObject(TableObj) || !TableObj || !TableObj->IsValid()) continue;

			FQuestDataTable Table;

			// This schema NAMES the key - every row object carries it as a "key" field - where TSV leaves the header to the
			// author. So the name is fixed here rather than discovered, and stating it means a consumer never has to know
			// which provider it read from to find out what the key is called.
			Table.KeyColumn = TEXT("key");

			const TArray<TSharedPtr<FJsonValue>>* ColsJson = nullptr;
			if ((*TableObj)->TryGetArrayField(TEXT("columns"), ColsJson) && ColsJson)
			{
				for (const TSharedPtr<FJsonValue>& C : *ColsJson)
				{
					if (C.IsValid() && C->Type == EJson::String) Table.Columns.Add(C->AsString());
				}
			}

			const TArray<TSharedPtr<FJsonValue>>* RowsJson = nullptr;
			if ((*TableObj)->TryGetArrayField(TEXT("rows"), RowsJson) && RowsJson)
			{
				for (const TSharedPtr<FJsonValue>& R : *RowsJson)
				{
					const TSharedPtr<FJsonObject>* RowObj = nullptr;
					if (!R->TryGetObject(RowObj) || !RowObj || !RowObj->IsValid()) continue;

					FQuestDataRow Row;
					GetStringFieldChecked(*RowObj, TEXT("key"), Row.Key, TEXT("row"));

					const TSharedPtr<FJsonObject>* CellsObj = nullptr;
					if ((*RowObj)->TryGetObjectField(TEXT("cells"), CellsObj) && CellsObj && CellsObj->IsValid())
					{
						for (const TPair<FString, TSharedPtr<FJsonValue>>& CellPair : (*CellsObj)->Values)
						{
							Row.Cells.Add(CellPair.Key, ParseValueFromJson(CellPair.Value));
						}
					}
					// The exporter omits default cells. A declared column still carries an empty cell, as in TSV.
					for (const FString& Column : Table.Columns)
					{
						if (Column != Table.KeyColumn) Row.Cells.FindOrAdd(Column);
					}
					Table.Rows.Add(MoveTemp(Row));
				}
			}
			OutBundle.TablesByType.Add(TablePair.Key, MoveTemp(Table));
		}
	}

	// edges
	const TArray<TSharedPtr<FJsonValue>>* EdgesJson = nullptr;
	if (Root->TryGetArrayField(TEXT("edges"), EdgesJson) && EdgesJson)
	{
		for (const TSharedPtr<FJsonValue>& E : *EdgesJson)
		{
			const TSharedPtr<FJsonObject>* EdgeObj = nullptr;
			if (!E->TryGetObject(EdgeObj) || !EdgeObj || !EdgeObj->IsValid()) continue;
			FQuestDataEdge Edge;
			GetStringFieldChecked(*EdgeObj, TEXT("from"), Edge.From, TEXT("edge"));
			GetStringFieldChecked(*EdgeObj, TEXT("type"), Edge.Type, TEXT("edge"));
			GetStringFieldChecked(*EdgeObj, TEXT("to"),   Edge.To,   TEXT("edge"));
			OutBundle.Edges.Add(Edge);
		}
	}

	// knotsCollapsed is a provenance stat; verify it's a number if present, default 0 otherwise (never fatal).
	{
		const TSharedPtr<FJsonValue> KnotsVal = Root->TryGetField(TEXT("knotsCollapsed"));
		OutBundle.KnotsCollapsed = (KnotsVal.IsValid() && KnotsVal->Type == EJson::Number)
			? (int32)KnotsVal->AsNumber() : 0;
	}
	return true;
}
