// Copyright Contributors to the OpenImageIO project.
// SPDX-License-Identifier: Apache-2.0
// https://github.com/AcademySoftwareFoundation/OpenImageIO


/// \file
///
/// Metadata backward-compatible reading and compatibility reporting.
///
/// A newer writer may add metadata fields, change the type of an existing
/// field, remove a field, or reshape a nested/array structure. An older
/// reader that assumes the legacy metadata contract can fail or exit. This
/// module adds a table-driven compatibility pass performed at read time:
///
///     field - expected type - actual type - handling
///
/// Every metadata entry is judged against a schema table. Unknown fields are
/// skipped, type mismatches are safely coerced or gracefully degraded,
/// required-but-missing fields are reported, and changed nested structures
/// are reshaped on a best-effort basis. A MetadataCompatReport holds one
/// row per judgment and renders as a text table or JSON.

#pragma once

#include <OpenImageIO/export.h>
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/string_view.h>
#include <OpenImageIO/typedesc.h>
#include <OpenImageIO/ustring.h>

#include <cstdint>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>


OIIO_NAMESPACE_BEGIN

/// How the compatibility reader handled one metadata field.
enum class MetadataCompatAction : std::uint8_t {
    Ok = 0,          ///< The observed field matches the schema expectation.
    Coerced,         ///< Type mismatch safely converted to the expected type.
    Degraded,        ///< Mismatch could not be converted; original retained.
    SkippedUnknown,  ///< Field is not in the schema; skipped in normalized output.
    Missing,         ///< A required schema field is absent from the metadata.
    NestedChanged,  ///< Array/aggregate/nested shape changed; best-effort reshape.
};

/// Stable short token for an action, used in tables and JSON.
OIIO_API const char*
metadata_compat_action_name(MetadataCompatAction action) noexcept;

/// Stream the stable action token (useful for diagnostics and test output).
inline std::ostream&
operator<<(std::ostream& os, MetadataCompatAction action)
{
    return os << metadata_compat_action_name(action);
}

/// One row of the compatibility table: the four required columns plus detail.
struct OIIO_API MetadataCompatRow {
    ustring field;           ///< Field name (dotted paths for nested).
    TypeDesc expected_type;  ///< Schema type; UNKNOWN for unknown fields.
    TypeDesc actual_type;    ///< Type found; UNKNOWN when the field is missing.
    MetadataCompatAction action
        = MetadataCompatAction::Ok;  ///< Decision made at read time.
    std::string detail;              ///< Human-readable explanation.

    /// Type name for the expected column ("-" when the type is UNKNOWN).
    std::string expected_type_name() const;
    /// Type name for the actual column ("-" when the type is UNKNOWN).
    std::string actual_type_name() const;
    /// Action token for the handling column.
    const char* action_name() const noexcept;
};

/// Aggregate counts of report rows by action.
struct OIIO_API MetadataCompatCounts {
    int total           = 0;
    int ok              = 0;
    int coerced         = 0;
    int degraded        = 0;
    int skipped_unknown = 0;
    int missing         = 0;
    int nested_changed  = 0;

    /// True if at least one row was not a plain Ok.
    bool has_issues() const noexcept;
};

/// Result of a compatibility pass: one table row per judged field.
struct OIIO_API MetadataCompatReport {
    std::vector<MetadataCompatRow> rows;

    /// Count rows by action.
    MetadataCompatCounts counts() const;

    /// Find the first row for an exact field name, or nullptr if absent.
    const MetadataCompatRow* find(string_view field) const;

    /// Render the "field / expected type / actual type / handling" table.
    std::string table_text() const;

    /// Render the report as JSON.
    std::string json() const;

    /// One-line summary of the counts.
    std::string summary_text() const;
};

/// Policy for a schema field whose observed type or shape differs.
enum class MetadataCompatPolicy : std::uint8_t {
    Coerce = 0,  ///< Convert safely to the expected type; otherwise degrade.
    Keep,        ///< Accept any type and retain the value untouched.
    Exact,       ///< Require the expected type family; otherwise degrade.
};

/// Stream the policy token (useful for diagnostics and test output).
inline std::ostream&
operator<<(std::ostream& os, MetadataCompatPolicy policy)
{
    switch (policy) {
    case MetadataCompatPolicy::Coerce: return os << "coerce";
    case MetadataCompatPolicy::Keep: return os << "keep";
    case MetadataCompatPolicy::Exact: return os << "exact";
    }
    return os << static_cast<int>(policy);
}

/// One entry of the field / expected-type table.
struct OIIO_API MetadataCompatField {
    ustring name;            ///< Canonical metadata field name.
    TypeDesc expected_type;  ///< Expected type (may be array/aggregate).
    MetadataCompatPolicy policy = MetadataCompatPolicy::Coerce;
    bool required               = false;    ///< Absence is reported as Missing.
    const char* description     = nullptr;  ///< Optional ASCII description.
};

/// The table that drives read-time compatibility judgments.
class OIIO_API MetadataCompatSchema {
public:
    MetadataCompatSchema();
    explicit MetadataCompatSchema(std::vector<MetadataCompatField> fields);

    /// Append a field, replacing an existing entry with the same name.
    void add(MetadataCompatField field);

    /// Look up a field by case-sensitive name, or nullptr.
    const MetadataCompatField* find(string_view name) const;

    /// All table entries in insertion order.
    const std::vector<MetadataCompatField>& fields() const noexcept;

    /// The built-in canonical table covering common OIIO/EXIF/IPTC/GPS fields.
    static const MetadataCompatSchema& builtin();

    /// Load a table from a text file. Lines are whitespace-separated:
    /// `name expected_type [policy] [required]`; blank lines and lines
    /// starting with `#` are ignored. Returns false and sets `error` (if
    /// non-null) when a line is malformed.
    static bool load_file(string_view filename, MetadataCompatSchema& schema,
                          std::string* error = nullptr);

private:
    void reindex();
    std::vector<MetadataCompatField> m_fields;
    std::unordered_map<ustring, std::size_t> m_index;
};

/// Options controlling a compatibility pass.
struct OIIO_API MetadataCompatOptions {
    bool skip_unknown = true;  ///< Drop unknown fields from normalized output.
    bool coerce_types = true;  ///< Apply safe type coercions.
    bool reshape_nested = true;  ///< Best-effort reshape of changed structures.
    bool report_missing = true;  ///< Report required fields that are absent.
};

/// Table-driven backward-compatible metadata reader.
class OIIO_API MetadataCompatReader {
public:
    /// Construct with the built-in schema and default options.
    MetadataCompatReader();

    /// Construct with a custom schema table.
    explicit MetadataCompatReader(MetadataCompatSchema schema);

    const MetadataCompatSchema& schema() const noexcept { return m_schema; }
    void set_options(MetadataCompatOptions options) noexcept
    {
        m_options = options;
    }
    const MetadataCompatOptions& options() const noexcept { return m_options; }

    /// Judge every entry of `metadata` against the table at read time.
    /// If `normalized` is non-null, it receives a backward-compatible copy:
    /// unknown fields are skipped, safe coercions and reshapes are applied,
    /// and unconvertible values are retained.
    MetadataCompatReport inspect(const ParamValueList& metadata,
                                 ParamValueList* normalized = nullptr) const;

    /// Convenience overload for an ImageSpec (inspects `spec.extra_attribs`).
    /// If `normalized_spec` is non-null, it receives a copy of `spec` whose
    /// extra attributes are normalized.
    MetadataCompatReport inspect(const ImageSpec& spec,
                                 ImageSpec* normalized_spec = nullptr) const;

    /// Open an image with ImageInput and inspect its first subimage spec.
    /// On open failure returns an empty report and sets `error` (if given)
    /// and the OIIO global error.
    MetadataCompatReport inspect_file(string_view filename,
                                      ImageSpec* normalized_spec = nullptr,
                                      std::string* error = nullptr) const;

private:
    MetadataCompatSchema m_schema;
    MetadataCompatOptions m_options;
};

OIIO_NAMESPACE_END
