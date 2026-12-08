#include "DocumentationSettingsCommands.hpp"
#include "DocumentationSettingsFields.hpp"
#include "ElementGDLParameterCommands.hpp"
#include "MigrationHelper.hpp"

#include <cmath>

using namespace StructFields;
using namespace DocFields;

// =============================================================================================
// Common helpers
// =============================================================================================

namespace {

constexpr double CompareTolerance = 1e-6;

// The fields of `requested` that do not read back with the same value in `actual`: Archicad may
// ignore or adjust a written value without an error, so every Set/Modify reports what did not
// stick instead of claiming success.
void CollectNotApplied (const GS::ObjectState& requested, const GS::ObjectState& actual, const GS::UniString& prefix, GS::Array<GS::UniString>& notApplied)
{
    for (const GS::String& name : requested.GetFieldNames ()) {
        const GS::UniString path = prefix.IsEmpty () ? GS::UniString (name.ToCStr ()) : prefix + "." + GS::UniString (name.ToCStr ());
        if (!actual.Contains (name)) {
            continue;   // computed write-only helpers (e.g. scale on a drawing without view scale)
        }
        const GS::ObjectState::Type type = requested.GetType (name);
        if (type == GS::ObjectState::Object) {
            const GS::ObjectState* req = requested.Get (name);
            const GS::ObjectState* act = actual.Get (name);
            if (req != nullptr && act != nullptr) {
                CollectNotApplied (*req, *act, path, notApplied);
            }
        } else if (type == GS::ObjectState::Bool) {
            bool a = false;
            bool b = false;
            requested.Get (name, a);
            actual.Get (name, b);
            if (a != b) {
                notApplied.Push (path);
            }
        } else if (type == GS::ObjectState::String) {
            GS::UniString a;
            GS::UniString b;
            requested.Get (name, a);
            actual.Get (name, b);
            if (a != b) {
                notApplied.Push (path);
            }
        } else if (type == GS::ObjectState::Int || type == GS::ObjectState::UInt || type == GS::ObjectState::Real) {
            double a = 0.0;
            double b = 0.0;
            GetNumber (requested, name, a);
            GetNumber (actual, name, b);
            if (std::fabs (a - b) > CompareTolerance * std::max (1.0, std::fabs (a))) {
                notApplied.Push (path);
            }
        }
    }
}

GS::ObjectState WithNotApplied (GS::ObjectState result, const GS::Array<GS::UniString>& notApplied)
{
    if (!notApplied.IsEmpty ()) {
        const auto& list = result.AddList<GS::UniString> ("notApplied");
        for (const GS::UniString& path : notApplied) {
            list (path);
        }
    }
    return result;
}

GS::UniString ElementTypeName (API_ElemTypeID typeId)
{
    switch (typeId) {
        case API_CutPlaneID:          return "Section";
        case API_ElevationID:         return "Elevation";
        case API_InteriorElevationID: return "InteriorElevation";
        default:                      return GetElementTypeNonLocalizedName (typeId);
    }
}

bool CutPlaneTypeFromName (const GS::UniString& name, API_ElemTypeID& typeId)
{
    if (name == "Section") {
        typeId = API_CutPlaneID;
    } else if (name == "Elevation") {
        typeId = API_ElevationID;
    } else if (name == "InteriorElevation") {
        typeId = API_InteriorElevationID;
    } else {
        return false;
    }
    return true;
}

void SetElemType (API_Element& element, API_ElemTypeID typeId)
{
#ifdef ServerMainVers_2600
    element.header.type = typeId;
#else
    element.header.typeID = typeId;
#endif
}

void AddCoordList (GS::ObjectState& os, const char* name, const API_Coord* coords)
{
    const auto& list = os.AddList<GS::ObjectState> (name);
    if (coords != nullptr) {
        const GSSize n = BMGetPtrSize (reinterpret_cast<GSConstPtr> (coords)) / sizeof (API_Coord);
        for (GSSize ii = 0; ii < n; ++ii) {
            list (GS::ObjectState ("x", coords[ii].x, "y", coords[ii].y));
        }
    }
}

// Copies one field of any type. ObjectState::Get (name) gives a pointer only for object fields
// (nullptr for numbers, strings and lists), so fields are copied by their type.
void CopyField (const GS::ObjectState& from, const GS::String& name, GS::ObjectState& to)
{
    switch (from.GetType (name)) {
        case GS::ObjectState::Bool:   { bool v = false; from.Get (name, v); to.Add (name, v); break; }
        case GS::ObjectState::Int:
        case GS::ObjectState::UInt:   { Int64 v = 0; from.Get (name, v); to.Add (name, v); break; }
        case GS::ObjectState::Real:   { double v = 0.0; from.Get (name, v); to.Add (name, v); break; }
        case GS::ObjectState::String: { GS::UniString v; from.Get (name, v); to.Add (name, v); break; }
        case GS::ObjectState::Object: { const GS::ObjectState* v = from.Get (name); if (v != nullptr) to.Add (name, *v); break; }
        case GS::ObjectState::List: {
            GS::Array<GS::ObjectState> objects;
            GS::Array<double> numbers;
            GS::Array<GS::UniString> strings;
            if (from.Get (name, objects)) {
                const auto& l = to.AddList<GS::ObjectState> (name);
                for (const auto& o : objects) l (o);
            } else if (from.Get (name, numbers)) {
                const auto& l = to.AddList<double> (name);
                for (double d : numbers) l (d);
            } else if (from.Get (name, strings)) {
                const auto& l = to.AddList<GS::UniString> (name);
                for (const auto& t : strings) l (t);
            }
            break;
        }
    }
}

GS::ObjectState WithoutField (const GS::ObjectState& os, const char* skipped)
{
    GS::ObjectState result;
    for (const GS::String& name : os.GetFieldNames ()) {
        if (name != skipped) {
            CopyField (os, name, result);
        }
    }
    return result;
}

// Reads a placed marker object (a library part instance owned by a section, elevation or interior
// elevation) with its parameters.
GSErrCode ReadMarkerObject (const API_Guid& markerGuid, API_Element& marker, API_ElementMemo& memo)
{
    marker = {};
    memo = {};
    marker.header.guid = markerGuid;
    GSErrCode err = ACAPI_Element_Get (&marker);
    if (err == NoError) {
        err = ACAPI_Element_GetMemo (markerGuid, &memo, APIMemoMask_AddPars);
    }
    return err;
}

GS::ObjectState MarkerObjectState (const API_Guid& markerGuid)
{
    API_Element marker = {};
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const GSErrCode err = ReadMarkerObject (markerGuid, marker, memo);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to read the marker object.");
    }
    GS::ObjectState os;
    os.Add ("elementId", CreateGuidObjectState (markerGuid));
    os.Add ("libraryPartIndex", marker.object.libInd);
    AddLibPartParametersToObjectState (os, marker.object.libInd, memo.params);
    return os;
}

GS::ObjectState MarkerSubElementState (const API_SubElement& sub)
{
    GS::ObjectState os;
    os.Add ("libraryPartIndex", sub.subElem.object.libInd);
    AddLibPartParametersToObjectState (os, sub.subElem.object.libInd, sub.memo.params);
    return os;
}

// Applies {libraryPartName?, parameters?} to a marker sub element: a new library part replaces the
// object and its parameter list (the library part's own defaults), then the given parameters.
GSErrCode ApplyMarkerChange (const GS::ObjectState& change, const API_Guid& ownerGuid, API_SubElement& sub, GS::UniString& err)
{
    GS::UniString libraryPartName;
    if (change.Get ("libraryPartName", libraryPartName)) {
        API_LibPart libPart = {};
        GS::ucscpy (libPart.docu_UName, libraryPartName.ToUStr ());
        GSErrCode searchErr = ACAPI_LibraryPart_Search (&libPart, false, true);
        delete libPart.location;
        if (searchErr != NoError) {
            err = GS::UniString::Printf ("Not found library part with name '%T'.", libraryPartName.ToPrintf ());
            return searchErr;
        }
        double a = 0.0;
        double b = 0.0;
        Int32 addParNum = 0;
        API_AddParType** addPars = nullptr;
        searchErr = ACAPI_LibraryPart_GetParams (libPart.index, &a, &b, &addParNum, &addPars);
        if (searchErr != NoError || addPars == nullptr) {
            err = "Failed to get the parameters of the new marker library part.";
            return searchErr != NoError ? searchErr : APIERR_GENERAL;
        }
        if (sub.memo.params != nullptr) {
            ACAPI_DisposeAddParHdl (&sub.memo.params);
        }
        sub.memo.params = addPars;
        sub.subElem.object.libInd = libPart.index;
        sub.subElem.object.xRatio = a;
        sub.subElem.object.yRatio = b;
    }

    GS::Array<GS::ObjectState> parameters;
    if (change.Get ("parameters", parameters)) {
        if (sub.memo.params == nullptr) {
            err = "The marker has no parameters.";
            return APIERR_GENERAL;
        }
        for (const GS::ObjectState& parameter : parameters) {
            const GSErrCode parErr = SetLibPartParameterFromObjectState (parameter, ownerGuid, sub.memo.params, err);
            if (parErr != NoError) {
                return parErr;
            }
        }
    }
    return NoError;
}

GS::UniString MarkerChangeSchema ()
{
    return R"({
        "type": "object",
        "description": "Marker object change: another library part (the marker type) and/or GDL parameters of the marker (name or index + value, as SetMarkerParametersOfElements).",
        "properties": {
            "libraryPartName": { "type": "string", "description": "Name of the marker library part to use (e.g. a section marker object of the loaded library)." },
            "parameters": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "name": { "type": "string" },
                        "index": { "type": "integer" },
                        "value": {}
                    },
                    "additionalProperties": false,
                    "required": [ "value" ]
                }
            }
        },
        "additionalProperties": false
    })";
}

// The settings object of a section, elevation or interior elevation element.
GS::ObjectState CutPlaneSettingsToObjectState (const API_Element& element, API_ElemTypeID typeId)
{
    if (typeId == API_InteriorElevationID) {
        return ToObjectState (element.interiorElevation, InteriorElevationFields ());
    }
    if (typeId == API_ElevationID) {
        return ToObjectState (element.elevation, CutPlaneFields ());
    }
    return ToObjectState (element.cutPlane, CutPlaneFields ());
}

bool CutPlaneSettingsFromObjectState (API_Element& element, API_ElemTypeID typeId, const GS::ObjectState& settings, GS::UniString& err)
{
    if (typeId == API_InteriorElevationID) {
        return FromObjectState (element.interiorElevation, settings, InteriorElevationFields (), err);
    }
    if (typeId == API_ElevationID) {
        return FromObjectState (element.elevation, settings, CutPlaneFields (), err);
    }
    return FromObjectState (element.cutPlane, settings, CutPlaneFields (), err);
}

const API_SectionSegment& SegmentOf (const API_Element& element, API_ElemTypeID typeId)
{
    if (typeId == API_InteriorElevationID) {
        return element.interiorElevation.segment;
    }
    if (typeId == API_ElevationID) {
        return element.elevation.segment;
    }
    return element.cutPlane.segment;
}

bool IsCutPlaneType (API_ElemTypeID typeId)
{
    return typeId == API_CutPlaneID || typeId == API_ElevationID || typeId == API_InteriorElevationID;
}

GS::UniString ElementsInputSchema ()
{
    return R"({
        "type": "object",
        "properties": {
            "elements": { "$ref": "#/Elements" }
        },
        "additionalProperties": false,
        "required": [ "elements" ]
    })";
}

GS::UniString CutPlaneTypeSchema ()
{
    return R"("type": { "type": "string", "enum": [ "Section", "Elevation", "InteriorElevation" ], "description": "Which tool's defaults." })";
}

} // namespace

// =============================================================================================
// GetCutPlaneDetails
// =============================================================================================

GetCutPlaneDetailsCommand::GetCutPlaneDetailsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetCutPlaneDetailsCommand::GetName () const { return "GetCutPlaneDetails"; }

GS::Optional<GS::UniString> GetCutPlaneDetailsCommand::GetInputParametersSchema () const { return ElementsInputSchema (); }

GS::Optional<GS::UniString> GetCutPlaneDetailsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"cutPlanes\":{\"type\":\"array\",\"items\":{\"oneOf\":[{\"type\":\"object\",\"properties\":{"
        "\"elementId\":{\"$ref\":\"#/ElementId\"},"
        "\"elementType\":{\"type\":\"string\",\"description\":\"Section, Elevation or InteriorElevation.\"},"
        "\"settings\":{\"description\":\"Section/elevation settings (interior elevations: the interior elevation fields).\"," + ObjectSchemaBody (CutPlaneFields (), false) + "},"
        "\"markers\":{\"type\":\"object\",\"description\":\"Placed marker objects: begin, middle, end, storyLevel (sections/elevations), common (interior elevations); each with elementId, libPart, parameters.\"},"
        "\"coordinates\":{\"type\":\"object\",\"description\":\"main, distant and depth line coordinates.\"},"
        "\"segments\":{\"type\":\"array\",\"description\":\"Interior elevations: settings of each segment.\",\"items\":{" + ObjectSchemaBody (SectionSegmentFields (), false) + "}}"
        "},\"required\":[\"elementId\",\"elementType\",\"settings\"]},{\"$ref\":\"#/ErrorItem\"}]}}},\"additionalProperties\":false,\"required\":[\"cutPlanes\"]}";
}

GS::ObjectState GetCutPlaneDetailsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);

    GS::ObjectState response;
    const auto& list = response.AddList<GS::ObjectState> ("cutPlanes");

    for (const GS::ObjectState& item : elements) {
        const API_Guid guid = GetGuidFromElementsArrayItem (item);
        API_Element element = {};
        element.header.guid = guid;
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError) {
            list (CreateErrorResponse (err, "Element not found."));
            continue;
        }
        const API_ElemTypeID typeId = GetElemTypeId (element.header);
        if (!IsCutPlaneType (typeId)) {
            list (CreateErrorResponse (APIERR_BADELEMENTTYPE, "The element is not a section, elevation or interior elevation."));
            continue;
        }

        API_ElementMemo memo = {};
        const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
        ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_All);

        GS::ObjectState os;
        os.Add ("elementId", CreateGuidObjectState (guid));
        os.Add ("elementType", ElementTypeName (typeId));
        os.Add ("settings", CutPlaneSettingsToObjectState (element, typeId));

        GS::ObjectState markers;
        const API_SectionSegment& segment = SegmentOf (element, typeId);
        if (typeId != API_InteriorElevationID) {
            if (segment.begMarkerId != APINULLGuid) markers.Add ("begin", MarkerObjectState (segment.begMarkerId));
            if (segment.midMarkerId != APINULLGuid) markers.Add ("middle", MarkerObjectState (segment.midMarkerId));
            if (segment.endMarkerId != APINULLGuid) markers.Add ("end", MarkerObjectState (segment.endMarkerId));
        } else if (element.interiorElevation.markerGuid != APINULLGuid) {
            markers.Add ("common", MarkerObjectState (element.interiorElevation.markerGuid));
        }
        if (segment.shSymbolId != APINULLGuid) {
            markers.Add ("storyLevel", MarkerObjectState (segment.shSymbolId));
        }
        os.Add ("markers", markers);

        GS::ObjectState coordinates;
        AddCoordList (coordinates, "main", memo.sectionSegmentMainCoords);
        AddCoordList (coordinates, "distant", memo.sectionSegmentDistCoords);
        AddCoordList (coordinates, "depth", memo.sectionSegmentDepthCoords);
        os.Add ("coordinates", coordinates);

        if (typeId == API_InteriorElevationID && memo.intElevSegments != nullptr) {
            const auto& segments = os.AddList<GS::ObjectState> ("segments");
            const GSSize n = BMGetPtrSize (reinterpret_cast<GSConstPtr> (memo.intElevSegments)) / sizeof (API_SectionSegment);
            for (GSSize ii = 0; ii < n; ++ii) {
                GS::ObjectState segmentState = ToObjectState (memo.intElevSegments[ii], SectionSegmentFields ());
                const API_SectionSegment& seg = memo.intElevSegments[ii];
                GS::ObjectState segMarkers;
                if (seg.begMarkerId != APINULLGuid) segMarkers.Add ("begin", MarkerObjectState (seg.begMarkerId));
                if (seg.midMarkerId != APINULLGuid) segMarkers.Add ("middle", MarkerObjectState (seg.midMarkerId));
                if (seg.endMarkerId != APINULLGuid) segMarkers.Add ("end", MarkerObjectState (seg.endMarkerId));
                segmentState.Add ("markers", segMarkers);
                segments (segmentState);
            }
        }

        list (os);
    }

    return response;
}

// =============================================================================================
// ModifyCutPlanes
// =============================================================================================

ModifyCutPlanesCommand::ModifyCutPlanesCommand () : CommandBase (CommonSchema::Used) {}

GS::String ModifyCutPlanesCommand::GetName () const { return "ModifyCutPlanes"; }

GS::Optional<GS::UniString> ModifyCutPlanesCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"cutPlanes\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{"
        "\"elementId\":{\"$ref\":\"#/ElementId\"},"
        "\"settings\":{\"description\":\"Any of the section/elevation settings (GetCutPlaneDetails settings). For interior elevations the interior elevation fields; settings.segment goes to the segment(s) chosen by segmentIndex.\",\"type\":\"object\"},"
        "\"segmentIndex\":{\"type\":\"integer\",\"description\":\"Interior elevations: the segment settings.segment changes (from 0). Missing = all segments.\"},"
        "\"marker\":" + MarkerChangeSchema () + ","
        "\"storyLevelMarker\":" + MarkerChangeSchema () + ","
        "\"commonMarker\":" + MarkerChangeSchema () +
        "},\"additionalProperties\":false,\"required\":[\"elementId\"]}}},\"additionalProperties\":false,\"required\":[\"cutPlanes\"]}";
}

GS::Optional<GS::UniString> ModifyCutPlanesCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "results": {
                "type": "array",
                "description": "Per item: elementId (Archicad may give the element a new guid when its markers change), notApplied (fields that did not read back as written), or error.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": [ "results" ]
    })";
}

namespace {

// Builds the marker sub elements of a cut plane change: every marker the element has goes back to
// ChangeExt (unchanged ones as they are), so a change of one never drops the others.
GSErrCode PrepareCutPlaneMarkers (const API_Element& element, API_ElemTypeID typeId, GS::Array<API_SubElement>& subs, GS::UniString& err)
{
    const API_SectionSegment& segment = SegmentOf (element, typeId);

    auto addMarker = [&] (const API_Guid& markerGuid, UInt64 subType) -> GSErrCode {
        if (markerGuid == APINULLGuid) {
            return NoError;
        }
        API_SubElement sub = {};
        sub.subType = static_cast<API_SubElementType> (subType);
        const GSErrCode readErr = ReadMarkerObject (markerGuid, sub.subElem, sub.memo);
        if (readErr != NoError) {
            err = "Failed to read a marker object of the element.";
            ACAPI_DisposeElemMemoHdls (&sub.memo);
            return readErr;
        }
        ACAPI_ELEMENT_MASK_SETFULL (sub.mask);
        subs.Push (sub);
        return NoError;
    };

    GSErrCode result = NoError;
    if (typeId == API_InteriorElevationID) {
        result = addMarker (element.interiorElevation.markerGuid, APISubElement_CommonMarker);
        if (result == NoError && element.interiorElevation.nSegments > 0) {
            // The segment markers of an interior elevation share one definition: the first one found.
        }
    } else {
        const API_Guid main = segment.midMarkerId != APINULLGuid ? segment.midMarkerId : (segment.begMarkerId != APINULLGuid ? segment.begMarkerId : segment.endMarkerId);
        result = addMarker (main, APISubElement_MainMarker);
    }
    if (result == NoError) {
        result = addMarker (segment.shSymbolId, APISubElement_SHMarker);
    }
    return result;
}

API_SubElement* FindSub (GS::Array<API_SubElement>& subs, UInt64 subType)
{
    for (API_SubElement& sub : subs) {
        if (static_cast<UInt64> (sub.subType) == subType) {
            return &sub;
        }
    }
    return nullptr;
}

// Interior elevation segment markers: the main marker comes from the first segment that has one.
GSErrCode AddInteriorElevationMainMarker (const API_ElementMemo& memo, GS::Array<API_SubElement>& subs, GS::UniString& err)
{
    if (memo.intElevSegments == nullptr) {
        return NoError;
    }
    const GSSize n = BMGetPtrSize (reinterpret_cast<GSConstPtr> (memo.intElevSegments)) / sizeof (API_SectionSegment);
    for (GSSize ii = 0; ii < n; ++ii) {
        const API_SectionSegment& seg = memo.intElevSegments[ii];
        const API_Guid markerGuid = seg.midMarkerId != APINULLGuid ? seg.midMarkerId : (seg.begMarkerId != APINULLGuid ? seg.begMarkerId : seg.endMarkerId);
        if (markerGuid == APINULLGuid) {
            continue;
        }
        API_SubElement sub = {};
        sub.subType = APISubElement_MainMarker;
        const GSErrCode readErr = ReadMarkerObject (markerGuid, sub.subElem, sub.memo);
        if (readErr != NoError) {
            err = "Failed to read a segment marker of the interior elevation.";
            ACAPI_DisposeElemMemoHdls (&sub.memo);
            return readErr;
        }
        ACAPI_ELEMENT_MASK_SETFULL (sub.mask);
        subs.Push (sub);
        return NoError;
    }
    return NoError;
}

void DisposeSubs (GS::Array<API_SubElement>& subs)
{
    for (API_SubElement& sub : subs) {
        ACAPI_DisposeElemMemoHdls (&sub.memo);
    }
    subs.Clear ();
}

} // namespace

GS::ObjectState ModifyCutPlanesCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    parameters.Get ("cutPlanes", items);

    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("results");

    ACAPI_CallUndoableCommand ("Modify Sections/Elevations", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : items) {
            const API_Guid guid = GetGuidFromElementsArrayItem (item);
            API_Element element = {};
            element.header.guid = guid;
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results (CreateErrorResponse (err, "Element not found."));
                continue;
            }
            const API_ElemTypeID typeId = GetElemTypeId (element.header);
            if (!IsCutPlaneType (typeId)) {
                results (CreateErrorResponse (APIERR_BADELEMENTTYPE, "The element is not a section, elevation or interior elevation."));
                continue;
            }

            API_ElementMemo memo = {};
            GS::Array<API_SubElement> subs;
            const GS::OnExit cleanup ([&] () {
                ACAPI_DisposeElemMemoHdls (&memo);
                DisposeSubs (subs);
            });
            ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_All);

            GS::UniString errMessage;
            Int32 segmentIndex = -1;
            item.Get ("segmentIndex", segmentIndex);
            UInt64 memoMask = 0;

            const GS::ObjectState* settings = item.Get ("settings");
            if (settings != nullptr) {
                if (typeId == API_InteriorElevationID) {
                    const GSSize nSeg = memo.intElevSegments != nullptr ? BMGetPtrSize (reinterpret_cast<GSConstPtr> (memo.intElevSegments)) / sizeof (API_SectionSegment) : 0;
                    if (segmentIndex >= static_cast<Int32> (nSeg)) {
                        results (CreateErrorResponse (APIERR_BADINDEX, "segmentIndex is out of range."));
                        continue;
                    }
                    if (segmentIndex >= 0) {
                        element.interiorElevation.segment = memo.intElevSegments[segmentIndex];
                    } else if (nSeg > 0) {
                        element.interiorElevation.segment = memo.intElevSegments[0];
                    }
                }
                if (!CutPlaneSettingsFromObjectState (element, typeId, *settings, errMessage)) {
                    results (CreateErrorResponse (APIERR_BADPARS, errMessage));
                    continue;
                }
                if (typeId == API_InteriorElevationID && settings->Contains ("segment") && memo.intElevSegments != nullptr) {
                    const GSSize nSeg = BMGetPtrSize (reinterpret_cast<GSConstPtr> (memo.intElevSegments)) / sizeof (API_SectionSegment);
                    const GS::ObjectState* segmentChange = settings->Get ("segment");
                    for (GSSize ii = 0; ii < nSeg; ++ii) {
                        if (segmentIndex >= 0 && ii != segmentIndex) {
                            continue;
                        }
                        if (!FromObjectState (memo.intElevSegments[ii], *segmentChange, SectionSegmentFields (), errMessage)) {
                            break;
                        }
                    }
                    if (!errMessage.IsEmpty ()) {
                        results (CreateErrorResponse (APIERR_BADPARS, errMessage));
                        continue;
                    }
                    memoMask = static_cast<UInt64> (ACAPI_ELEMENT_CHANGEEXT_ALLSEGMENTS);
                }
            }

            err = PrepareCutPlaneMarkers (element, typeId, subs, errMessage);
            if (err == NoError && typeId == API_InteriorElevationID) {
                err = AddInteriorElevationMainMarker (memo, subs, errMessage);
            }
            if (err != NoError) {
                results (CreateErrorResponse (err, errMessage));
                continue;
            }

            const struct { const char* key; UInt64 subType; } markerChanges[] = {
                { "marker", APISubElement_MainMarker },
                { "storyLevelMarker", APISubElement_SHMarker },
                { "commonMarker", APISubElement_CommonMarker },
            };
            for (const auto& mc : markerChanges) {
                const GS::ObjectState* change = item.Get (mc.key);
                if (change == nullptr || err != NoError) {
                    continue;
                }
                API_SubElement* sub = FindSub (subs, mc.subType);
                if (sub == nullptr) {
                    err = APIERR_GENERAL;
                    errMessage = GS::UniString::Printf ("The element has no %s to change.", mc.key);
                    break;
                }
                err = ApplyMarkerChange (*change, guid, *sub, errMessage);
            }
            if (err != NoError) {
                results (CreateErrorResponse (err, errMessage));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_SETFULL (mask);
            err = ACAPI_Element_ChangeExt (&element, &mask, &memo, memoMask, static_cast<UInt32> (subs.GetSize ()), subs.IsEmpty () ? nullptr : subs.GetContent (), true, segmentIndex >= 0 ? segmentIndex : 0);
            if (err != NoError) {
                results (CreateErrorResponse (err, "Archicad refused the change (ACAPI_Element_ChangeExt)."));
                continue;
            }

            const API_Guid newGuid = element.header.guid != APINULLGuid ? element.header.guid : guid;
            GS::ObjectState result;
            result.Add ("elementId", CreateGuidObjectState (newGuid));

            // Read back what Archicad kept.
            GS::Array<GS::UniString> notApplied;
            API_Element after = {};
            after.header.guid = newGuid;
            if (settings != nullptr && ACAPI_Element_Get (&after) == NoError) {
                GS::ObjectState requested = *settings;
                if (typeId == API_InteriorElevationID && requested.Contains ("segment")) {
                    // Segment values are checked per segment below.
                    const GS::ObjectState withoutSegment = WithoutField (requested, "segment");
                    CollectNotApplied (withoutSegment, CutPlaneSettingsToObjectState (after, typeId), "", notApplied);
                    API_ElementMemo afterMemo = {};
                    if (ACAPI_Element_GetMemo (newGuid, &afterMemo, APIMemoMask_All) == NoError && afterMemo.intElevSegments != nullptr) {
                        const GSSize nSeg = BMGetPtrSize (reinterpret_cast<GSConstPtr> (afterMemo.intElevSegments)) / sizeof (API_SectionSegment);
                        for (GSSize ii = 0; ii < nSeg; ++ii) {
                            if (segmentIndex >= 0 && ii != segmentIndex) {
                                continue;
                            }
                            CollectNotApplied (*requested.Get ("segment"), ToObjectState (afterMemo.intElevSegments[ii], SectionSegmentFields ()), GS::UniString::Printf ("segments[%d]", (int) ii), notApplied);
                        }
                    }
                    ACAPI_DisposeElemMemoHdls (&afterMemo);
                } else {
                    CollectNotApplied (requested, CutPlaneSettingsToObjectState (after, typeId), "", notApplied);
                    if (notApplied.Contains ("segment.referenceId") || notApplied.Contains ("segment.name")) {
                        result.Add ("hint", "Archicad 29 keeps the reference ID and the name of an existing section/elevation (neither ChangeExt nor the navigator item change them). Give them at creation: CreateSections referenceId/name, or SetCutPlaneDefaults segment.referenceId/name before creating.");
                    }
                }
            }
            results (WithNotApplied (result, notApplied));
        }
        return NoError;
    });

    return response;
}

// =============================================================================================
// Get/SetCutPlaneDefaults
// =============================================================================================

namespace {

GSErrCode GetCutPlaneDefaultsWithMarkers (API_ElemTypeID typeId, API_Element& element, API_ElementMemo& memo, GS::Array<API_SubElement>& subs)
{
    element = {};
    memo = {};
    SetElemType (element, typeId);
    subs.Clear ();
    API_SubElement main = {};
    main.subType = APISubElement_MainMarker;
    subs.Push (main);
    API_SubElement sh = {};
    sh.subType = APISubElement_SHMarker;
    subs.Push (sh);
    if (typeId == API_InteriorElevationID) {
        API_SubElement common = {};
        common.subType = APISubElement_CommonMarker;
        subs.Push (common);
    }
    return ACAPI_Element_GetDefaultsExt (&element, &memo, static_cast<UInt32> (subs.GetSize ()), subs.GetContent ());
}

const char* SubKey (UInt64 subType)
{
    switch (subType) {
        case APISubElement_MainMarker:   return "marker";
        case APISubElement_SHMarker:     return "storyLevelMarker";
        case APISubElement_CommonMarker: return "commonMarker";
        default:                         return "subElement";
    }
}

} // namespace

GetCutPlaneDefaultsCommand::GetCutPlaneDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetCutPlaneDefaultsCommand::GetName () const { return "GetCutPlaneDefaults"; }

GS::Optional<GS::UniString> GetCutPlaneDefaultsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{" + CutPlaneTypeSchema () + "},\"additionalProperties\":false,\"required\":[\"type\"]}";
}

GS::Optional<GS::UniString> GetCutPlaneDefaultsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "settings (as GetCutPlaneDetails) and the default marker, storyLevelMarker (and commonMarker) with libPart and parameters." })";
}

GS::ObjectState GetCutPlaneDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::UniString typeName;
    parameters.Get ("type", typeName);
    API_ElemTypeID typeId = API_ZombieElemID;
    if (!CutPlaneTypeFromName (typeName, typeId)) {
        return CreateErrorResponse (APIERR_BADPARS, "type must be Section, Elevation or InteriorElevation.");
    }

    API_Element element = {};
    API_ElementMemo memo = {};
    GS::Array<API_SubElement> subs;
    const GS::OnExit cleanup ([&] () {
        ACAPI_DisposeElemMemoHdls (&memo);
        DisposeSubs (subs);
    });
    const GSErrCode err = GetCutPlaneDefaultsWithMarkers (typeId, element, memo, subs);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the defaults.");
    }

    GS::ObjectState response;
    response.Add ("type", typeName);
    response.Add ("settings", CutPlaneSettingsToObjectState (element, typeId));
    for (const API_SubElement& sub : subs) {
        response.Add (SubKey (static_cast<UInt64> (sub.subType)), MarkerSubElementState (sub));
    }
    return response;
}

SetCutPlaneDefaultsCommand::SetCutPlaneDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String SetCutPlaneDefaultsCommand::GetName () const { return "SetCutPlaneDefaults"; }

GS::Optional<GS::UniString> SetCutPlaneDefaultsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{" + CutPlaneTypeSchema () + ","
        "\"settings\":{\"type\":\"object\",\"description\":\"Any of the settings (as GetCutPlaneDefaults).\"},"
        "\"marker\":" + MarkerChangeSchema () + ","
        "\"storyLevelMarker\":" + MarkerChangeSchema () + ","
        "\"commonMarker\":" + MarkerChangeSchema () +
        "},\"additionalProperties\":false,\"required\":[\"type\"]}";
}

GS::Optional<GS::UniString> SetCutPlaneDefaultsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "success, or error; notApplied lists fields that did not read back as written." })";
}

GS::ObjectState SetCutPlaneDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::UniString typeName;
    parameters.Get ("type", typeName);
    API_ElemTypeID typeId = API_ZombieElemID;
    if (!CutPlaneTypeFromName (typeName, typeId)) {
        return CreateErrorResponse (APIERR_BADPARS, "type must be Section, Elevation or InteriorElevation.");
    }

    API_Element element = {};
    API_ElementMemo memo = {};
    GS::Array<API_SubElement> subs;
    const GS::OnExit cleanup ([&] () {
        ACAPI_DisposeElemMemoHdls (&memo);
        DisposeSubs (subs);
    });
    GSErrCode err = GetCutPlaneDefaultsWithMarkers (typeId, element, memo, subs);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the defaults.");
    }

    GS::UniString errMessage;
    const GS::ObjectState* settings = parameters.Get ("settings");
    if (settings != nullptr && !CutPlaneSettingsFromObjectState (element, typeId, *settings, errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    for (API_SubElement& sub : subs) {
        ACAPI_ELEMENT_MASK_SETFULL (sub.mask);
        const GS::ObjectState* change = parameters.Get (SubKey (static_cast<UInt64> (sub.subType)));
        if (change != nullptr) {
            err = ApplyMarkerChange (*change, APINULLGuid, sub, errMessage);
            if (err != NoError) {
                return CreateErrorResponse (err, errMessage);
            }
        }
    }

    API_Element mask = {};
    ACAPI_ELEMENT_MASK_SETFULL (mask);
    err = ACAPI_Element_ChangeDefaultsExt (&element, &memo, &mask, static_cast<UInt32> (subs.GetSize ()), subs.GetContent ());
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the defaults (ACAPI_Element_ChangeDefaultsExt).");
    }

    GS::Array<GS::UniString> notApplied;
    if (settings != nullptr) {
        API_Element after = {};
        API_ElementMemo afterMemo = {};
        GS::Array<API_SubElement> afterSubs;
        if (GetCutPlaneDefaultsWithMarkers (typeId, after, afterMemo, afterSubs) == NoError) {
            CollectNotApplied (*settings, CutPlaneSettingsToObjectState (after, typeId), "", notApplied);
        }
        ACAPI_DisposeElemMemoHdls (&afterMemo);
        DisposeSubs (afterSubs);
    }
    return WithNotApplied (GS::ObjectState ("success", true), notApplied);
}

// The reference ID and the name of a section/elevation view live on its Project Map navigator item
// (uiId + customUiId, uName + customName): Archicad 29 keeps API_SectionSegment.cutPlIdStr in step
// with it and ignores a cutPlIdStr written through ACAPI_Element_ChangeExt (checked live).
GS::Optional<GSErrCode> SetViewNavigatorIdAndName (const API_DatabaseUnId& databaseUnId, API_ElemTypeID typeId, const GS::UniString* newId, const GS::UniString* newName, GS::UniString& errMessage)
{
    API_NavigatorItem filterItem = {};
    filterItem.mapId = API_ProjectMap;
    filterItem.itemType = typeId == API_ElevationID ? API_ElevationNavItem : (typeId == API_InteriorElevationID ? API_InteriorElevationNavItem : API_SectionNavItem);
    filterItem.db.databaseUnId = databaseUnId;
    GS::Array<API_NavigatorItem> results;
    if (ACAPI_Navigator_SearchNavigatorItem (&filterItem, &results) != NoError) {
        return {};
    }
    for (API_NavigatorItem& item : results) {
        if (item.db.databaseUnId != databaseUnId) {
            continue;
        }
        if (newId != nullptr) {
            CHTruncate (newId->ToCStr (CC_UTF8).Get (), item.uiId, GS::ArraySize (item.uiId));
            item.customUiId = true;
        }
        if (newName != nullptr) {
            GS::ucsncpy (item.uName, newName->ToUStr ().Get (), API_UniLongNameLen);
            item.uName[API_UniLongNameLen - 1] = 0;
            item.customName = true;
        }
        GSErrCode err = ACAPI_Navigator_ChangeNavigatorItem (&item);
        if (err != NoError) {
            errMessage = "Archicad refused the navigator item change.";
            return err;
        }
        API_NavigatorItem after = {};
        ACAPI_Navigator_GetNavigatorItem (&item.guid, &after);
        if ((newId != nullptr && GS::UniString (after.uiId, CC_UTF8) != *newId) || (newName != nullptr && GS::UniString (after.uName) != *newName)) {
            errMessage = "Archicad did not keep the new ID / name of the view.";
            return APIERR_REFUSEDPAR;
        }
        return NoError;
    }
    return {};
}

// =============================================================================================
// Dimension preferences
// =============================================================================================

namespace {

GS::Array<GS::ObjectState> ListDimensionStandards (GS::HashTable<GS::UniString, short>* indexByName = nullptr, GS::HashTable<short, API_DimensionPrefs>* prefsByIndex = nullptr)
{
    GS::Array<GS::ObjectState> standards;
    UInt32 count = 0;
    ACAPI_Navigator_DimStand_GetNum (count);
    for (UInt32 ii = 1; ii <= count; ++ii) {
        GS::UniString name;
        API_DimensionStandardsType dimStand = {};
        dimStand.head.index = static_cast<Int32> (ii);
        dimStand.head.uniStringNamePtr = &name;
        if (ACAPI_Navigator_DimStand_Get (dimStand) != NoError) {
            continue;
        }
        GS::ObjectState os;
        os.Add ("index", dimStand.head.index);
        os.Add ("name", name);
        os.Add ("guid", APIGuidToString (dimStand.head.guid));
        os.Add ("settings", ToObjectState (dimStand.dim, DimensionPrefsFields ()));
        standards.Push (os);
        if (indexByName != nullptr) {
            indexByName->Put (name, static_cast<short> (dimStand.head.index));
        }
        if (prefsByIndex != nullptr) {
            prefsByIndex->Put (static_cast<short> (dimStand.head.index), dimStand.dim);
        }
    }
    return standards;
}


} // namespace

GetDimensionPreferencesCommand::GetDimensionPreferencesCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetDimensionPreferencesCommand::GetName () const { return "GetDimensionPreferences"; }

GS::Optional<GS::UniString> GetDimensionPreferencesCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> GetDimensionPreferencesCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"current\":" + ObjectSchema (DimensionPrefsFields (), false) +
        ",\"standards\":{\"type\":\"array\",\"description\":\"The dimension standards of the project (Options > Project Preferences > Dimensions).\",\"items\":{\"type\":\"object\"}}},\"additionalProperties\":false,\"required\":[\"current\",\"standards\"]}";
}

GS::ObjectState GetDimensionPreferencesCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    API_DimensionPrefs prefs = {};
    const GSErrCode err = ACAPI_ProjectSetting_GetPreferences (&prefs, APIPrefs_DimensionsID);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the dimension preferences.");
    }
    GS::ObjectState response;
    response.Add ("current", ToObjectState (prefs, DimensionPrefsFields ()));
    const auto& list = response.AddList<GS::ObjectState> ("standards");
    for (const GS::ObjectState& os : ListDimensionStandards ()) {
        list (os);
    }
    return response;
}

SetDimensionPreferencesCommand::SetDimensionPreferencesCommand () : CommandBase (CommonSchema::Used) {}

GS::String SetDimensionPreferencesCommand::GetName () const { return "SetDimensionPreferences"; }

GS::Optional<GS::UniString> SetDimensionPreferencesCommand::GetInputParametersSchema () const
{
    GS::UniString body = ObjectSchemaBody (DimensionPrefsFields (), true);
    body.ReplaceFirst ("\"properties\":{", "\"properties\":{\"standardName\":{\"type\":\"string\",\"description\":\"Select the dimension standard by name (its values are loaded first, then the given fields applied).\"},");
    return "{" + body + "}";
}

GS::Optional<GS::UniString> SetDimensionPreferencesCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "current (as GetDimensionPreferences), notApplied when a field did not read back as written." })";
}

GS::ObjectState SetDimensionPreferencesCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    API_DimensionPrefs prefs = {};
    GSErrCode err = ACAPI_ProjectSetting_GetPreferences (&prefs, APIPrefs_DimensionsID);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the dimension preferences.");
    }

    GS::HashTable<GS::UniString, short> indexByName;
    GS::HashTable<short, API_DimensionPrefs> prefsByIndex;
    ListDimensionStandards (&indexByName, &prefsByIndex);

    GS::ObjectState requested = parameters;
    GS::UniString standardName;
    if (parameters.Get ("standardName", standardName)) {
        if (!indexByName.ContainsKey (standardName)) {
            return CreateErrorResponse (APIERR_BADNAME, "No dimension standard with this name.");
        }
        const short index = indexByName[standardName];
        prefs = prefsByIndex[index];
        prefs.index = index;
        requested = WithoutField (parameters, "standardName");
    } else {
        double indexValue = 0.0;
        if (GetNumber (parameters, "standardIndex", indexValue)) {
            const short index = static_cast<short> (indexValue);
            if (!prefsByIndex.ContainsKey (index)) {
                return CreateErrorResponse (APIERR_BADINDEX, "No dimension standard with this index.");
            }
            if (index != prefs.index) {
                prefs = prefsByIndex[index];
                prefs.index = index;
            }
        }
    }

    GS::UniString errMessage;
    if (!FromObjectState (prefs, requested, DimensionPrefsFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }

    err = ACAPI_CallUndoableCommand ("Set Dimension Preferences", [&] () -> GSErrCode {
        return ACAPI_ProjectSetting_SetPreferences (&prefs, APIPrefs_DimensionsID);
    });
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the dimension preferences (ACAPI_ProjectSetting_SetPreferences).");
    }

    API_DimensionPrefs after = {};
    ACAPI_ProjectSetting_GetPreferences (&after, APIPrefs_DimensionsID);
    const GS::ObjectState current = ToObjectState (after, DimensionPrefsFields ());
    GS::Array<GS::UniString> notApplied;
    CollectNotApplied (requested, current, "", notApplied);
    return WithNotApplied (GS::ObjectState ("current", current), notApplied);
}

// =============================================================================================
// Dimension elements
// =============================================================================================

namespace {

GS::ObjectState DimensionToObjectState (const API_Element& element, const API_ElementMemo& memo)
{
    GS::ObjectState os;
    os.Add ("settings", ToObjectState (element.dimension, DimensionFields ()));
    const auto& list = os.AddList<GS::ObjectState> ("dimElems");
    if (memo.dimElems != nullptr) {
        const GSSize n = BMGetHandleSize (reinterpret_cast<GSHandle> (memo.dimElems)) / sizeof (API_DimElem);
        for (GSSize ii = 0; ii < n; ++ii) {
            GS::ObjectState elemState = ToObjectState ((*memo.dimElems)[ii], DimElemFields ());
            elemState.Add ("index", static_cast<Int32> (ii));
            list (elemState);
        }
    }
    return os;
}

GS::UniString DimensionChangeSchemaBody ()
{
    return "\"settings\":{\"description\":\"Any of the dimension settings.\"," + ObjectSchemaBody (DimensionFields (), true) + "},"
        "\"allDimElems\":{\"description\":\"Applied to every witness point (e.g. witnessForm Large + witnessValue for fixed length witness lines).\"," + ObjectSchemaBody (DimElemFields (), true) + "},"
        "\"dimElems\":{\"type\":\"array\",\"description\":\"Per witness point changes, by index (GetDimensionDetails dimElems).\",\"items\":{\"type\":\"object\",\"properties\":{\"index\":{\"type\":\"integer\"},\"changes\":{" + ObjectSchemaBody (DimElemFields (), true) + "}},\"additionalProperties\":false,\"required\":[\"index\",\"changes\"]}}";
}

} // namespace

GetDimensionDetailsCommand::GetDimensionDetailsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetDimensionDetailsCommand::GetName () const { return "GetDimensionDetails"; }

GS::Optional<GS::UniString> GetDimensionDetailsCommand::GetInputParametersSchema () const { return ElementsInputSchema (); }

GS::Optional<GS::UniString> GetDimensionDetailsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"dimensions\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"elementId\":{\"$ref\":\"#/ElementId\"},\"settings\":" + ObjectSchema (DimensionFields (), false) +
        ",\"dimElems\":{\"type\":\"array\",\"items\":" + ObjectSchema (DimElemFields (), false) + "}}}}},\"additionalProperties\":false,\"required\":[\"dimensions\"]}";
}

GS::ObjectState GetDimensionDetailsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    GS::ObjectState response;
    const auto& list = response.AddList<GS::ObjectState> ("dimensions");
    for (const GS::ObjectState& item : elements) {
        const API_Guid guid = GetGuidFromElementsArrayItem (item);
        API_Element element = {};
        element.header.guid = guid;
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError || GetElemTypeId (element.header) != API_DimensionID) {
            list (CreateErrorResponse (err != NoError ? err : APIERR_BADELEMENTTYPE, "Not a linear dimension element of the current view."));
            continue;
        }
        API_ElementMemo memo = {};
        const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
        ACAPI_Element_GetMemo (guid, &memo);
        GS::ObjectState os = DimensionToObjectState (element, memo);
        os.Add ("elementId", CreateGuidObjectState (guid));
        list (os);
    }
    return response;
}

ModifyDimensionsCommand::ModifyDimensionsCommand () : CommandBase (CommonSchema::Used) {}

GS::String ModifyDimensionsCommand::GetName () const { return "ModifyDimensions"; }

GS::Optional<GS::UniString> ModifyDimensionsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"dimensions\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"elementId\":{\"$ref\":\"#/ElementId\"}," + DimensionChangeSchemaBody () +
        "},\"additionalProperties\":false,\"required\":[\"elementId\"]}}},\"additionalProperties\":false,\"required\":[\"dimensions\"]}";
}

GS::Optional<GS::UniString> ModifyDimensionsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "properties": { "results": { "type": "array", "items": { "type": "object" } } }, "additionalProperties": false, "required": [ "results" ] })";
}

GS::ObjectState ModifyDimensionsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    parameters.Get ("dimensions", items);
    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("results");

    ACAPI_CallUndoableCommand ("Modify Dimensions", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : items) {
            const API_Guid guid = GetGuidFromElementsArrayItem (item);
            API_Element element = {};
            element.header.guid = guid;
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError || GetElemTypeId (element.header) != API_DimensionID) {
                results (CreateErrorResponse (err != NoError ? err : APIERR_BADELEMENTTYPE, "Not a linear dimension element of the current view."));
                continue;
            }
            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
            ACAPI_Element_GetMemo (guid, &memo);

            GS::UniString errMessage;
            const GS::ObjectState* settings = item.Get ("settings");
            if (settings != nullptr && !FromObjectState (element.dimension, *settings, DimensionFields (), errMessage)) {
                results (CreateErrorResponse (APIERR_BADPARS, errMessage));
                continue;
            }

            bool memoChanged = false;
            const GSSize nElems = memo.dimElems != nullptr ? BMGetHandleSize (reinterpret_cast<GSHandle> (memo.dimElems)) / sizeof (API_DimElem) : 0;
            const GS::ObjectState* allDimElems = item.Get ("allDimElems");
            if (allDimElems != nullptr) {
                for (GSSize ii = 0; ii < nElems && errMessage.IsEmpty (); ++ii) {
                    FromObjectState ((*memo.dimElems)[ii], *allDimElems, DimElemFields (), errMessage);
                }
                memoChanged = true;
            }
            GS::Array<GS::ObjectState> dimElemChanges;
            if (item.Get ("dimElems", dimElemChanges)) {
                for (const GS::ObjectState& change : dimElemChanges) {
                    Int32 index = -1;
                    change.Get ("index", index);
                    const GS::ObjectState* changes = change.Get ("changes");
                    if (index < 0 || index >= static_cast<Int32> (nElems) || changes == nullptr) {
                        errMessage = "dimElems: index out of range or changes missing.";
                        break;
                    }
                    if (!FromObjectState ((*memo.dimElems)[index], *changes, DimElemFields (), errMessage)) {
                        break;
                    }
                }
                memoChanged = true;
            }
            if (!errMessage.IsEmpty ()) {
                results (CreateErrorResponse (APIERR_BADPARS, errMessage));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_SETFULL (mask);
            err = ACAPI_Element_Change (&element, &mask, memoChanged ? &memo : nullptr, memoChanged ? APIMemoMask_All : 0, true);
            if (err != NoError) {
                results (CreateErrorResponse (err, "Archicad refused the change (ACAPI_Element_Change)."));
                continue;
            }

            const API_Guid newGuid = element.header.guid != APINULLGuid ? element.header.guid : guid;
            GS::Array<GS::UniString> notApplied;
            API_Element after = {};
            after.header.guid = newGuid;
            if (ACAPI_Element_Get (&after) == NoError) {
                API_ElementMemo afterMemo = {};
                ACAPI_Element_GetMemo (newGuid, &afterMemo);
                const GS::ObjectState actual = DimensionToObjectState (after, afterMemo);
                if (settings != nullptr) {
                    CollectNotApplied (*settings, *actual.Get ("settings"), "settings", notApplied);
                }
                GS::Array<GS::ObjectState> actualElems;
                actual.Get ("dimElems", actualElems);
                if (allDimElems != nullptr) {
                    for (UIndex ii = 0; ii < actualElems.GetSize (); ++ii) {
                        CollectNotApplied (*allDimElems, actualElems[ii], GS::UniString::Printf ("dimElems[%d]", (int) ii), notApplied);
                    }
                }
                for (const GS::ObjectState& change : dimElemChanges) {
                    Int32 index = -1;
                    change.Get ("index", index);
                    if (index >= 0 && index < static_cast<Int32> (actualElems.GetSize ())) {
                        CollectNotApplied (*change.Get ("changes"), actualElems[index], GS::UniString::Printf ("dimElems[%d]", (int) index), notApplied);
                    }
                }
                ACAPI_DisposeElemMemoHdls (&afterMemo);
            }
            results (WithNotApplied (GS::ObjectState ("elementId", CreateGuidObjectState (newGuid)), notApplied));
        }
        return NoError;
    });
    return response;
}

GetDimensionDefaultsCommand::GetDimensionDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetDimensionDefaultsCommand::GetName () const { return "GetDimensionDefaults"; }

GS::Optional<GS::UniString> GetDimensionDefaultsCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> GetDimensionDefaultsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"settings\":" + ObjectSchema (DimensionFields (), false) + "},\"additionalProperties\":false,\"required\":[\"settings\"]}";
}

GS::ObjectState GetDimensionDefaultsCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    API_Element element = {};
    SetElemType (element, API_DimensionID);
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the dimension defaults.");
    }
    return GS::ObjectState ("settings", ToObjectState (element.dimension, DimensionFields ()));
}

SetDimensionDefaultsCommand::SetDimensionDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String SetDimensionDefaultsCommand::GetName () const { return "SetDimensionDefaults"; }

GS::Optional<GS::UniString> SetDimensionDefaultsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"settings\":" + ObjectSchema (DimensionFields (), true) + "},\"additionalProperties\":false,\"required\":[\"settings\"]}";
}

GS::Optional<GS::UniString> SetDimensionDefaultsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "settings after the change, notApplied when a field did not read back as written." })";
}

GS::ObjectState SetDimensionDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    API_Element element = {};
    SetElemType (element, API_DimensionID);
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
    GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the dimension defaults.");
    }
    const GS::ObjectState* settings = parameters.Get ("settings");
    GS::UniString errMessage;
    if (settings == nullptr || !FromObjectState (element.dimension, *settings, DimensionFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_SETFULL (mask);
    err = ACAPI_Element_ChangeDefaults (&element, &memo, &mask);
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the dimension defaults.");
    }
    API_Element after = {};
    SetElemType (after, API_DimensionID);
    API_ElementMemo afterMemo = {};
    ACAPI_Element_GetDefaults (&after, &afterMemo);
    ACAPI_DisposeElemMemoHdls (&afterMemo);
    const GS::ObjectState actual = ToObjectState (after.dimension, DimensionFields ());
    GS::Array<GS::UniString> notApplied;
    CollectNotApplied (*settings, actual, "", notApplied);
    return WithNotApplied (GS::ObjectState ("settings", actual), notApplied);
}

// =============================================================================================
// Model view options
// =============================================================================================

namespace {

void AddGdlOptions (GS::ObjectState& os, const API_GDLModelViewOptions* gdlOptions)
{
    const auto& list = os.AddList<GS::ObjectState> ("gdlOptions");
    if (gdlOptions == nullptr) {
        return;
    }
    const GSSize n = BMGetPtrSize (reinterpret_cast<GSConstPtr> (gdlOptions)) / sizeof (API_GDLModelViewOptions);
    for (GSSize ii = 0; ii < n; ++ii) {
        const API_GDLModelViewOptions& opt = gdlOptions[ii];
        GS::ObjectState optState;
        optState.Add ("name", GS::UniString (opt.name));
        optState.Add ("guid", APIGuidToString (opt.guid));
        if (opt.supersetGuid != APINULLGuid) {
            optState.Add ("supersetGuid", APIGuidToString (opt.supersetGuid));
        }
        AddLibPartParametersToObjectState (optState, 0, opt.params);
        list (optState);
    }
}

GSErrCode ApplyGdlOptionChanges (const GS::Array<GS::ObjectState>& changes, API_GDLModelViewOptions* gdlOptions, GS::UniString& err)
{
    const GSSize n = gdlOptions != nullptr ? BMGetPtrSize (reinterpret_cast<GSConstPtr> (gdlOptions)) / sizeof (API_GDLModelViewOptions) : 0;
    for (const GS::ObjectState& change : changes) {
        GS::UniString name;
        GS::UniString guidText;
        change.Get ("name", name);
        change.Get ("guid", guidText);
        API_GDLModelViewOptions* target = nullptr;
        for (GSSize ii = 0; ii < n; ++ii) {
            if ((!guidText.IsEmpty () && APIGuidFromString (guidText.ToCStr ().Get ()) == gdlOptions[ii].guid) ||
                (guidText.IsEmpty () && GS::UniString (gdlOptions[ii].name) == name)) {
                target = &gdlOptions[ii];
                break;
            }
        }
        if (target == nullptr) {
            err = GS::UniString::Printf ("No GDL model view option '%T'.", (guidText.IsEmpty () ? name : guidText).ToPrintf ());
            return APIERR_BADNAME;
        }
        GS::Array<GS::ObjectState> parameters;
        change.Get ("parameters", parameters);
        for (const GS::ObjectState& parameter : parameters) {
            const GSErrCode parErr = SetLibPartParameterFromObjectState (parameter, target->guid, target->params, err);
            if (parErr != NoError) {
                return parErr;
            }
        }
    }
    return NoError;
}

GS::UniString ViewOptionsName (short index)
{
    if (index <= 0) {
        return {};
    }
    // ModelViewOptions_Get takes a position (1..GetNum) and returns the attribute index that
    // GetViewOptions / ChangeViewOptions use in head.index (Search does not fill the name).
    UInt32 count = 0;
    ACAPI_Navigator_ModelViewOptions_GetNum (count);
    for (UInt32 position = 1; position <= count; ++position) {
        GS::UniString name;
        API_ModelViewOptionsType mvo = {};
        mvo.head.index = static_cast<Int32> (position);
        mvo.head.uniStringNamePtr = &name;
        if (ACAPI_Navigator_ModelViewOptions_Get (&mvo) != NoError) {
            continue;
        }
        ACAPI_FreeGDLModelViewOptionsPtr (&mvo.modelViewOpt.gdlOptions);
        if (mvo.head.index == index) {
            return name;
        }
    }
    return {};
}

} // namespace

GetViewOptionsCommand::GetViewOptionsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetViewOptionsCommand::GetName () const { return "GetViewOptions"; }

GS::Optional<GS::UniString> GetViewOptionsCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> GetViewOptionsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"modelViewOptionsIndex\":{\"type\":\"integer\"},\"modelViewOptionsName\":{\"type\":\"string\"},"
        "\"modelViewOptions\":" + ObjectSchema (ModelViewOptionsFields (), false) + ",\"onScreenViewOptions\":" + ObjectSchema (OnScreenViewOptionsFields (), false) +
        ",\"gdlOptions\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}}},\"additionalProperties\":false}";
}

GS::ObjectState GetViewOptionsCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    API_ViewOptions viewOptions = {};
    short attrIndex = 0;
    const GSErrCode err = ACAPI_Navigator_GetViewOptions (&viewOptions, &attrIndex);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the view options of the current window.");
    }
    const GS::OnExit cleanup ([&] () { ACAPI_FreeGDLModelViewOptionsPtr (&viewOptions.modelViewOpt.gdlOptions); });
    GS::ObjectState response;
    response.Add ("modelViewOptionsIndex", static_cast<Int32> (attrIndex));
    response.Add ("modelViewOptionsName", ViewOptionsName (attrIndex));
    response.Add ("modelViewOptions", ToObjectState (viewOptions.modelViewOpt, ModelViewOptionsFields ()));
    response.Add ("onScreenViewOptions", ToObjectState (viewOptions.onScreenViewOpt, OnScreenViewOptionsFields ()));
    AddGdlOptions (response, viewOptions.modelViewOpt.gdlOptions);
    return response;
}

SetViewOptionsCommand::SetViewOptionsCommand () : CommandBase (CommonSchema::Used) {}

GS::String SetViewOptionsCommand::GetName () const { return "SetViewOptions"; }

GS::Optional<GS::UniString> SetViewOptionsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{"
        "\"modelViewOptionsIndex\":{\"type\":\"integer\",\"description\":\"Switch the current window to this model view options combination (GetModelViewOptionsDetails index) before applying the other fields.\"},"
        "\"modelViewOptionsName\":{\"type\":\"string\",\"description\":\"The same by name.\"},"
        "\"modelViewOptions\":" + ObjectSchema (ModelViewOptionsFields (), true) + ","
        "\"onScreenViewOptions\":" + ObjectSchema (OnScreenViewOptionsFields (), true) + ","
        "\"gdlOptions\":{\"type\":\"array\",\"description\":\"GDL (library part) model view options to change, by name or guid, with parameters as SetMarkerParametersOfElements.\",\"items\":{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"guid\":{\"type\":\"string\"},\"parameters\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}}},\"additionalProperties\":false}}"
        "},\"additionalProperties\":false}";
}

GS::Optional<GS::UniString> SetViewOptionsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "The view options after the change (as GetViewOptions) and notApplied." })";
}

GS::ObjectState SetViewOptionsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    short attrIndex = 0;
    bool switchCombination = false;
    double indexValue = 0.0;
    GS::UniString mvoName;
    if (GetNumber (parameters, "modelViewOptionsIndex", indexValue)) {
        attrIndex = static_cast<short> (indexValue);
        switchCombination = true;
    } else if (parameters.Get ("modelViewOptionsName", mvoName)) {
        UInt32 count = 0;
        ACAPI_Navigator_ModelViewOptions_GetNum (count);
        for (UInt32 ii = 1; ii <= count && !switchCombination; ++ii) {
            GS::UniString candidateName;
            API_ModelViewOptionsType candidate = {};
            candidate.head.index = static_cast<Int32> (ii);
            candidate.head.uniStringNamePtr = &candidateName;
            if (ACAPI_Navigator_ModelViewOptions_Get (&candidate) == NoError) {
                ACAPI_FreeGDLModelViewOptionsPtr (&candidate.modelViewOpt.gdlOptions);
                if (candidateName == mvoName) {
                    attrIndex = static_cast<short> (candidate.head.index);
                    switchCombination = true;
                }
            }
        }
        if (!switchCombination) {
            return CreateErrorResponse (APIERR_BADNAME, "No model view options combination with this name.");
        }
    }

    API_ViewOptions viewOptions = {};
    short currentIndex = 0;
    GSErrCode err = ACAPI_Navigator_GetViewOptions (&viewOptions, &currentIndex);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the view options of the current window.");
    }
    if (switchCombination) {
        API_ModelViewOptionsType mvo = {};
        UInt32 count = 0;
        ACAPI_Navigator_ModelViewOptions_GetNum (count);
        err = APIERR_BADINDEX;
        for (UInt32 position = 1; position <= count; ++position) {
            API_ModelViewOptionsType candidate = {};
            candidate.head.index = static_cast<Int32> (position);
            if (ACAPI_Navigator_ModelViewOptions_Get (&candidate) != NoError) {
                continue;
            }
            if (candidate.head.index == attrIndex) {
                mvo = candidate;
                err = NoError;
                break;
            }
            ACAPI_FreeGDLModelViewOptionsPtr (&candidate.modelViewOpt.gdlOptions);
        }
        if (err != NoError) {
            ACAPI_FreeGDLModelViewOptionsPtr (&viewOptions.modelViewOpt.gdlOptions);
            return CreateErrorResponse (err, "No model view options combination with this index.");
        }
        ACAPI_FreeGDLModelViewOptionsPtr (&viewOptions.modelViewOpt.gdlOptions);
        viewOptions.modelViewOpt = mvo.modelViewOpt;   // takes over the gdlOptions pointer
    }
    const GS::OnExit cleanup ([&] () { ACAPI_FreeGDLModelViewOptionsPtr (&viewOptions.modelViewOpt.gdlOptions); });

    GS::UniString errMessage;
    const GS::ObjectState* model = parameters.Get ("modelViewOptions");
    const GS::ObjectState* onScreen = parameters.Get ("onScreenViewOptions");
    if (model != nullptr && !FromObjectState (viewOptions.modelViewOpt, *model, ModelViewOptionsFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    if (onScreen != nullptr && !FromObjectState (viewOptions.onScreenViewOpt, *onScreen, OnScreenViewOptionsFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    GS::Array<GS::ObjectState> gdlChanges;
    if (parameters.Get ("gdlOptions", gdlChanges)) {
        err = ApplyGdlOptionChanges (gdlChanges, viewOptions.modelViewOpt.gdlOptions, errMessage);
        if (err != NoError) {
            return CreateErrorResponse (err, errMessage);
        }
    }

    err = ACAPI_Navigator_ChangeViewOptions (&viewOptions, switchCombination ? &attrIndex : nullptr);
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the view options (ACAPI_Navigator_ChangeViewOptions).");
    }

    API_ViewOptions after = {};
    short afterIndex = 0;
    ACAPI_Navigator_GetViewOptions (&after, &afterIndex);
    GS::ObjectState response;
    response.Add ("modelViewOptionsIndex", static_cast<Int32> (afterIndex));
    response.Add ("modelViewOptionsName", ViewOptionsName (afterIndex));
    const GS::ObjectState afterModel = ToObjectState (after.modelViewOpt, ModelViewOptionsFields ());
    const GS::ObjectState afterOnScreen = ToObjectState (after.onScreenViewOpt, OnScreenViewOptionsFields ());
    response.Add ("modelViewOptions", afterModel);
    response.Add ("onScreenViewOptions", afterOnScreen);
    ACAPI_FreeGDLModelViewOptionsPtr (&after.modelViewOpt.gdlOptions);

    GS::Array<GS::UniString> notApplied;
    if (model != nullptr) {
        CollectNotApplied (*model, afterModel, "modelViewOptions", notApplied);
    }
    if (onScreen != nullptr) {
        CollectNotApplied (*onScreen, afterOnScreen, "onScreenViewOptions", notApplied);
    }
    if (switchCombination && !mvoName.IsEmpty () && ViewOptionsName (afterIndex) != mvoName) {
        notApplied.Push ("modelViewOptionsName");
    } else if (switchCombination && mvoName.IsEmpty () && afterIndex != attrIndex) {
        notApplied.Push ("modelViewOptionsIndex");
    }
    return WithNotApplied (response, notApplied);
}

GetModelViewOptionsDetailsCommand::GetModelViewOptionsDetailsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetModelViewOptionsDetailsCommand::GetName () const { return "GetModelViewOptionsDetails"; }

GS::Optional<GS::UniString> GetModelViewOptionsDetailsCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> GetModelViewOptionsDetailsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"modelViewOptions\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"index\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"},\"guid\":{\"type\":\"string\"},\"modelViewOptions\":" +
        ObjectSchema (ModelViewOptionsFields (), false) + ",\"gdlOptions\":{\"type\":\"array\"}}}}},\"additionalProperties\":false,\"required\":[\"modelViewOptions\"]}";
}

GS::ObjectState GetModelViewOptionsDetailsCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    GS::ObjectState response;
    const auto& list = response.AddList<GS::ObjectState> ("modelViewOptions");
    UInt32 count = 0;
    ACAPI_Navigator_ModelViewOptions_GetNum (count);
    for (UInt32 ii = 1; ii <= count; ++ii) {
        GS::UniString name;
        API_ModelViewOptionsType mvo = {};
        mvo.head.index = static_cast<Int32> (ii);
        mvo.head.uniStringNamePtr = &name;
        if (ACAPI_Navigator_ModelViewOptions_Get (&mvo) != NoError) {
            continue;
        }
        GS::ObjectState os;
        os.Add ("index", mvo.head.index);
        os.Add ("name", name);
        os.Add ("guid", APIGuidToString (mvo.head.guid));
        os.Add ("modelViewOptions", ToObjectState (mvo.modelViewOpt, ModelViewOptionsFields ()));
        AddGdlOptions (os, mvo.modelViewOpt.gdlOptions);
        ACAPI_FreeGDLModelViewOptionsPtr (&mvo.modelViewOpt.gdlOptions);
        list (os);
    }
    return response;
}

// =============================================================================================
// Drawings
// =============================================================================================

namespace {

// Drawing elements live in layout databases: finds the layout (or master layout) of the drawing and
// leaves it as the current database (DatabaseRestorer restores the starting one).
GSErrCode FindAndEnterDrawingDatabase (const API_Guid& drawingGuid, API_Element& element, API_DatabaseInfo& foundDatabase)
{
    element = {};
    element.header.guid = drawingGuid;
    if (ACAPI_Element_Get (&element) == NoError && GetElemTypeId (element.header) == API_DrawingID) {
        ACAPI_Database_GetCurrentDatabase (&foundDatabase);
        return NoError;
    }

    for (int master = 0; master < 2; ++master) {
        GS::Array<API_DatabaseUnId> dbases;
        if (master == 0) {
            ACAPI_Database_GetLayoutDatabases (nullptr, &dbases);
        } else {
            ACAPI_Database_GetMasterLayoutDatabases (nullptr, &dbases);
        }
        for (const API_DatabaseUnId& db : dbases) {
            API_DatabaseInfo info = {};
            info.typeID = master == 0 ? APIWind_LayoutID : APIWind_MasterLayoutID;
            info.databaseUnId = db;
            if (ACAPI_Database_ChangeCurrentDatabase (&info) != NoError) {
                continue;
            }
            element = {};
            element.header.guid = drawingGuid;
            if (ACAPI_Element_Get (&element) == NoError && GetElemTypeId (element.header) == API_DrawingID) {
                foundDatabase = info;
                return NoError;
            }
        }
    }
    return APIERR_BADID;
}

class DatabaseRestorer {
public:
    DatabaseRestorer () { hasStart = ACAPI_Database_GetCurrentDatabase (&start) == NoError; }
    ~DatabaseRestorer () { if (hasStart) ACAPI_Database_ChangeCurrentDatabase (&start); }
private:
    API_DatabaseInfo start = {};
    bool hasStart = false;
};

GS::ObjectState LayoutDatabaseIdState (const API_DatabaseInfo& info)
{
    return GS::ObjectState ("guid", APIGuidToString (DatabaseIdResolver::Instance ().GetIdOfDatabase (info)));
}

} // namespace

GetDrawingSettingsCommand::GetDrawingSettingsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetDrawingSettingsCommand::GetName () const { return "GetDrawingSettings"; }

GS::Optional<GS::UniString> GetDrawingSettingsCommand::GetInputParametersSchema () const { return ElementsInputSchema (); }

GS::Optional<GS::UniString> GetDrawingSettingsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"drawings\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"elementId\":{\"$ref\":\"#/ElementId\"},\"layoutDatabaseId\":{\"type\":\"object\"},\"settings\":" +
        ObjectSchema (DrawingFields (), false) + "}}}},\"additionalProperties\":false,\"required\":[\"drawings\"]}";
}

GS::ObjectState GetDrawingSettingsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    GS::ObjectState response;
    const auto& list = response.AddList<GS::ObjectState> ("drawings");
    DatabaseRestorer restorer;
    for (const GS::ObjectState& item : elements) {
        const API_Guid guid = GetGuidFromElementsArrayItem (item);
        API_Element element = {};
        API_DatabaseInfo db = {};
        if (FindAndEnterDrawingDatabase (guid, element, db) != NoError) {
            list (CreateErrorResponse (APIERR_BADID, "Drawing not found on any layout or master layout."));
            continue;
        }
        GS::ObjectState os;
        os.Add ("elementId", CreateGuidObjectState (guid));
        os.Add ("layoutDatabaseId", LayoutDatabaseIdState (db));
        os.Add ("settings", ToObjectState (element.drawing, DrawingFields ()));
        list (os);
    }
    return response;
}

ModifyDrawingsCommand::ModifyDrawingsCommand () : CommandBase (CommonSchema::Used) {}

GS::String ModifyDrawingsCommand::GetName () const { return "ModifyDrawings"; }

GS::Optional<GS::UniString> ModifyDrawingsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"drawings\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"elementId\":{\"$ref\":\"#/ElementId\"},\"settings\":" +
        ObjectSchema (DrawingFields (), true) + "},\"additionalProperties\":false,\"required\":[\"elementId\",\"settings\"]}}},\"additionalProperties\":false,\"required\":[\"drawings\"]}";
}

GS::Optional<GS::UniString> ModifyDrawingsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "properties": { "results": { "type": "array", "items": { "type": "object" } } }, "additionalProperties": false, "required": [ "results" ] })";
}

GS::ObjectState ModifyDrawingsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    parameters.Get ("drawings", items);
    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("results");
    DatabaseRestorer restorer;

    ACAPI_CallUndoableCommand ("Modify Drawings", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : items) {
            const API_Guid guid = GetGuidFromElementsArrayItem (item);
            API_Element element = {};
            API_DatabaseInfo db = {};
            if (FindAndEnterDrawingDatabase (guid, element, db) != NoError) {
                results (CreateErrorResponse (APIERR_BADID, "Drawing not found on any layout or master layout."));
                continue;
            }
            const GS::ObjectState* settings = item.Get ("settings");
            GS::UniString errMessage;
            if (settings == nullptr || !FromObjectState (element.drawing, *settings, DrawingFields (), errMessage)) {
                results (CreateErrorResponse (APIERR_BADPARS, errMessage));
                continue;
            }
            API_Element mask = {};
            ACAPI_ELEMENT_MASK_SETFULL (mask);
            const GSErrCode err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            if (err != NoError) {
                results (CreateErrorResponse (err, "Archicad refused the change (ACAPI_Element_Change)."));
                continue;
            }
            const API_Guid newGuid = element.header.guid != APINULLGuid ? element.header.guid : guid;
            GS::Array<GS::UniString> notApplied;
            API_Element after = {};
            after.header.guid = newGuid;
            if (ACAPI_Element_Get (&after) == NoError) {
                CollectNotApplied (*settings, ToObjectState (after.drawing, DrawingFields ()), "", notApplied);
            }
            GS::ObjectState result ("elementId", CreateGuidObjectState (newGuid));
            result.Add ("layoutDatabaseId", LayoutDatabaseIdState (db));
            results (WithNotApplied (result, notApplied));
        }
        return NoError;
    });
    return response;
}

GetDrawingDefaultsCommand::GetDrawingDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String GetDrawingDefaultsCommand::GetName () const { return "GetDrawingDefaults"; }

GS::Optional<GS::UniString> GetDrawingDefaultsCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> GetDrawingDefaultsCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"settings\":" + ObjectSchema (DrawingFields (), false) + "},\"additionalProperties\":false,\"required\":[\"settings\"]}";
}

GS::ObjectState GetDrawingDefaultsCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    API_Element element = {};
    SetElemType (element, API_DrawingID);
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the drawing defaults.");
    }
    return GS::ObjectState ("settings", ToObjectState (element.drawing, DrawingFields ()));
}

SetDrawingDefaultsCommand::SetDrawingDefaultsCommand () : CommandBase (CommonSchema::Used) {}

GS::String SetDrawingDefaultsCommand::GetName () const { return "SetDrawingDefaults"; }

GS::Optional<GS::UniString> SetDrawingDefaultsCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"settings\":" + ObjectSchema (DrawingFields (), true) + "},\"additionalProperties\":false,\"required\":[\"settings\"]}";
}

GS::Optional<GS::UniString> SetDrawingDefaultsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "settings after the change, notApplied." })";
}

GS::ObjectState SetDrawingDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    API_Element element = {};
    SetElemType (element, API_DrawingID);
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&] () { ACAPI_DisposeElemMemoHdls (&memo); });
    GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the drawing defaults.");
    }
    const GS::ObjectState* settings = parameters.Get ("settings");
    GS::UniString errMessage;
    if (settings == nullptr || !FromObjectState (element.drawing, *settings, DrawingFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_SETFULL (mask);
    err = ACAPI_Element_ChangeDefaults (&element, &memo, &mask);
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the drawing defaults.");
    }
    API_Element after = {};
    SetElemType (after, API_DrawingID);
    API_ElementMemo afterMemo = {};
    ACAPI_Element_GetDefaults (&after, &afterMemo);
    ACAPI_DisposeElemMemoHdls (&afterMemo);
    const GS::ObjectState actual = ToObjectState (after.drawing, DrawingFields ());
    GS::Array<GS::UniString> notApplied;
    CollectNotApplied (*settings, actual, "", notApplied);
    return WithNotApplied (GS::ObjectState ("settings", actual), notApplied);
}

// =============================================================================================
// 3D window and 3D styles
// =============================================================================================

Get3DWindowSettingsCommand::Get3DWindowSettingsCommand () : CommandBase (CommonSchema::Used) {}

GS::String Get3DWindowSettingsCommand::GetName () const { return "Get3DWindowSettings"; }

GS::Optional<GS::UniString> Get3DWindowSettingsCommand::GetInputParametersSchema () const { return {}; }

GS::Optional<GS::UniString> Get3DWindowSettingsCommand::GetRawResponseSchema () const
{
    return ObjectSchema (Window3DFields (), false);
}

GS::ObjectState Get3DWindowSettingsCommand::Execute (const GS::ObjectState&, GS::ProcessControl&) const
{
    API_3DWindowInfo info = {};
    const GSErrCode err = ACAPI_View_Get3DWindowSets (&info);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the 3D window settings.");
    }
    return ToObjectState (info, Window3DFields ());
}

Set3DWindowSettingsCommand::Set3DWindowSettingsCommand () : CommandBase (CommonSchema::Used) {}

GS::String Set3DWindowSettingsCommand::GetName () const { return "Set3DWindowSettings"; }

GS::Optional<GS::UniString> Set3DWindowSettingsCommand::GetInputParametersSchema () const
{
    return ObjectSchema (Window3DFields (), true);
}

GS::Optional<GS::UniString> Set3DWindowSettingsCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "The settings after the change (as Get3DWindowSettings) and notApplied." })";
}

GS::ObjectState Set3DWindowSettingsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    API_3DWindowInfo info = {};
    GSErrCode err = ACAPI_View_Get3DWindowSets (&info);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to get the 3D window settings.");
    }
    GS::UniString errMessage;
    if (!FromObjectState (info, parameters, Window3DFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }
    if (parameters.Contains ("hSize") || parameters.Contains ("vSize")) {
        info.setWindowSize = true;
    }
    if (parameters.Contains ("zoomScaleX") || parameters.Contains ("zoomScaleY") || parameters.Contains ("zoomDisplacementX") || parameters.Contains ("zoomDisplacementY")) {
        info.setZoom = true;
    }
    err = ACAPI_CallUndoableCommand ("Set 3D Window Settings", [&] () -> GSErrCode {
        return ACAPI_View_Change3DWindowSets (&info);
    });
    if (err != NoError) {
        return CreateErrorResponse (err, "Archicad refused the 3D window settings.");
    }
    API_3DWindowInfo after = {};
    ACAPI_View_Get3DWindowSets (&after);
    const GS::ObjectState actual = ToObjectState (after, Window3DFields ());
    const GS::ObjectState requested = WithoutField (WithoutField (parameters, "setWindowSize"), "setZoom");
    GS::Array<GS::UniString> notApplied;
    CollectNotApplied (requested, actual, "", notApplied);
    return WithNotApplied (actual, notApplied);
}

Get3DStylesCommand::Get3DStylesCommand () : CommandBase (CommonSchema::Used) {}

GS::String Get3DStylesCommand::GetName () const { return "Get3DStyles"; }

GS::Optional<GS::UniString> Get3DStylesCommand::GetInputParametersSchema () const
{
    return R"({ "type": "object", "properties": { "names": { "type": "array", "items": { "type": "string" }, "description": "Only these styles (default: all)." } }, "additionalProperties": false })";
}

GS::Optional<GS::UniString> Get3DStylesCommand::GetRawResponseSchema () const
{
    return "{\"type\":\"object\",\"properties\":{\"current\":{\"type\":\"string\"},\"styles\":{\"type\":\"array\",\"items\":" + ObjectSchema (Style3DFields (), false) + "}},\"additionalProperties\":false,\"required\":[\"current\",\"styles\"]}";
}

GS::ObjectState Get3DStylesCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::UniString> names;
    GS::UniString current;
    const GSErrCode err = ACAPI_View_Get3DStyleList (&names, &current);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to list the 3D styles.");
    }
    GS::Array<GS::UniString> only;
    parameters.Get ("names", only);

    GS::ObjectState response;
    response.Add ("current", current);
    const auto& list = response.AddList<GS::ObjectState> ("styles");
    for (const GS::UniString& name : names) {
        if (!only.IsEmpty () && !only.Contains (name)) {
            continue;
        }
        API_3DStyle style;
        GS::ucsncpy (style.name, name.ToUStr ().Get (), API_UniLongNameLen);
        if (ACAPI_View_Get3DStyle (&style) == NoError) {
            list (ToObjectState (style, Style3DFields ()));
        }
    }
    return response;
}

Set3DStyleCommand::Set3DStyleCommand () : CommandBase (CommonSchema::Used) {}

GS::String Set3DStyleCommand::GetName () const { return "Set3DStyle"; }

GS::Optional<GS::UniString> Set3DStyleCommand::GetInputParametersSchema () const
{
    return "{\"type\":\"object\",\"properties\":{"
        "\"name\":{\"type\":\"string\",\"description\":\"Name of the 3D style to change (or create). Missing = the current style.\"},"
        "\"create\":{\"type\":\"boolean\",\"description\":\"Create a new style with this name, starting from the current style's values.\"},"
        "\"makeCurrent\":{\"type\":\"boolean\",\"description\":\"Not supported (refused): ACAPI_View_SetCurrent3DStyle crashes Archicad 29 through the JSON API. To change what the 3D window shows, change the current style (omit name).\"},"
        "\"settings\":" + ObjectSchema (Style3DFields (), true) +
        "},\"additionalProperties\":false}";
}

GS::Optional<GS::UniString> Set3DStyleCommand::GetRawResponseSchema () const
{
    return R"({ "type": "object", "description": "style after the change (as Get3DStyles), current, notApplied." })";
}

GS::ObjectState Set3DStyleCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::UniString> names;
    GS::UniString current;
    GSErrCode err = ACAPI_View_Get3DStyleList (&names, &current);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to list the 3D styles.");
    }
    GS::UniString name;
    if (!parameters.Get ("name", name) || name.IsEmpty ()) {
        name = current;
    }
    bool create = false;
    parameters.Get ("create", create);
    bool makeCurrent = false;
    parameters.Get ("makeCurrent", makeCurrent);

    if (makeCurrent) {
        // ACAPI_View_SetCurrent3DStyle called from a JSON command quits Archicad 29 with an ODB
        // assertion (OpenModificationScope) on the next 3D regeneration - checked live 2026-12-08,
        // inside and outside an undoable command. Switch the style in the 3D window by hand.
        return CreateErrorResponse (APIERR_NOTSUPPORTED, "makeCurrent is not supported: ACAPI_View_SetCurrent3DStyle crashes Archicad 29 when called through the JSON API. Change the current style in the 3D Styles dialog, or change the settings of the current style itself (omit name).");
    }
    if (create == names.Contains (name)) {
        return CreateErrorResponse (APIERR_BADNAME, create ? "A 3D style with this name already exists." : "No 3D style with this name (use create).");
    }

    API_3DStyle style;
    GS::ucsncpy (style.name, (create ? current : name).ToUStr ().Get (), API_UniLongNameLen);
    err = ACAPI_View_Get3DStyle (&style);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to read the 3D style.");
    }
    GS::ucsncpy (style.name, name.ToUStr ().Get (), API_UniLongNameLen);

    const GS::ObjectState* settings = parameters.Get ("settings");
    GS::UniString errMessage;
    if (settings != nullptr && !FromObjectState (style, *settings, Style3DFields (), errMessage)) {
        return CreateErrorResponse (APIERR_BADPARS, errMessage);
    }

    // Style changes modify the project database: outside an undoable command Archicad asserts
    // (ODB::Database::OpenModificationScope) and quits.
    GS::UniString stepError;
    err = ACAPI_CallUndoableCommand ("Set 3D Style", [&] () -> GSErrCode {
        GSErrCode stepErr = create ? ACAPI_View_Create3DStyle (&style) : ACAPI_View_Change3DStyle (&style);
        if (stepErr != NoError) {
            stepError = create ? "Archicad refused to create the 3D style." : "Archicad refused the 3D style change.";
            return stepErr;
        }
        if (makeCurrent) {
            stepErr = ACAPI_View_SetCurrent3DStyle (&name);
            if (stepErr != NoError) {
                stepError = "Failed to make the style current.";
            }
        }
        return stepErr;
    });
    if (err != NoError) {
        return CreateErrorResponse (err, stepError.IsEmpty () ? GS::UniString ("The 3D style change failed.") : stepError);
    }

    API_3DStyle after;
    GS::ucsncpy (after.name, name.ToUStr ().Get (), API_UniLongNameLen);
    ACAPI_View_Get3DStyle (&after);
    const GS::ObjectState actual = ToObjectState (after, Style3DFields ());
    GS::UniString afterCurrent;
    ACAPI_View_Get3DStyleList (nullptr, &afterCurrent);

    GS::Array<GS::UniString> notApplied;
    if (settings != nullptr) {
        CollectNotApplied (*settings, actual, "", notApplied);
    }
    GS::ObjectState response ("style", actual);
    response.Add ("current", afterCurrent);
    return WithNotApplied (response, notApplied);
}
