#pragma once

#include "CommandBase.hpp"

// Commands for documentation settings that the JSON API had no access to: section/elevation/
// interior elevation settings and markers, dimension preferences and dimension elements, model
// view options, drawing settings on layouts, the 3D window and 3D styles. Each tool is covered as
// a whole: Get returns every field of the Archicad structure, Set/Modify accepts any of them.

#define TAPIR_DOC_COMMAND(ClassName)                                                                                  \
    class ClassName : public CommandBase                                                                              \
    {                                                                                                                 \
    public:                                                                                                           \
        ClassName ();                                                                                                 \
        virtual GS::String GetName () const override;                                                                 \
        virtual GS::Optional<GS::UniString> GetInputParametersSchema () const override;                               \
        virtual GS::Optional<GS::UniString> GetRawResponseSchema () const override;                                   \
        virtual GS::ObjectState Execute (const GS::ObjectState& parameters, GS::ProcessControl& processControl) const override; \
    };

TAPIR_DOC_COMMAND (GetCutPlaneDetailsCommand)
TAPIR_DOC_COMMAND (ModifyCutPlanesCommand)
TAPIR_DOC_COMMAND (GetCutPlaneDefaultsCommand)
TAPIR_DOC_COMMAND (SetCutPlaneDefaultsCommand)

TAPIR_DOC_COMMAND (GetDimensionPreferencesCommand)
TAPIR_DOC_COMMAND (SetDimensionPreferencesCommand)
TAPIR_DOC_COMMAND (GetDimensionDetailsCommand)
TAPIR_DOC_COMMAND (ModifyDimensionsCommand)
TAPIR_DOC_COMMAND (GetDimensionDefaultsCommand)
TAPIR_DOC_COMMAND (SetDimensionDefaultsCommand)

TAPIR_DOC_COMMAND (GetViewOptionsCommand)
TAPIR_DOC_COMMAND (SetViewOptionsCommand)
TAPIR_DOC_COMMAND (GetModelViewOptionsDetailsCommand)

TAPIR_DOC_COMMAND (GetDrawingSettingsCommand)
TAPIR_DOC_COMMAND (ModifyDrawingsCommand)
TAPIR_DOC_COMMAND (GetDrawingDefaultsCommand)
TAPIR_DOC_COMMAND (SetDrawingDefaultsCommand)

TAPIR_DOC_COMMAND (Get3DWindowSettingsCommand)
TAPIR_DOC_COMMAND (Set3DWindowSettingsCommand)
TAPIR_DOC_COMMAND (Get3DStylesCommand)
TAPIR_DOC_COMMAND (Set3DStyleCommand)

#undef TAPIR_DOC_COMMAND

// Sets the ID (uiId) and/or name of the Project Map item of a section/elevation/interior elevation
// view database. NoValue when no such navigator item exists.
GS::Optional<GSErrCode> SetViewNavigatorIdAndName (const API_DatabaseUnId& databaseUnId, API_ElemTypeID typeId, const GS::UniString* newId, const GS::UniString* newName, GS::UniString& errMessage);
