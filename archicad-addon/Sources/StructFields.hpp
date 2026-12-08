#pragma once

// One table per Archicad API structure drives three things at once: reading every field into
// JSON (Get), writing the fields a caller gives back into the structure (Set/Modify), and the JSON
// schema of both. A command that covers a whole tool therefore cannot forget a field in one of the
// three places, and a field added to the table shows up in all of them.

#include "CommandBase.hpp"

#include <cmath>
#include <functional>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace StructFields {

template <class S>
struct Field {
    GS::String name;
    GS::UniString description;
    bool readOnly = false;
    std::function<void (const S&, GS::ObjectState&)> get;
    std::function<bool (S&, const GS::ObjectState&, GS::UniString&)> set;
    std::function<GS::UniString (bool)> schemaBody;   // the inside of the value's schema object, without braces
};

template <class S>
using Fields = std::vector<Field<S>>;

using EnumValues = std::vector<std::pair<Int32, const char*>>;

inline GS::UniString JsonEscape (const GS::UniString& text)
{
    GS::UniString result;
    for (UIndex ii = 0; ii < text.GetLength (); ++ii) {
        const GS::UniChar ch = text[ii];
        if (ch == '"' || ch == '\\') {
            result.Append ("\\");
        }
        if (ch == '\n') {
            result.Append ("\\n");
            continue;
        }
        result.Append (ch);
    }
    return result;
}

template <class S>
GS::UniString ObjectSchemaBody (const Fields<S>& fields, bool forInput)
{
    GS::UniString props;
    bool first = true;
    for (const Field<S>& f : fields) {
        if (forInput && f.readOnly) {
            continue;
        }
        if (!first) {
            props.Append (",");
        }
        first = false;
        GS::UniString description = f.description;
        if (f.readOnly) {
            description.Append (" (read only)");
        }
        props.Append ("\"" + GS::UniString (f.name.ToCStr ()) + "\":{\"description\":\"" + JsonEscape (description) + "\"," + f.schemaBody (forInput) + "}");
    }
    return "\"type\":\"object\",\"properties\":{" + props + "},\"additionalProperties\":false";
}

template <class S>
GS::UniString ObjectSchema (const Fields<S>& fields, bool forInput)
{
    return "{" + ObjectSchemaBody (fields, forInput) + "}";
}

template <class S>
GS::ObjectState ToObjectState (const S& s, const Fields<S>& fields)
{
    GS::ObjectState os;
    for (const Field<S>& f : fields) {
        f.get (s, os);
    }
    return os;
}

// Writes the fields present in os; the others stay as they are. Fails on the first field that
// is read only or has a bad value, with err naming the field.
template <class S>
bool FromObjectState (S& s, const GS::ObjectState& os, const Fields<S>& fields, GS::UniString& err, GS::Array<GS::UniString>* changedFields = nullptr)
{
    for (const Field<S>& f : fields) {
        if (!os.Contains (f.name)) {
            continue;
        }
        if (f.readOnly) {
            err = GS::UniString::Printf ("Field '%s' is read only.", f.name.ToCStr ());
            return false;
        }
        if (!f.set (s, os, err)) {
            if (err.IsEmpty ()) {
                err = GS::UniString::Printf ("Invalid value of field '%s'.", f.name.ToCStr ());
            }
            return false;
        }
        if (changedFields != nullptr) {
            changedFields->Push (GS::UniString (f.name.ToCStr ()));
        }
    }
    return true;
}

inline bool GetNumber (const GS::ObjectState& os, const GS::String& name, double& value)
{
    if (os.Get (name, value)) {
        return true;
    }
    Int32 intValue = 0;
    if (os.Get (name, intValue)) {
        value = intValue;
        return true;
    }
    return false;
}

template <class S, class M>
Field<S> Num (const char* name, M S::* member, const char* description, bool readOnly = false)
{
    static_assert (std::is_arithmetic_v<M>, "Num needs an arithmetic member");
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        if constexpr (std::is_same_v<M, bool>) {
            os.Add (key, s.*member);
        } else if constexpr (std::is_floating_point_v<M>) {
            os.Add (key, static_cast<double> (s.*member));
        } else {
            os.Add (key, static_cast<Int32> (s.*member));
        }
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        if constexpr (std::is_same_v<M, bool>) {
            bool value = false;
            if (!os.Get (key, value)) {
                err = GS::UniString::Printf ("Field '%s' must be true or false.", key.ToCStr ());
                return false;
            }
            s.*member = value;
        } else {
            double value = 0.0;
            if (!GetNumber (os, key, value)) {
                err = GS::UniString::Printf ("Field '%s' must be a number.", key.ToCStr ());
                return false;
            }
            if constexpr (std::is_floating_point_v<M>) {
                s.*member = static_cast<M> (value);
            } else {
                const double rounded = std::round (value);
                if (std::fabs (rounded - value) > 1e-9 ||
                    rounded < static_cast<double> (std::numeric_limits<M>::lowest ()) ||
                    rounded > static_cast<double> (std::numeric_limits<M>::max ())) {
                    err = GS::UniString::Printf ("Field '%s' must be an integer in the range of its type.", key.ToCStr ());
                    return false;
                }
                s.*member = static_cast<M> (rounded);
            }
        }
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString {
        if constexpr (std::is_same_v<M, bool>) {
            return "\"type\":\"boolean\"";
        } else if constexpr (std::is_floating_point_v<M>) {
            return "\"type\":\"number\"";
        } else {
            return "\"type\":\"integer\"";
        }
    };
    return f;
}

// An enum member (or a char/short used as one) given as one of the listed names.
template <class S, class M>
Field<S> Enum (const char* name, M S::* member, const EnumValues& values, const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key, values] (const S& s, GS::ObjectState& os) {
        const Int32 current = static_cast<Int32> (s.*member);
        for (const auto& v : values) {
            if (v.first == current) {
                os.Add (key, GS::UniString (v.second));
                return;
            }
        }
        os.Add (key, GS::UniString::Printf ("Unknown_%d", current));
    };
    f.set = [member, key, values] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        GS::UniString text;
        if (!os.Get (key, text)) {
            err = GS::UniString::Printf ("Field '%s' must be a string.", key.ToCStr ());
            return false;
        }
        for (const auto& v : values) {
            if (text == v.second) {
                s.*member = static_cast<M> (v.first);
                return true;
            }
        }
        err = GS::UniString::Printf ("Field '%s' has an unknown value '%T'.", key.ToCStr (), text.ToPrintf ());
        return false;
    };
    f.schemaBody = [values] (bool forInput) -> GS::UniString {
        GS::UniString list;
        for (const auto& v : values) {
            if (!list.IsEmpty ()) {
                list.Append (",");
            }
            list.Append ("\"" + GS::UniString (v.second) + "\"");
        }
        if (forInput) {
            return "\"type\":\"string\",\"enum\":[" + list + "]";
        }
        return "\"type\":\"string\"";
    };
    return f;
}

template <class S>
Field<S> AttrIndex (const char* name, API_AttributeIndex S::* member, const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        os.Add (key, (s.*member).ToInt32_Deprecated ());
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        double value = 0.0;
        if (!GetNumber (os, key, value) || std::fabs (std::round (value) - value) > 1e-9) {
            err = GS::UniString::Printf ("Field '%s' must be an attribute index (integer).", key.ToCStr ());
            return false;
        }
        s.*member = ACAPI_CreateAttributeIndex (static_cast<Int32> (std::round (value)));
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString { return "\"type\":\"integer\""; };
    return f;
}

template <class S, std::size_t N>
Field<S> UStr (const char* name, GS::uchar_t (S::* member)[N], const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        os.Add (key, GS::UniString (s.*member));
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        GS::UniString text;
        if (!os.Get (key, text)) {
            err = GS::UniString::Printf ("Field '%s' must be a string.", key.ToCStr ());
            return false;
        }
        if (text.GetLength () >= N) {
            err = GS::UniString::Printf ("Field '%s' is longer than %d characters.", key.ToCStr (), static_cast<int> (N - 1));
            return false;
        }
        GS::ucsncpy (s.*member, text.ToUStr ().Get (), N);
        (s.*member)[N - 1] = 0;
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString { return "\"type\":\"string\""; };
    return f;
}

template <class S, std::size_t N>
Field<S> CStr (const char* name, char (S::* member)[N], const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        os.Add (key, GS::UniString (s.*member, CC_UTF8));
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        GS::UniString text;
        if (!os.Get (key, text)) {
            err = GS::UniString::Printf ("Field '%s' must be a string.", key.ToCStr ());
            return false;
        }
        const GS::String utf8 = text.ToCStr (CC_UTF8).Get ();
        if (utf8.GetLength () >= N) {
            err = GS::UniString::Printf ("Field '%s' is longer than %d bytes (UTF-8).", key.ToCStr (), static_cast<int> (N - 1));
            return false;
        }
        CHTruncate (utf8.ToCStr (), s.*member, N);
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString { return "\"type\":\"string\""; };
    return f;
}

template <class S>
Field<S> Guid (const char* name, API_Guid S::* member, const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        os.Add (key, APIGuidToString (s.*member));
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        GS::UniString text;
        if (!os.Get (key, text)) {
            err = GS::UniString::Printf ("Field '%s' must be a guid string.", key.ToCStr ());
            return false;
        }
        s.*member = APIGuidFromString (text.ToCStr ().Get ());
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString { return "\"type\":\"string\""; };
    return f;
}

template <class S>
Field<S> Color (const char* name, API_RGBColor S::* member, const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        const API_RGBColor& c = s.*member;
        os.Add (key, GS::ObjectState ("red", c.f_red, "green", c.f_green, "blue", c.f_blue));
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        const GS::ObjectState* c = os.Get (key);
        double r = 0.0;
        double g = 0.0;
        double b = 0.0;
        if (c == nullptr || !GetNumber (*c, "red", r) || !GetNumber (*c, "green", g) || !GetNumber (*c, "blue", b) ||
            r < 0.0 || r > 1.0 || g < 0.0 || g > 1.0 || b < 0.0 || b > 1.0) {
            err = GS::UniString::Printf ("Field '%s' must be {red, green, blue} with values 0..1.", key.ToCStr ());
            return false;
        }
        s.*member = { r, g, b };
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString {
        return "\"type\":\"object\",\"properties\":{\"red\":{\"type\":\"number\"},\"green\":{\"type\":\"number\"},\"blue\":{\"type\":\"number\"}},\"additionalProperties\":false,\"required\":[\"red\",\"green\",\"blue\"]";
    };
    return f;
}

template <class S>
Field<S> Coord (const char* name, API_Coord S::* member, const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key] (const S& s, GS::ObjectState& os) {
        os.Add (key, GS::ObjectState ("x", (s.*member).x, "y", (s.*member).y));
    };
    f.set = [member, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        const GS::ObjectState* c = os.Get (key);
        double x = 0.0;
        double y = 0.0;
        if (c == nullptr || !GetNumber (*c, "x", x) || !GetNumber (*c, "y", y)) {
            err = GS::UniString::Printf ("Field '%s' must be {x, y}.", key.ToCStr ());
            return false;
        }
        s.*member = { x, y };
        return true;
    };
    f.schemaBody = [] (bool) -> GS::UniString {
        return "\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"}},\"additionalProperties\":false,\"required\":[\"x\",\"y\"]";
    };
    return f;
}

// A nested structure member, with its own table.
template <class S, class Sub>
Field<S> Nested (const char* name, Sub S::* member, const Fields<Sub>& (*subFields) (), const char* description, bool readOnly = false)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [member, key, subFields] (const S& s, GS::ObjectState& os) {
        os.Add (key, ToObjectState (s.*member, subFields ()));
    };
    f.set = [member, key, subFields] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        const GS::ObjectState* sub = os.Get (key);
        if (sub == nullptr) {
            err = GS::UniString::Printf ("Field '%s' must be an object.", key.ToCStr ());
            return false;
        }
        GS::UniString subErr;
        if (!FromObjectState (s.*member, *sub, subFields (), subErr)) {
            err = GS::UniString::Printf ("%s: ", key.ToCStr ()) + subErr;
            return false;
        }
        return true;
    };
    f.schemaBody = [subFields] (bool forInput) -> GS::UniString {
        return ObjectSchemaBody (subFields (), forInput);
    };
    return f;
}

// A computed field with custom get/set (e.g. a value derived from several members).
template <class S>
Field<S> Custom (const char* name, const char* description, bool readOnly,
                 std::function<void (const S&, GS::ObjectState&, const GS::String&)> getter,
                 std::function<bool (S&, const GS::ObjectState&, const GS::String&, GS::UniString&)> setter,
                 const char* schemaBody)
{
    Field<S> f;
    f.name = name;
    f.description = description;
    f.readOnly = readOnly;
    const GS::String key (name);
    f.get = [getter, key] (const S& s, GS::ObjectState& os) { getter (s, os, key); };
    f.set = [setter, key] (S& s, const GS::ObjectState& os, GS::UniString& err) -> bool {
        if (!setter) {
            err = GS::UniString::Printf ("Field '%s' is read only.", key.ToCStr ());
            return false;
        }
        return setter (s, os, key, err);
    };
    const GS::UniString body (schemaBody);
    f.schemaBody = [body] (bool) -> GS::UniString { return body; };
    return f;
}

} // namespace StructFields
