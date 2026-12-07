// Copyright Contributors to the OpenImageIO project.
// SPDX-License-Identifier: Apache-2.0
// https://github.com/AcademySoftwareFoundation/OpenImageIO

#include <OpenImageIO/metadata_compat.h>

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/strutil.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>


OIIO_NAMESPACE_BEGIN

namespace {

bool
is_integer_basetype(int b) noexcept
{
    return b == TypeDesc::UINT8 || b == TypeDesc::INT8 || b == TypeDesc::UINT16
           || b == TypeDesc::INT16 || b == TypeDesc::UINT32
           || b == TypeDesc::INT32 || b == TypeDesc::UINT64
           || b == TypeDesc::INT64;
}

bool
is_floating_basetype(int b) noexcept
{
    return b == TypeDesc::HALF || b == TypeDesc::FLOAT || b == TypeDesc::DOUBLE;
}

/// Type-family match that tolerates width and signedness variants with the
/// same shape (for example INT vs UINT16), but flags int/float and
/// numeric/string crossings as mismatches needing conversion.
bool
type_family_match(const TypeDesc& expected, const TypeDesc& actual) noexcept
{
    if (expected == actual)
        return true;
    if (expected.aggregate == actual.aggregate
        && expected.arraylen == actual.arraylen) {
        if (is_integer_basetype(expected.basetype)
            && is_integer_basetype(actual.basetype))
            return true;
        if (is_floating_basetype(expected.basetype)
            && is_floating_basetype(actual.basetype))
            return true;
    }
    return false;
}

std::string
json_escape(string_view s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20)
                out += Strutil::fmt::format("\\u{:04x}",
                                            static_cast<unsigned char>(c));
            else
                out.push_back(c);
        }
    }
    return out;
}

/// Convert a same-shape scalar/aggregate parameter to the expected type.
/// Uses OIIO's strict convert_type (string-to-number succeeds only when the
/// whole string parses), with string targets stringified via ParamValue.
bool
coerce_value(const ParamValue& pv, const TypeDesc& expected,
             ParamValue& replacement, std::string& note)
{
    if (expected.basetype == TypeDesc::STRING) {
        std::string text = pv.get_string(0);
        replacement      = ParamValue(pv.name().c_str(), string_view(text));
        note             = Strutil::fmt::format("converted {} value to string",
                                                pv.type().c_str());
        return true;
    }

    std::vector<std::byte> buffer(expected.size());
    if (!convert_type(pv.type(), pv.data(), expected, buffer.data(), 1))
        return false;
    replacement = ParamValue(pv.name(), expected, 1,
                             cspan<std::byte>(buffer.data(), buffer.size()));
    note        = Strutil::fmt::format("converted {} to {}", pv.type().c_str(),
                                       expected.c_str());
    return true;
}

template<typename T>
void
write_components(const std::vector<double>& values, std::byte* dst,
                 size_t count)
{
    T* out = reinterpret_cast<T*>(dst);
    for (size_t i = 0; i < count; ++i) {
        double v = i < values.size() ? values[i] : 0.0;
        if (std::is_integral<T>::value) {
            double lo = static_cast<double>(std::numeric_limits<T>::min());
            double hi = static_cast<double>(std::numeric_limits<T>::max());
            v         = std::clamp(v, lo, hi);
            out[i]    = static_cast<T>(std::llround(v));
        } else {
            out[i] = static_cast<T>(v);
        }
    }
}

/// Best-effort reshape of a changed array/aggregate/nested value into the
/// expected shape. Available components are copied in order; missing
/// components are zero-filled. Returns false when the target type cannot
/// hold numeric components.
bool
reshape_structure(const ParamValue& pv, const TypeDesc& expected,
                  ParamValue& replacement, std::string& note)
{
    const size_t dst_count = expected.basevalues();
    const size_t src_count = size_t(pv.nvalues()) * pv.type().basevalues();
    if (dst_count == 0 || src_count == 0)
        return false;

    std::vector<double> source;
    source.reserve(src_count);
    if (pv.type().basetype == TypeDesc::STRING) {
        for (int i = 0; i < pv.nvalues(); ++i) {
            std::string text = pv.get_string_indexed(i);
            source.push_back(
                Strutil::string_is_float(text) ? Strutil::stod(text) : 0.0);
        }
    } else {
        for (size_t i = 0; i < src_count; ++i)
            source.push_back(pv.get_float_indexed(static_cast<int>(i), 0.0f));
    }

    std::vector<std::byte> buffer(expected.size(), std::byte { 0 });
    std::byte* dst = buffer.data();
    switch (expected.basetype) {
    case TypeDesc::FLOAT:
        write_components<float>(source, dst, dst_count);
        break;
    case TypeDesc::DOUBLE:
        write_components<double>(source, dst, dst_count);
        break;
    case TypeDesc::INT:
        write_components<int32_t>(source, dst, dst_count);
        break;
    case TypeDesc::UINT:
        write_components<uint32_t>(source, dst, dst_count);
        break;
    case TypeDesc::INT8:
        write_components<int8_t>(source, dst, dst_count);
        break;
    case TypeDesc::UINT8:
        write_components<uint8_t>(source, dst, dst_count);
        break;
    case TypeDesc::INT16:
        write_components<int16_t>(source, dst, dst_count);
        break;
    case TypeDesc::UINT16:
        write_components<uint16_t>(source, dst, dst_count);
        break;
    case TypeDesc::INT64:
        write_components<int64_t>(source, dst, dst_count);
        break;
    case TypeDesc::UINT64:
        write_components<uint64_t>(source, dst, dst_count);
        break;
    default: return false;
    }

    replacement = ParamValue(pv.name(), expected, 1,
                             cspan<std::byte>(buffer.data(), buffer.size()));
    note        = Strutil::fmt::format(
        "nested shape changed: {} component(s) in {} -> {} expected {}; "
        "components copied in order, missing zero-filled",
        src_count, pv.type().c_str(), dst_count, expected.c_str());
    return true;
}

const std::vector<MetadataCompatField>&
builtin_field_table()
{
    // clang-format off
    static const std::vector<MetadataCompatField> table = {
        // Core / Dublin-Core-style metadata written by most formats.
        { ustring("Artist"),            TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Creator/artist name" },
        { ustring("Copyright"),         TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Copyright notice" },
        { ustring("ImageDescription"),  TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Image description/caption" },
        { ustring("DocumentName"),      TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Document name" },
        { ustring("Make"),              TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Camera make (TIFF/EXIF)" },
        { ustring("Model"),             TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Camera model (TIFF/EXIF)" },
        { ustring("HostComputer"),      TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Host computer" },
        { ustring("Software"),          TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Software that wrote the file" },
        { ustring("DateTime"),          TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Date/time (TIFF style)" },
        { ustring("Compression"),       TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Compression scheme name" },
        { ustring("ResolutionUnit"),    TypeDesc::STRING,  MetadataCompatPolicy::Coerce, false, "Resolution unit (in/cm)" },
        { ustring("Orientation"),       TypeDesc::INT,     MetadataCompatPolicy::Coerce, false, "EXIF orientation enum" },
        { ustring("XResolution"),       TypeDesc::FLOAT,   MetadataCompatPolicy::Coerce, false, "Horizontal resolution" },
        { ustring("YResolution"),       TypeDesc::FLOAT,   MetadataCompatPolicy::Coerce, false, "Vertical resolution" },
        { ustring("PixelAspectRatio"),  TypeDesc::FLOAT,   MetadataCompatPolicy::Coerce, false, "Pixel aspect ratio" },
        // Namespaced EXIF / IPTC / GPS metadata, including nested shapes.
        { ustring("Exif:Make"),              TypeDesc::STRING,        MetadataCompatPolicy::Coerce, false, "EXIF camera make" },
        { ustring("Exif:Model"),             TypeDesc::STRING,        MetadataCompatPolicy::Coerce, false, "EXIF camera model" },
        { ustring("Exif:DateTimeOriginal"),  TypeDesc::STRING,        MetadataCompatPolicy::Coerce, false, "EXIF original capture time" },
        { ustring("Exif:Orientation"),       TypeDesc::INT,           MetadataCompatPolicy::Coerce, false, "EXIF orientation" },
        { ustring("IPTC:Keywords"),          TypeDesc::STRING,        MetadataCompatPolicy::Keep,  false, "IPTC keyword list (string values)" },
        { ustring("GPS:Latitude"),           TypeDesc(TypeDesc::FLOAT, 3), MetadataCompatPolicy::Coerce, false, "GPS latitude degrees/minutes/seconds" },
        { ustring("GPS:Longitude"),          TypeDesc(TypeDesc::FLOAT, 3), MetadataCompatPolicy::Coerce, false, "GPS longitude degrees/minutes/seconds" },
        { ustring("GPS:Altitude"),           TypeDesc::FLOAT,         MetadataCompatPolicy::Coerce, false, "GPS altitude" },
        { ustring("GPS:TimeStamp"),          TypeDesc(TypeDesc::FLOAT, 3), MetadataCompatPolicy::Coerce, false, "GPS timestamp hours/minutes/seconds" },
    };
    // clang-format on
    return table;
}

}  // namespace


const char*
metadata_compat_action_name(MetadataCompatAction action) noexcept
{
    switch (action) {
    case MetadataCompatAction::Ok: return "ok";
    case MetadataCompatAction::Coerced: return "coerced";
    case MetadataCompatAction::Degraded: return "degraded";
    case MetadataCompatAction::SkippedUnknown: return "skipped-unknown";
    case MetadataCompatAction::Missing: return "missing";
    case MetadataCompatAction::NestedChanged: return "nested-changed";
    }
    return "unknown";
}


std::string
MetadataCompatRow::expected_type_name() const
{
    return expected_type.basetype == TypeDesc::UNKNOWN
               ? std::string("-")
               : std::string(expected_type.c_str());
}

std::string
MetadataCompatRow::actual_type_name() const
{
    return actual_type.basetype == TypeDesc::UNKNOWN
               ? std::string("-")
               : std::string(actual_type.c_str());
}

const char*
MetadataCompatRow::action_name() const noexcept
{
    return metadata_compat_action_name(action);
}


bool
MetadataCompatCounts::has_issues() const noexcept
{
    return coerced || degraded || skipped_unknown || missing || nested_changed;
}


MetadataCompatCounts
MetadataCompatReport::counts() const
{
    MetadataCompatCounts c;
    c.total = static_cast<int>(rows.size());
    for (const MetadataCompatRow& row : rows) {
        switch (row.action) {
        case MetadataCompatAction::Ok: ++c.ok; break;
        case MetadataCompatAction::Coerced: ++c.coerced; break;
        case MetadataCompatAction::Degraded: ++c.degraded; break;
        case MetadataCompatAction::SkippedUnknown: ++c.skipped_unknown; break;
        case MetadataCompatAction::Missing: ++c.missing; break;
        case MetadataCompatAction::NestedChanged: ++c.nested_changed; break;
        }
    }
    return c;
}

const MetadataCompatRow*
MetadataCompatReport::find(string_view field) const
{
    for (const MetadataCompatRow& row : rows)
        if (row.field == field)
            return &row;
    return nullptr;
}

std::string
MetadataCompatReport::table_text() const
{
    const char* h_field  = "Field";
    const char* h_exp    = "Expected Type";
    const char* h_actual = "Actual Type";
    const char* h_handle = "Handling";
    const char* h_detail = "Detail";

    size_t w_field = std::strlen(h_field);
    size_t w_exp   = std::strlen(h_exp);
    size_t w_act   = std::strlen(h_actual);
    size_t w_hand  = std::strlen(h_handle);
    for (const MetadataCompatRow& row : rows) {
        w_field = std::max(w_field, row.field.length());
        w_exp   = std::max(w_exp, row.expected_type_name().size());
        w_act   = std::max(w_act, row.actual_type_name().size());
        w_hand  = std::max(w_hand, std::strlen(row.action_name()));
    }

    std::string text;
    text += Strutil::fmt::format("{:<{}}  {:<{}}  {:<{}}  {:<{}}  {}\n",
                                 h_field, w_field, h_exp, w_exp, h_actual,
                                 w_act, h_handle, w_hand, h_detail);
    text += std::string(w_field + 2 + w_exp + 2 + w_act + 2 + w_hand, '-');
    text += "\n";
    for (const MetadataCompatRow& row : rows) {
        text += Strutil::fmt::format("{:<{}}  {:<{}}  {:<{}}  {:<{}}  {}\n",
                                     row.field.c_str(), w_field,
                                     row.expected_type_name(), w_exp,
                                     row.actual_type_name(), w_act,
                                     row.action_name(), w_hand, row.detail);
    }
    return text;
}

std::string
MetadataCompatReport::json() const
{
    MetadataCompatCounts c = counts();
    std::string j;
    j += "{\n";
    j += "  \"format\": \"oiio-metadata-compat-report-1\",\n";
    j += Strutil::fmt::format("  \"total\": {},\n", c.total);
    j += "  \"counts\": {\n";
    j += Strutil::fmt::format("    \"ok\": {},\n", c.ok);
    j += Strutil::fmt::format("    \"coerced\": {},\n", c.coerced);
    j += Strutil::fmt::format("    \"degraded\": {},\n", c.degraded);
    j += Strutil::fmt::format("    \"skipped_unknown\": {},\n",
                              c.skipped_unknown);
    j += Strutil::fmt::format("    \"missing\": {},\n", c.missing);
    j += Strutil::fmt::format("    \"nested_changed\": {}\n", c.nested_changed);
    j += "  },\n";
    j += "  \"rows\": [\n";
    for (size_t i = 0; i < rows.size(); ++i) {
        const MetadataCompatRow& row = rows[i];
        j += "    {\n";
        j += Strutil::fmt::format("      \"field\": \"{}\",\n",
                                  json_escape(row.field.c_str()));
        j += Strutil::fmt::format("      \"expected_type\": \"{}\",\n",
                                  json_escape(row.expected_type_name()));
        j += Strutil::fmt::format("      \"actual_type\": \"{}\",\n",
                                  json_escape(row.actual_type_name()));
        j += Strutil::fmt::format("      \"action\": \"{}\",\n",
                                  row.action_name());
        j += Strutil::fmt::format("      \"detail\": \"{}\"\n",
                                  json_escape(row.detail));
        j += "    }";
        j += (i + 1 < rows.size()) ? ",\n" : "\n";
    }
    j += "  ]\n";
    j += "}\n";
    return j;
}

std::string
MetadataCompatReport::summary_text() const
{
    MetadataCompatCounts c = counts();
    std::string s = Strutil::fmt::format("{} metadata field{} judged", c.total,
                                         c.total == 1 ? "" : "s");
    struct Category {
        int count;
        const char* label;
    };
    const Category categories[] = {
        { c.ok, "ok" },
        { c.coerced, "coerced" },
        { c.degraded, "degraded" },
        { c.skipped_unknown, "skipped-unknown" },
        { c.missing, "missing" },
        { c.nested_changed, "nested-changed" },
    };
    for (const Category& cat : categories)
        if (cat.count)
            s += Strutil::fmt::format(", {} {}", cat.count, cat.label);
    return s;
}


MetadataCompatSchema::MetadataCompatSchema()
{
    m_fields = builtin_field_table();
    reindex();
}

MetadataCompatSchema::MetadataCompatSchema(
    std::vector<MetadataCompatField> fields)
    : m_fields(std::move(fields))
{
    reindex();
}

void
MetadataCompatSchema::reindex()
{
    m_index.clear();
    m_index.reserve(m_fields.size() * 2 + 1);
    for (size_t i = 0; i < m_fields.size(); ++i)
        m_index.emplace(m_fields[i].name, i);
}

void
MetadataCompatSchema::add(MetadataCompatField field)
{
    auto it = m_index.find(field.name);
    if (it != m_index.end())
        m_fields[it->second] = std::move(field);
    else {
        m_fields.push_back(std::move(field));
        reindex();
    }
}

const MetadataCompatField*
MetadataCompatSchema::find(string_view name) const
{
    auto it = m_index.find(ustring(name));
    return it == m_index.end() ? nullptr : &m_fields[it->second];
}

const std::vector<MetadataCompatField>&
MetadataCompatSchema::fields() const noexcept
{
    return m_fields;
}

const MetadataCompatSchema&
MetadataCompatSchema::builtin()
{
    static const MetadataCompatSchema instance(builtin_field_table());
    return instance;
}

bool
MetadataCompatSchema::load_file(string_view filename,
                                MetadataCompatSchema& schema,
                                std::string* error)
{
    std::string contents;
    if (!Filesystem::read_text_file(filename, contents)) {
        if (error)
            *error = Strutil::fmt::format("cannot read schema file \"{}\"",
                                          filename);
        return false;
    }

    std::vector<MetadataCompatField> fields;
    std::vector<std::string> lines = Strutil::splits(contents, "\n");
    for (size_t line_no = 0; line_no < lines.size(); ++line_no) {
        std::string line = lines[line_no];
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::vector<string_view> tokens = Strutil::splitsv(line);
        if (tokens.empty() || tokens[0][0] == '#')
            continue;
        if (tokens.size() < 2) {
            if (error)
                *error = Strutil::fmt::format(
                    "{}:{}: expected at least 'name expected_type'", filename,
                    line_no + 1);
            return false;
        }

        MetadataCompatField field;
        field.name          = ustring(tokens[0]);
        field.expected_type = TypeDesc(tokens[1]);
        if (field.expected_type.basetype == TypeDesc::UNKNOWN
            && tokens[1] != "unknown") {
            if (error)
                *error = Strutil::fmt::format("{}:{}: unrecognized type \"{}\"",
                                              filename, line_no + 1, tokens[1]);
            return false;
        }

        field.policy = MetadataCompatPolicy::Coerce;
        if (tokens.size() >= 3) {
            if (tokens[2] == "exact")
                field.policy = MetadataCompatPolicy::Exact;
            else if (tokens[2] == "keep")
                field.policy = MetadataCompatPolicy::Keep;
            else if (tokens[2] == "coerce")
                field.policy = MetadataCompatPolicy::Coerce;
            else {
                if (error)
                    *error = Strutil::fmt::format(
                        "{}:{}: unknown policy \"{}\" (expected coerce|keep|exact)",
                        filename, line_no + 1, tokens[2]);
                return false;
            }
        }

        field.required = false;
        if (tokens.size() >= 4) {
            string_view req = tokens[3];
            field.required  = req == "1" || req == "true" || req == "yes";
            if (!field.required && req != "0" && req != "false"
                && req != "no") {
                if (error)
                    *error = Strutil::fmt::format(
                        "{}:{}: required flag must be 0/1/true/false", filename,
                        line_no + 1);
                return false;
            }
        }
        fields.push_back(std::move(field));
    }

    for (MetadataCompatField& field : fields)
        schema.add(std::move(field));
    return true;
}


MetadataCompatReader::MetadataCompatReader()
    : m_schema(MetadataCompatSchema::builtin())
{
}

MetadataCompatReader::MetadataCompatReader(MetadataCompatSchema schema)
    : m_schema(std::move(schema))
{
}

MetadataCompatReport
MetadataCompatReader::inspect(const ParamValueList& metadata,
                              ParamValueList* normalized) const
{
    MetadataCompatReport report;
    ParamValueList normalized_list;
    std::unordered_set<ustring> seen;
    seen.reserve(metadata.size() * 2 + m_schema.fields().size() + 1);
    report.rows.reserve(metadata.size() + m_schema.fields().size());

    for (const ParamValue& pv : metadata) {
        ustring name                     = pv.name();
        const MetadataCompatField* field = m_schema.find(
            string_view(name.c_str()));

        MetadataCompatRow row;
        row.field       = name;
        row.actual_type = pv.type();

        if (!field) {
            row.expected_type = TypeDesc();
            row.action        = MetadataCompatAction::SkippedUnknown;
            row.detail        = "field is not in the compatibility schema; "
                                "skipped in the normalized metadata";
            report.rows.push_back(std::move(row));
            if (!m_options.skip_unknown)
                normalized_list.push_back(pv);
            continue;
        }

        seen.insert(name);
        row.expected_type        = field->expected_type;
        const TypeDesc& expected = field->expected_type;
        const TypeDesc& actual   = pv.type();

        if (type_family_match(expected, actual)) {
            row.action = MetadataCompatAction::Ok;
            report.rows.push_back(std::move(row));
            normalized_list.push_back(pv);
            continue;
        }

        if (field->policy == MetadataCompatPolicy::Keep) {
            row.action = MetadataCompatAction::Ok;
            row.detail = Strutil::fmt::format(
                "policy keeps any type (expected {}, actual {})",
                expected.c_str(), actual.c_str());
            report.rows.push_back(std::move(row));
            normalized_list.push_back(pv);
            continue;
        }

        if (field->policy == MetadataCompatPolicy::Exact
            || !m_options.coerce_types) {
            row.action = MetadataCompatAction::Degraded;
            row.detail = Strutil::fmt::format(
                "type mismatch: expected {}, actual {}; original value "
                "retained",
                expected.c_str(), actual.c_str());
            report.rows.push_back(std::move(row));
            normalized_list.push_back(pv);
            continue;
        }

        // A different component count means the nested/array structure changed.
        if (expected.basevalues() != actual.basevalues()) {
            ParamValue reshaped;
            std::string note;
            if (m_options.reshape_nested
                && reshape_structure(pv, expected, reshaped, note)) {
                row.action = MetadataCompatAction::NestedChanged;
                row.detail = note;
                report.rows.push_back(std::move(row));
                normalized_list.push_back(std::move(reshaped));
                continue;
            }
            row.action = MetadataCompatAction::Degraded;
            row.detail = Strutil::fmt::format(
                "nested structure changed (expected {}, actual {}); no safe "
                "reshape; original value retained",
                expected.c_str(), actual.c_str());
            report.rows.push_back(std::move(row));
            normalized_list.push_back(pv);
            continue;
        }

        // Same shape: try a safe scalar/aggregate type conversion.
        ParamValue converted;
        std::string note;
        if (coerce_value(pv, expected, converted, note)) {
            row.action = MetadataCompatAction::Coerced;
            row.detail = note;
            report.rows.push_back(std::move(row));
            normalized_list.push_back(std::move(converted));
        } else {
            row.action = MetadataCompatAction::Degraded;
            row.detail = Strutil::fmt::format(
                "type mismatch: expected {}, actual {}; no safe conversion; "
                "original value retained",
                expected.c_str(), actual.c_str());
            report.rows.push_back(std::move(row));
            normalized_list.push_back(pv);
        }
    }

    if (m_options.report_missing) {
        for (const MetadataCompatField& field : m_schema.fields()) {
            if (!field.required)
                continue;
            ustring field_name(field.name);
            if (seen.find(field_name) != seen.end())
                continue;
            MetadataCompatRow row;
            row.field         = field_name;
            row.expected_type = field.expected_type;
            row.actual_type   = TypeDesc();
            row.action        = MetadataCompatAction::Missing;
            row.detail        = "required field absent from the metadata "
                                "(deleted or renamed by the newer writer)";
            report.rows.push_back(std::move(row));
        }
    }

    std::sort(report.rows.begin(), report.rows.end(),
              [](const MetadataCompatRow& a, const MetadataCompatRow& b) {
                  return string_view(a.field.c_str())
                         < string_view(b.field.c_str());
              });

    if (normalized)
        *normalized = std::move(normalized_list);
    return report;
}

MetadataCompatReport
MetadataCompatReader::inspect(const ImageSpec& spec,
                              ImageSpec* normalized_spec) const
{
    if (normalized_spec)
        *normalized_spec = spec;
    ParamValueList* normalized_attribs = normalized_spec
                                             ? &normalized_spec->extra_attribs
                                             : nullptr;
    return inspect(spec.extra_attribs, normalized_attribs);
}

MetadataCompatReport
MetadataCompatReader::inspect_file(string_view filename,
                                   ImageSpec* normalized_spec,
                                   std::string* error) const
{
    auto input = ImageInput::open(filename);
    if (!input) {
        std::string err = OIIO::geterror();
        if (error)
            *error = err;
        return MetadataCompatReport {};
    }
    ImageSpec spec = input->spec();
    return inspect(spec, normalized_spec);
}

OIIO_NAMESPACE_END
