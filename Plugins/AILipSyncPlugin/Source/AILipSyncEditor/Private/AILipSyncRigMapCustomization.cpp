#include "AILipSyncRigMapCustomization.h"

#include "AILipSyncRigMap.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Engine/SkeletalMesh.h"
#include "IDetailChildrenBuilder.h"
#include "IPropertyTypeCustomization.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "SSearchableComboBox.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AILipSyncRigMap"

namespace
{
FName BindingTypeName;

class SAILipSyncTargetCombo : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SAILipSyncTargetCombo) {}
        SLATE_ARGUMENT(TSharedPtr<IPropertyHandle>, TargetHandle)
        SLATE_ARGUMENT(TSharedPtr<IPropertyHandle>, KindHandle)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs)
    {
        TargetHandle = InArgs._TargetHandle;
        KindHandle = InArgs._KindHandle;
        ChildSlot
        [
            SAssignNew(Combo, SSearchableComboBox)
            .OptionsSource(&Options)
            .OnGenerateWidget(this, &SAILipSyncTargetCombo::MakeRow)
            .OnSelectionChanged(this, &SAILipSyncTargetCombo::OnSelected)
            .OnComboBoxOpening(this, &SAILipSyncTargetCombo::RefreshOptions)
            .Content()
            [
                SNew(STextBlock)
                .Text(this, &SAILipSyncTargetCombo::GetCurrentText)
                .ColorAndOpacity(this, &SAILipSyncTargetCombo::GetTextColor)
                .Font(IDetailLayoutBuilder::GetDetailFont())
            ]
        ];
        SetToolTipText(TAttribute<FText>(this, &SAILipSyncTargetCombo::GetTooltip));
    }

private:
    bool ReadKind(EAILipSyncCurveKind& OutKind) const
    {
        uint8 Raw = 0;
        if (!KindHandle.IsValid() || KindHandle->GetValue(Raw) != FPropertyAccess::Success)
        {
            return false;
        }
        OutKind = static_cast<EAILipSyncCurveKind>(Raw);
        return true;
    }

    UAILipSyncRigMap* GetMap() const
    {
        TArray<UObject*> Outers;
        if (TargetHandle.IsValid())
        {
            TargetHandle->GetOuterObjects(Outers);
        }
        UAILipSyncRigMap* First = nullptr;
        for (UObject* Outer : Outers)
        {
            UAILipSyncRigMap* Map = Cast<UAILipSyncRigMap>(Outer);
            if (!Map || (First && First->TargetMesh != Map->TargetMesh))
            {
                return nullptr;
            }
            First = Map;
        }
        return First;
    }

    void RefreshOptions()
    {
        Options.Reset();
        EAILipSyncCurveKind Kind = EAILipSyncCurveKind::MorphTarget;
        TArray<FName> Names;
        if (ReadKind(Kind))
        {
            if (const UAILipSyncRigMap* Map = GetMap())
            {
                AILipSync::CollectRigTargetNames(Map->TargetMesh.LoadSynchronous(), Kind, Names);
            }
        }
        FName Current = NAME_None;
        const bool bHasCurrent = TargetHandle.IsValid() &&
            TargetHandle->GetValue(Current) == FPropertyAccess::Success && !Current.IsNone();
        TSharedPtr<FString> Selected;
        for (const FName& Name : Names)
        {
            TSharedPtr<FString> Item = MakeShared<FString>(Name.ToString());
            if (bHasCurrent && Name == Current)
            {
                Selected = Item;
            }
            Options.Add(Item);
        }
        if (bHasCurrent && !Selected.IsValid())
        {
            Selected = MakeShared<FString>(Current.ToString());
            Options.Insert(Selected, 0);
        }
        if (Combo.IsValid())
        {
            Combo->RefreshOptions();
            if (Selected.IsValid())
            {
                Combo->SetSelectedItem(Selected);
            }
            else
            {
                Combo->ClearSelection();
            }
        }
    }

    FText GetCurrentText() const
    {
        FName Current = NAME_None;
        if (!TargetHandle.IsValid() || TargetHandle->GetValue(Current) != FPropertyAccess::Success)
        {
            return LOCTEXT("MultipleTargets", "Multiple Values");
        }
        if (!Current.IsNone())
        {
            return FText::FromName(Current);
        }
        EAILipSyncCurveKind Kind = EAILipSyncCurveKind::MorphTarget;
        if (!ReadKind(Kind))
        {
            return LOCTEXT("SelectTarget", "Select Target");
        }
        return Kind == EAILipSyncCurveKind::MorphTarget
            ? LOCTEXT("SelectMorph", "Select Morph Target")
            : LOCTEXT("SelectCurve", "Select Animation Curve");
    }

    FSlateColor GetTextColor() const
    {
        FName Current = NAME_None;
        if (TargetHandle.IsValid() && TargetHandle->GetValue(Current) == FPropertyAccess::Success && Current.IsNone())
        {
            return FSlateColor::UseSubduedForeground();
        }
        return FSlateColor::UseForeground();
    }

    FText GetTooltip() const
    {
        EAILipSyncCurveKind Kind = EAILipSyncCurveKind::MorphTarget;
        if (!ReadKind(Kind))
        {
            return LOCTEXT("NeedOneKind", "Use one Kind value to list target names.");
        }
        const bool bMorph = Kind == EAILipSyncCurveKind::MorphTarget;
        const UAILipSyncRigMap* Map = GetMap();
        if (!Map || Map->TargetMesh.IsNull())
        {
            return bMorph
                ? LOCTEXT("NeedMeshMorph", "Set Target Mesh to list its morph targets.")
                : LOCTEXT("NeedMeshCurve", "Set Target Mesh to list animation curves on its skeleton.");
        }
        FName Current = NAME_None;
        if (const USkeletalMesh* Mesh = Map->TargetMesh.Get();
            Mesh && TargetHandle.IsValid() && TargetHandle->GetValue(Current) == FPropertyAccess::Success && !Current.IsNone())
        {
            TArray<FName> Names;
            AILipSync::CollectRigTargetNames(Mesh, Kind, Names);
            if (!Names.Contains(Current))
            {
                return bMorph
                    ? LOCTEXT("MissingMorph", "This name is not a morph target on Target Mesh.")
                    : LOCTEXT("MissingCurve", "This name is not an animation curve on the Target Mesh skeleton.");
            }
        }
        return bMorph
            ? LOCTEXT("MorphTip", "Morph target on Target Mesh.")
            : LOCTEXT("CurveTip", "Animation curve on the Target Mesh skeleton.");
    }

    TSharedRef<SWidget> MakeRow(TSharedPtr<FString> Item) const
    {
        return SNew(STextBlock)
            .Text(FText::FromString(Item.IsValid() ? *Item : FString()))
            .Font(IDetailLayoutBuilder::GetDetailFont());
    }

    void OnSelected(TSharedPtr<FString> Item, ESelectInfo::Type SelectInfo)
    {
        if (!Item.IsValid() || SelectInfo == ESelectInfo::OnNavigation || !TargetHandle.IsValid())
        {
            return;
        }
        const FName Selected(*Item);
        FName Current = NAME_None;
        if (TargetHandle->GetValue(Current) == FPropertyAccess::Success && Current == Selected)
        {
            return;
        }
        TargetHandle->SetValue(Selected);
    }

    TSharedPtr<IPropertyHandle> TargetHandle;
    TSharedPtr<IPropertyHandle> KindHandle;
    TSharedPtr<SSearchableComboBox> Combo;
    TArray<TSharedPtr<FString>> Options;
};

class FAILipSyncCurveBindingCustomization : public IPropertyTypeCustomization
{
public:
    static TSharedRef<IPropertyTypeCustomization> MakeInstance()
    {
        return MakeShared<FAILipSyncCurveBindingCustomization>();
    }

    void CustomizeHeader(TSharedRef<IPropertyHandle> StructPropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils&) override
    {
        KindHandle = StructPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAILipSyncCurveBinding, Kind));
        TargetHandle = StructPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAILipSyncCurveBinding, TargetCurve));
        HeaderRow.ShouldAutoExpand(true);
        HeaderRow.NameContent()
        [
            StructPropertyHandle->CreatePropertyNameWidget()
        ];
        HeaderRow.ValueContent()
        .MinDesiredWidth(250.0f)
        [
            SNew(STextBlock)
            .Text(TAttribute<FText>(this, &FAILipSyncCurveBindingCustomization::GetHeaderText))
            .ColorAndOpacity(TAttribute<FSlateColor>(this, &FAILipSyncCurveBindingCustomization::GetHeaderColor))
            .Font(IDetailLayoutBuilder::GetDetailFont())
        ];
    }

    void CustomizeChildren(TSharedRef<IPropertyHandle> StructPropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils&) override
    {
        if (!KindHandle.IsValid())
        {
            KindHandle = StructPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAILipSyncCurveBinding, Kind));
        }
        if (!TargetHandle.IsValid())
        {
            TargetHandle = StructPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAILipSyncCurveBinding, TargetCurve));
        }
        const TSharedPtr<IPropertyHandle> GainHandle =
            StructPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAILipSyncCurveBinding, Gain));
        if (KindHandle.IsValid())
        {
            ChildBuilder.AddProperty(KindHandle.ToSharedRef());
        }
        if (TargetHandle.IsValid())
        {
            ChildBuilder.AddCustomRow(LOCTEXT("TargetFilter", "Morph Target Animation Curve"))
            .NameContent()
            [
                SNew(STextBlock)
                .Text(TAttribute<FText>(this, &FAILipSyncCurveBindingCustomization::GetTargetLabel))
                .Font(IDetailLayoutBuilder::GetDetailFont())
            ]
            .ValueContent()
            .MinDesiredWidth(250.0f)
            [
                SNew(SAILipSyncTargetCombo)
                .TargetHandle(TargetHandle)
                .KindHandle(KindHandle)
            ];
        }
        if (GainHandle.IsValid())
        {
            ChildBuilder.AddProperty(GainHandle.ToSharedRef());
        }
    }

private:
    FText GetHeaderText() const
    {
        FName Current = NAME_None;
        if (!TargetHandle.IsValid() || TargetHandle->GetValue(Current) != FPropertyAccess::Success)
        {
            return LOCTEXT("MultipleHeaderTargets", "Multiple Values");
        }
        return Current.IsNone() ? LOCTEXT("NoTarget", "None") : FText::FromName(Current);
    }

    FSlateColor GetHeaderColor() const
    {
        FName Current = NAME_None;
        if (!TargetHandle.IsValid() || TargetHandle->GetValue(Current) != FPropertyAccess::Success || Current.IsNone())
        {
            return FSlateColor::UseSubduedForeground();
        }
        return FSlateColor::UseForeground();
    }

    FText GetTargetLabel() const
    {
        uint8 Raw = 0;
        if (!KindHandle.IsValid() || KindHandle->GetValue(Raw) != FPropertyAccess::Success)
        {
            return LOCTEXT("Target", "Target");
        }
        return static_cast<EAILipSyncCurveKind>(Raw) == EAILipSyncCurveKind::MorphTarget
            ? LOCTEXT("MorphTarget", "Morph Target")
            : LOCTEXT("AnimationCurve", "Animation Curve");
    }

    TSharedPtr<IPropertyHandle> KindHandle;
    TSharedPtr<IPropertyHandle> TargetHandle;
};
}

void AILipSync::RegisterRigMapCustomization()
{
    FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
    BindingTypeName = FAILipSyncCurveBinding::StaticStruct()->GetFName();
    PropertyModule.RegisterCustomPropertyTypeLayout(BindingTypeName,
        FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FAILipSyncCurveBindingCustomization::MakeInstance));
    PropertyModule.NotifyCustomizationModuleChanged();
}

void AILipSync::UnregisterRigMapCustomization()
{
    if (BindingTypeName.IsNone() || !FModuleManager::Get().IsModuleLoaded("PropertyEditor"))
    {
        return;
    }
    FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
    PropertyModule.UnregisterCustomPropertyTypeLayout(BindingTypeName);
    PropertyModule.NotifyCustomizationModuleChanged();
    BindingTypeName = NAME_None;
}

#undef LOCTEXT_NAMESPACE
