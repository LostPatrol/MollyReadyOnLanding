// Generate the mission initializer and its filtered shipping registry.
#pragma once

#include "Commandlets/Commandlet.h"
#include "MollyLandingAuthor.generated.h"

UCLASS()
class UMollyLandingAuthorCommandlet : public UCommandlet
{
    GENERATED_BODY()

public:
    // Generate Blueprint packages or prune the cooked registry to InitCave.
    virtual int32 Main(const FString& Params) override;
};
