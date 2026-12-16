// SPDX-License-Identifier: MIT
#pragma once

#include "Demo/QuickStartSaveTarget.h"
#include "QuickStartCaptureProbe.generated.h"

UCLASS(Transient)
class UQuickStartCaptureProbe : public UObject, public IQuickStartSaveTarget
{
	GENERATED_BODY()
public:
	TFunction<void(UQuickStartSaveGame*)> DuringCapture;
	void CaptureSaveData_Implementation(UQuickStartSaveGame* Save) override
	{
		if (DuringCapture) DuringCapture(Save);
	}
	void ApplySaveData_Implementation(UQuickStartSaveGame*) override {}
};
