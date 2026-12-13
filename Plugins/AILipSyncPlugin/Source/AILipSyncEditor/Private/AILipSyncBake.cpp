#include "AILipSyncBake.h"

#include "Animation/AnimCurveMetadata.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/MemStack.h"
#include "Misc/PackageName.h"
#include "ObjectTools.h"

namespace AILipSync
{
namespace
{
bool WriteCurve(IAnimationDataController& Controller, FName Name, int32 Frames, int32 Fps,
    TFunctionRef<float(int32)> Value, FString& Error)
{
    const FAnimationCurveIdentifier Id(Name, ERawCurveTrackTypes::RCT_Float);
    TArray<FRichCurveKey> Keys;
    Keys.Reserve(Frames);
    for (int32 Index = 0; Index < Frames; ++Index)
    {
        FRichCurveKey Key(static_cast<float>(Index) / Fps, Value(Index));
        Key.InterpMode = RCIM_Linear;
        Keys.Add(Key);
    }
    if (!Controller.AddCurve(Id, AACF_DefaultCurve, false) || !Controller.SetCurveKeys(Id, Keys, false))
    {
        Error = FString::Printf(TEXT("Could not write curve %s."), *Name.ToString());
        return false;
    }
    return true;
}

bool IsRigLogicControl(FName Name)
{
    return Name.ToString().StartsWith(TEXT("CTRL_expressions_"), ESearchCase::IgnoreCase);
}

struct FFacePoseBindings
{
    TArray<FName> PoseNames;
    TArray<int32> SourceIndices;
    TArray<FName> Controls;
    TArray<int32, TInlineAllocator<4>> NativeMouthCloseControls;
};

void EvaluateFaceControls(UPoseAsset& Pose, TArray<FName>& PoseNames, TArray<float>& Weights,
    TArray<FName>& CurveNames, TArray<float>& CurveValues)
{
    // UE's blended curve uses the thread's mem stack, including when called from editor tools.
    FMemMark Mark(FMemStack::Get());
    CurveNames.Reset();
    CurveValues.Reset();
    Pose.GetAnimationCurveOnly(PoseNames, Weights, CurveNames, CurveValues);
}

bool ResolveFacePose(const USkeleton* Skeleton, UPoseAsset* Pose, FFacePoseBindings& Out, FString& Error)
{
    if (!Skeleton || Skeleton->GetReferenceSkeleton().GetNum() == 0 || !Pose || Pose->GetSkeleton() != Skeleton)
    {
        Error = TEXT("Choose the MetaHuman ARKit Pose Asset that uses the target face Skeleton.");
        return false;
    }
    FFacePoseBindings Result;
    for (int32 Index = 0; Index < ChannelCount; ++Index)
    {
        const FName Name(*Channels()[Index]);
        if (Pose->ContainsPose(Name))
        {
            Result.PoseNames.Add(Name);
            Result.SourceIndices.Add(Index);
        }
    }
    for (FName Control : Pose->GetCurveFNames())
    {
        if (IsRigLogicControl(Control))
        {
            Result.Controls.Add(Control);
        }
    }
    if (Result.Controls.IsEmpty())
    {
        Error = TEXT("The selected Pose Asset has no MetaHuman CTRL_expressions_ control curves.");
        return false;
    }
    for (const FName Required : { FName(TEXT("jawOpen")), FName(TEXT("mouthClose")),
        FName(TEXT("mouthFunnel")), FName(TEXT("mouthPucker")) })
    {
        if (!Result.PoseNames.Contains(Required))
        {
            if (Required == TEXT("mouthClose"))
            {
                // The stock 5.5 MetaHuman Pose Asset handles MouthClose in Face_AnimBP,
                // not as a named pose. Bake its four lip-together controls here because
                // the native Sequencer path bypasses that graph.
                for (const FName Control : {FName(TEXT("CTRL_expressions_mouthLipsTogetherUL")),
                    FName(TEXT("CTRL_expressions_mouthLipsTogetherUR")), FName(TEXT("CTRL_expressions_mouthLipsTogetherDL")),
                    FName(TEXT("CTRL_expressions_mouthLipsTogetherDR"))})
                {
                    const int32 ControlIndex = Result.Controls.IndexOfByKey(Control);
                    if (ControlIndex != INDEX_NONE)
                    {
                        Result.NativeMouthCloseControls.Add(ControlIndex);
                    }
                }
                if (Result.NativeMouthCloseControls.Num() == 4)
                {
                    continue;
                }
            }
            Error = FString::Printf(TEXT("The MetaHuman ARKit Pose Asset is missing %s."), *Required.ToString());
            return false;
        }
        TArray<FName> PoseNames{Required};
        TArray<float> Weights{1.0f};
        TArray<FName> Names;
        TArray<float> Values;
        EvaluateFaceControls(*Pose, PoseNames, Weights, Names, Values);
        bool bDrivesControl = false;
        for (int32 Index = 0; Index < Names.Num(); ++Index)
        {
            bDrivesControl |= IsRigLogicControl(Names[Index]) && FMath::IsFinite(Values[Index]) &&
                !FMath::IsNearlyZero(Values[Index]);
        }
        if (!bDrivesControl)
        {
            Error = FString::Printf(TEXT("Pose %s does not drive any MetaHuman expression controls."), *Required.ToString());
            return false;
        }
    }
    Out = MoveTemp(Result);
    Error.Reset();
    return true;
}
}

bool ResolveRig(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map, TArray<FBinding>& Out, FString& Error)
{
    const USkeleton* Skeleton = Mesh.GetSkeleton();
    if (!Skeleton || Skeleton->GetReferenceSkeleton().GetNum() == 0)
    {
        Error = TEXT("The target Skeletal Mesh needs a Skeleton with at least one bone.");
        return false;
    }

    TArray<FBinding> Bindings;
    TArray<FString> Missing;
    TSet<FName> Destinations;
    for (int32 Index = 0; Index < ChannelCount; ++Index)
    {
        const FName Source(*Channels()[Index]);
        const FAILipSyncCurveBinding Direct{
            .Kind = EAILipSyncCurveKind::MorphTarget, .TargetCurve = Source, .Gain = 1.0f};
        const FAILipSyncCurveBinding* Destination = Map ? Map->Channels.Find(Source) : &Direct;
        if (!Destination)
        {
            continue;
        }
        if (Destination->TargetCurve.IsNone() || !FMath::IsFinite(Destination->Gain) || Destination->Gain < 0 ||
            Destinations.Contains(Destination->TargetCurve))
        {
            Error = FString::Printf(TEXT("Invalid or duplicate target binding for %s."), *Source.ToString());
            return false;
        }
        const bool bExists = Destination->Kind == EAILipSyncCurveKind::MorphTarget
            ? Mesh.FindMorphTarget(Destination->TargetCurve) != nullptr
            : Skeleton->GetCurveMetaData(Destination->TargetCurve) != nullptr;
        if (!bExists)
        {
            Missing.Add(Destination->TargetCurve.ToString());
        }
        Destinations.Add(Destination->TargetCurve);
        Bindings.Add({Index, *Destination});
    }
    if (Bindings.IsEmpty() || (Map && Bindings.Num() != Map->Channels.Num()))
    {
        Error = TEXT("The mapping is empty or includes an unknown ARKit source channel.");
        return false;
    }
    if (!Missing.IsEmpty())
    {
        Error = FString::Printf(TEXT("%d target %s not found: %s%s"),
            Missing.Num(), Map ? TEXT("curves") : TEXT("morph targets"),
            *FString::Join(Missing, TEXT(", ")),
            Map ? TEXT(". Check the rig map.") : TEXT(". Use an AILipSyncRigMap for different names or partial rigs."));
        return false;
    }
    Out = MoveTemp(Bindings);
    Error.Reset();
    return true;
}

bool ValidateRig(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map, FString& Error)
{
    if (Map && !Map->FacePoseAsset.IsNull())
    {
        FFacePoseBindings Bindings;
        return ResolveFacePose(Mesh.GetSkeleton(), Map->FacePoseAsset.LoadSynchronous(), Bindings, Error);
    }
    TArray<FBinding> Bindings;
    return ResolveRig(Mesh, Map, Bindings, Error);
}

bool WriteCurves(UAnimSequence& Sequence, const FClip& Clip, const TArray<FBinding>& Bindings, FString& Error)
{
    IAnimationDataController& Controller = Sequence.GetController();
    Controller.InitializeModel();
    IAnimationDataController::FScopedBracket Bracket(Controller, NSLOCTEXT("AILipSync", "BakeCurves", "Bake lip-sync curves"), false);
    Controller.SetFrameRate(FFrameRate(Clip.Fps, 1), false);
    Controller.SetNumberOfFrames(FFrameNumber(Clip.Frames.Num() - 1), false);
    for (const FBinding& Binding : Bindings)
    {
        if (!WriteCurve(Controller, Binding.Destination.TargetCurve, Clip.Frames.Num(), Clip.Fps,
            [&Clip, &Binding](int32 Index) {
                return FMath::Min(1.0f, Clip.Frames[Index][Binding.SourceIndex] * Binding.Destination.Gain);
            }, Error))
        {
            return false;
        }
    }
    Controller.NotifyPopulated();
    Error.Reset();
    return true;
}

bool WriteFacePoseCurves(UAnimSequence& Sequence, UPoseAsset& PoseAsset, const FClip& Clip, FString& Error)
{
    FFacePoseBindings Bindings;
    if (!ResolveFacePose(Sequence.GetSkeleton(), &PoseAsset, Bindings, Error))
    {
        return false;
    }
    const int32 FrameCount = Clip.Frames.Num();
    const int64 KeyCount = int64(FrameCount) * Bindings.Controls.Num();
    if (KeyCount > 5'000'000)
    {
        Error = TEXT("This MetaHuman clip is too long for one bake. Split the WAV into shorter lines.");
        return false;
    }
    TArray<float> TrackSamples;
    TrackSamples.SetNumZeroed(KeyCount);
    TMap<FName, int32> ControlIndices;
    for (int32 Index = 0; Index < Bindings.Controls.Num(); ++Index)
    {
        ControlIndices.Add(Bindings.Controls[Index], Index);
    }
    TArray<float> Weights;
    Weights.SetNumUninitialized(Bindings.PoseNames.Num());
    TArray<FName> NativeNames;
    TArray<float> NativeValues;
    const int32 MouthClose = Channels().IndexOfByKey(TEXT("mouthClose"));
    for (int32 Frame = 0; Frame < FrameCount; ++Frame)
    {
        for (int32 Slot = 0; Slot < Weights.Num(); ++Slot)
        {
            Weights[Slot] = Clip.Frames[Frame][Bindings.SourceIndices[Slot]];
        }
        EvaluateFaceControls(PoseAsset, Bindings.PoseNames, Weights, NativeNames, NativeValues);
        for (int32 Index = 0; Index < NativeNames.Num(); ++Index)
        {
            if (const int32* Control = ControlIndices.Find(NativeNames[Index]))
            {
                if (!FMath::IsFinite(NativeValues[Index]))
                {
                    Error = TEXT("The Face Pose Asset evaluated to a non-finite expression control.");
                    return false;
                }
                TrackSamples[*Control * FrameCount + Frame] = NativeValues[Index];
            }
        }
        for (const int32 Control : Bindings.NativeMouthCloseControls)
        {
            float& Value = TrackSamples[Control * FrameCount + Frame];
            Value = FMath::Max(Value, Clip.Frames[Frame][MouthClose]);
        }
    }

    IAnimationDataController& Controller = Sequence.GetController();
    Controller.InitializeModel();
    IAnimationDataController::FScopedBracket Bracket(Controller,
        NSLOCTEXT("AILipSync", "BakeFaceControls", "Bake MetaHuman face controls"), false);
    Controller.SetFrameRate(FFrameRate(Clip.Fps, 1), false);
    Controller.SetNumberOfFrames(FFrameNumber(FrameCount - 1), false);
    for (int32 Index = 0; Index < Bindings.Controls.Num(); ++Index)
    {
        if (!WriteCurve(Controller, Bindings.Controls[Index], FrameCount, Clip.Fps,
            [&TrackSamples, Offset = Index * FrameCount](int32 Frame) { return TrackSamples[Offset + Frame]; }, Error))
        {
            return false;
        }
    }
    Controller.NotifyPopulated();
    Error.Reset();
    return true;
}

UAnimSequence* BakeAsset(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map,
    const FClip& Clip, const FString& SourceName, FString& Error, const FString& OutputFolder)
{
    const bool bFacePose = Map && !Map->FacePoseAsset.IsNull();
    UPoseAsset* Pose = bFacePose ? Map->FacePoseAsset.LoadSynchronous() : nullptr;
    TArray<FBinding> Bindings;
    if (bFacePose ? !ValidateRig(Mesh, Map, Error) : !ResolveRig(Mesh, Map, Bindings, Error))
    {
        return nullptr;
    }

    FString PackageName;
    FString AssetName;
    const FString Stem = ObjectTools::SanitizeObjectName(FPaths::GetBaseFilename(SourceName)).Left(80);
    FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get()
        .CreateUniqueAssetName(OutputFolder / (TEXT("AS_") + Stem), TEXT("_LipSync"), PackageName, AssetName);
    UPackage* Package = CreatePackage(*PackageName);
    UAnimSequence* Sequence = NewObject<UAnimSequence>(Package, *AssetName, RF_Public | RF_Standalone | RF_Transactional);
    USkeleton* Skeleton = Mesh.GetSkeleton();
    Sequence->SetSkeleton(Skeleton);
    Sequence->SetPreviewMesh(&Mesh, false);
    if (!(Pose ? WriteFacePoseCurves(*Sequence, *Pose, Clip, Error) : WriteCurves(*Sequence, Clip, Bindings, Error)))
    {
        Sequence->ClearFlags(RF_Public | RF_Standalone);
        Sequence->MarkAsGarbage();
        return nullptr;
    }

    // This flag lives on the shared skeleton (in UE 5.5), not on an AnimSequence.
    for (const FBinding& Binding : Bindings)
    {
        if (Binding.Destination.Kind == EAILipSyncCurveKind::MorphTarget)
        {
            Skeleton->AccumulateCurveMetaData(Binding.Destination.TargetCurve, false, true);
        }
    }
    FAssetRegistryModule::AssetCreated(Sequence);
    Sequence->MarkPackageDirty();
    return Sequence;
}
}
