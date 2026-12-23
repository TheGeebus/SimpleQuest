// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "QuestStepEnums.generated.h"

/**
 * What an unmet prerequisite holds back on a running Step. Under either mode the Step never completes while its
 * prerequisites are unmet: the completion waits, and goes through the moment they hold. A Step with a Giver also has
 * them checked at the give, and this setting keeps applying after it.
 */
UENUM(BlueprintType)
enum class EPrerequisiteGateMode : uint8
{
	/**
	 * While prerequisites are unmet, each unit of input is refused before it's counted, and Progress Refused says why: a
	 * Trigger component's fire, and whatever the objective sends through Request Progress. The next one asks again. An objective
	 * that completes without asking isn't refused; its completion waits, as under Gate Completion.
	 */
	GatesProgression	UMETA(DisplayName = "Gate Progression"),

	/** All input counts. Only the completion waits: if the objective is done before prerequisites hold, the Step completes the moment they do. */
	GatesCompletion		UMETA(DisplayName = "Gate Completion"),
};

/** What an objective, or a Trigger component's fire, asks a running Step to let through. A Blocked Step refuses all three. */
enum class EQuestProgressRequest : uint8
{
	/** One unit of input, before it's counted. Also refused under Gate Progression while prerequisites are unmet. */
	Input,

	/** A progress report, or a count set by hand. */
	Report,

	/** A completion. Unmet prerequisites don't refuse it. The Step accepts it, and holds it until they're met. */
	Completion,
};

/**
 * Per-run resettability of a node's structural resolution (Path / Resolution / Entry), for replayable content.
 * Tri-state inherited property: a node takes the nearest ancestor container's effective setting unless it overrides.
 * Default Inherit; an unconfigured root resolves to Off (permanent — current behavior). When effectively On, the
 * node's resolution is mirrored to a clearable WorldState fact (the per-run projection) alongside the permanent
 * registry record, and prereq gates wired from it read that mirror — so the gate re-gates when the run resets while
 * the historical record is never touched. No effect on context-free Outcome leaves (irrevocable history) or raw
 * Fact leaves (already author-managed).
 */
UENUM(BlueprintType)
enum class EResettableReplay : uint8
{
	/** Take the nearest ancestor container's effective setting. Root default resolves to Off (permanent). */
	Inherit		UMETA(DisplayName = "Inherit"),

	/** Opt this node (and inheriting descendants) into per-run resettable gating. */
	Enabled		UMETA(DisplayName = "On"),

	/** Override out: this node's resolution stays permanent regardless of any ancestor's On. */
	Disabled	UMETA(DisplayName = "Off"),
};