// Editor declarations for the two stock classes referenced by the cooked Blueprint.
#pragma once

#include "GameFramework/Pawn.h"
#include "StockMolly.generated.h"

UCLASS(Abstract, Blueprintable)
class AMULE : public APawn
{
    GENERATED_BODY()
};

UCLASS(Abstract, Blueprintable)
class AMolly : public AMULE
{
    GENERATED_BODY()

public:
    // Shipping resolves this call to the stock Molly's resource-bank setter.
    UFUNCTION(BlueprintCallable)
    void SetOpenForDeposit(bool Open) {}
};
