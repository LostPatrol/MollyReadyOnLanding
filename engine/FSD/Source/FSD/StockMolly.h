// Editor declarations for the stock classes referenced by the cooked Blueprint.
#pragma once

#include "Components/ActorComponent.h"
#include "GameFramework/Pawn.h"
#include "StockMolly.generated.h"

UCLASS(Blueprintable)
class UResourceBank : public UActorComponent
{
    GENERATED_BODY()

public:
    // The game replicates this gate to the original client interaction.
    UPROPERTY(BlueprintReadOnly)
    bool OpenForDeposit = false;
};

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
    // Use Molly's existing bank when checking whether stock code closed it again.
    UPROPERTY(BlueprintReadOnly)
    UResourceBank* ResourceBank = nullptr;

    // Shipping resolves this call to the stock Molly's resource-bank setter.
    UFUNCTION(BlueprintCallable)
    void SetOpenForDeposit(bool Open) {}
};
