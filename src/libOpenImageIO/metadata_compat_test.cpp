// Copyright Contributors to the OpenImageIO project.
// SPDX-License-Identifier: Apache-2.0
// https://github.com/AcademySoftwareFoundation/OpenImageIO

#include <cstdio>
#include <string>
#include <vector>

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/metadata_compat.h>
#include <OpenImageIO/strutil.h>
#include <OpenImageIO/timer.h>
#include <OpenImageIO/unittest.h>

using namespace OIIO;


namespace {

const MetadataCompatRow*
row_for(const MetadataCompatReport& report, const char* field)
{
    const MetadataCompatRow* row = report.find(field);
    OIIO_CHECK_ASSERT(row != nullptr);
    return row;
}

ParamValueList
boundary_metadata()
{
    ParamValueList params;
    // Unknown field added by a newer writer.
    params.attribute("Future:NewField", "brand-new-value");
    params.attribute("Future:Count", 42);
    // Known field whose type changed: string expected, int present.
    params.attribute("Artist", 12345);
    // Known field whose type changed: int expected, numeric string present.
    params.attribute("Orientation", "6");
    // Known field whose type changed: float expected, int present.
    params.attribute("XResolution", 72);
    // Unconvertible type mismatch: int expected, non-numeric string present.
    params.attribute("Model", "not-a-number");
    // Nested structure change: float[3] expected, single float present.
    params.attribute("GPS:Latitude", 31.5f);
    // A matching field for the built-in schema.
    params.attribute("Software", "OpenImageIO test");
    return params;
}

MetadataCompatSchema
boundary_schema()
{
    return MetadataCompatSchema(std::vector<MetadataCompatField> {
        { ustring("Artist"), TypeDesc::STRING, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("Orientation"), TypeDesc::INT, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("XResolution"), TypeDesc::FLOAT, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("Model"), TypeDesc::INT, MetadataCompatPolicy::Coerce, false,
          nullptr },
        { ustring("Software"), TypeDesc::STRING, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("GPS:Latitude"), TypeDesc(TypeDesc::FLOAT, 3),
          MetadataCompatPolicy::Coerce, false, nullptr },
        // Required field that the boundary metadata deliberately omits:
        // this is the "field deleted" case.
        { ustring("LegacyRequired"), TypeDesc::STRING,
          MetadataCompatPolicy::Coerce, true, nullptr },
    });
}

}  // namespace


static void
test_builtin_table_structure()
{
    const MetadataCompatSchema& schema = MetadataCompatSchema::builtin();
    OIIO_CHECK_GT(schema.fields().size(), 10);
    for (const MetadataCompatField& field : schema.fields()) {
        OIIO_CHECK_ASSERT(!field.name.empty());
        OIIO_CHECK_NE(field.expected_type.basetype, TypeDesc::UNKNOWN);
    }

    MetadataCompatReader reader;
    ParamValueList params;
    params.attribute("Artist", "Pixar");
    params.attribute("Orientation", 6);
    MetadataCompatReport report = reader.inspect(params);
    OIIO_CHECK_EQUAL(report.rows.size(), 2);

    // The report table must carry the four required columns conceptually:
    // field, expected type, actual type, handling action.
    const MetadataCompatRow* artist = row_for(report, "Artist");
    if (artist) {
        OIIO_CHECK_EQUAL(artist->expected_type, TypeDesc::STRING);
        OIIO_CHECK_EQUAL(artist->actual_type, TypeDesc::STRING);
        OIIO_CHECK_EQUAL(artist->action, MetadataCompatAction::Ok);
        OIIO_CHECK_EQUAL(artist->expected_type_name(), std::string("string"));
        OIIO_CHECK_EQUAL(artist->actual_type_name(), std::string("string"));
        OIIO_CHECK_EQUAL(std::string(artist->action_name()), "ok");
    }

    std::string table = report.table_text();
    OIIO_CHECK_ASSERT(table.find("Field") != std::string::npos);
    OIIO_CHECK_ASSERT(table.find("Expected Type") != std::string::npos);
    OIIO_CHECK_ASSERT(table.find("Actual Type") != std::string::npos);
    OIIO_CHECK_ASSERT(table.find("Handling") != std::string::npos);
    OIIO_CHECK_ASSERT(table.find("Artist") != std::string::npos);
    OIIO_CHECK_ASSERT(table.find("ok") != std::string::npos);

    std::string json = report.json();
    OIIO_CHECK_ASSERT(json.find("\"rows\"") != std::string::npos);
    OIIO_CHECK_ASSERT(json.find("\"action\": \"ok\"") != std::string::npos);
    OIIO_CHECK_ASSERT(report.summary_text().find("2 metadata fields")
                      != std::string::npos);
}


static void
test_unknown_fields_skipped()
{
    MetadataCompatReader reader(boundary_schema());
    ParamValueList normalized;
    MetadataCompatReport report = reader.inspect(boundary_metadata(),
                                                 &normalized);

    const MetadataCompatRow* unknown = row_for(report, "Future:NewField");
    if (unknown) {
        OIIO_CHECK_EQUAL(unknown->action, MetadataCompatAction::SkippedUnknown);
        OIIO_CHECK_EQUAL(unknown->expected_type.basetype, TypeDesc::UNKNOWN);
        OIIO_CHECK_EQUAL(unknown->actual_type, TypeDesc::STRING);
        OIIO_CHECK_EQUAL(std::string(unknown->action_name()),
                         "skipped-unknown");
    }
    const MetadataCompatRow* count = row_for(report, "Future:Count");
    if (count)
        OIIO_CHECK_EQUAL(count->action, MetadataCompatAction::SkippedUnknown);

    // Default policy: unknown fields are absent from the normalized list.
    OIIO_CHECK_ASSERT(normalized.find("Future:NewField") == normalized.end());
    OIIO_CHECK_ASSERT(normalized.find("Future:Count") == normalized.end());
    // Known fields survive normalization.
    OIIO_CHECK_ASSERT(normalized.find("Artist") != normalized.end());

    // Opting to keep unknown fields retains them in the normalized list.
    MetadataCompatOptions options;
    options.skip_unknown = false;
    reader.set_options(options);
    ParamValueList kept;
    MetadataCompatReport kept_report = reader.inspect(boundary_metadata(),
                                                      &kept);
    OIIO_CHECK_ASSERT(kept.find("Future:NewField") != kept.end());
    OIIO_CHECK_EQUAL(kept_report.counts().skipped_unknown, 2);
}


static void
test_type_mismatch_coercion_and_degrade()
{
    MetadataCompatReader reader(boundary_schema());
    ParamValueList normalized;
    MetadataCompatReport report = reader.inspect(boundary_metadata(),
                                                 &normalized);

    // int -> string: safe coercion, normalized value has the expected type.
    const MetadataCompatRow* artist = row_for(report, "Artist");
    if (artist) {
        OIIO_CHECK_EQUAL(artist->action, MetadataCompatAction::Coerced);
        OIIO_CHECK_EQUAL(artist->expected_type, TypeDesc::STRING);
        OIIO_CHECK_EQUAL(artist->actual_type, TypeDesc::INT);
        OIIO_CHECK_EQUAL(std::string(artist->action_name()), "coerced");
    }
    const ParamValue* artist_pv = normalized.find_pv("Artist");
    OIIO_CHECK_ASSERT(artist_pv != nullptr);
    if (artist_pv) {
        OIIO_CHECK_EQUAL(artist_pv->type(), TypeDesc::STRING);
        OIIO_CHECK_EQUAL(artist_pv->get_string(), std::string("12345"));
    }

    // numeric string -> int: strict parse succeeds.
    const MetadataCompatRow* orientation = row_for(report, "Orientation");
    if (orientation) {
        OIIO_CHECK_EQUAL(orientation->action, MetadataCompatAction::Coerced);
        OIIO_CHECK_EQUAL(orientation->expected_type, TypeDesc::INT);
        OIIO_CHECK_EQUAL(orientation->actual_type, TypeDesc::STRING);
    }
    const ParamValue* orient_pv = normalized.find_pv("Orientation");
    if (orient_pv) {
        OIIO_CHECK_EQUAL(orient_pv->type(), TypeDesc::INT);
        OIIO_CHECK_EQUAL(orient_pv->get_int(), 6);
    }

    // int -> float: numeric widening coercion.
    const MetadataCompatRow* xres = row_for(report, "XResolution");
    if (xres) {
        OIIO_CHECK_EQUAL(xres->action, MetadataCompatAction::Coerced);
        OIIO_CHECK_EQUAL(xres->expected_type, TypeDesc::FLOAT);
    }
    const ParamValue* xres_pv = normalized.find_pv("XResolution");
    if (xres_pv) {
        OIIO_CHECK_EQUAL(xres_pv->type(), TypeDesc::FLOAT);
        OIIO_CHECK_EQUAL_THRESH(xres_pv->get_float(), 72.0f, 1e-6f);
    }

    // Non-numeric string -> int: no safe conversion, degrade by retaining.
    const MetadataCompatRow* model = row_for(report, "Model");
    if (model) {
        OIIO_CHECK_EQUAL(model->action, MetadataCompatAction::Degraded);
        OIIO_CHECK_EQUAL(std::string(model->action_name()), "degraded");
    }
    const ParamValue* model_pv = normalized.find_pv("Model");
    OIIO_CHECK_ASSERT(model_pv != nullptr);
    if (model_pv) {
        OIIO_CHECK_EQUAL(model_pv->type(), TypeDesc::STRING);
        OIIO_CHECK_EQUAL(model_pv->get_string(), std::string("not-a-number"));
    }

    MetadataCompatCounts counts = report.counts();
    OIIO_CHECK_GE(counts.coerced, 3);
    OIIO_CHECK_GE(counts.degraded, 1);
    OIIO_CHECK_ASSERT(counts.has_issues());

    // JSON report exposes the same table decisions.
    std::string json = report.json();
    OIIO_CHECK_ASSERT(json.find("\"action\": \"coerced\"")
                      != std::string::npos);
    OIIO_CHECK_ASSERT(json.find("\"action\": \"degraded\"")
                      != std::string::npos);
    OIIO_CHECK_ASSERT(json.find("\"action\": \"skipped-unknown\"")
                      != std::string::npos);
}


static void
test_deleted_required_field()
{
    MetadataCompatReader reader(boundary_schema());
    MetadataCompatReport report = reader.inspect(boundary_metadata());

    // LegacyRequired is declared required and is not present in the metadata:
    // the newer writer deleted it.
    const MetadataCompatRow* missing = row_for(report, "LegacyRequired");
    if (missing) {
        OIIO_CHECK_EQUAL(missing->action, MetadataCompatAction::Missing);
        OIIO_CHECK_EQUAL(missing->expected_type, TypeDesc::STRING);
        OIIO_CHECK_EQUAL(missing->actual_type.basetype, TypeDesc::UNKNOWN);
        OIIO_CHECK_EQUAL(missing->actual_type_name(), std::string("-"));
        OIIO_CHECK_EQUAL(std::string(missing->action_name()), "missing");
    }
    OIIO_CHECK_EQUAL(report.counts().missing, 1);

    // When the field is present again, no Missing row is produced.
    ParamValueList params = boundary_metadata();
    params.attribute("LegacyRequired", "still-here");
    MetadataCompatReport again = reader.inspect(params);
    OIIO_CHECK_EQUAL(again.counts().missing, 0);
    const MetadataCompatRow* present = row_for(again, "LegacyRequired");
    if (present)
        OIIO_CHECK_EQUAL(present->action, MetadataCompatAction::Ok);

    // Disabling missing reporting suppresses the row.
    MetadataCompatOptions options;
    options.report_missing = false;
    reader.set_options(options);
    MetadataCompatReport no_missing = reader.inspect(boundary_metadata());
    OIIO_CHECK_EQUAL(no_missing.counts().missing, 0);
    OIIO_CHECK_ASSERT(no_missing.find("LegacyRequired") == nullptr);
}


static void
test_nested_structure_change()
{
    MetadataCompatReader reader(boundary_schema());
    ParamValueList normalized;
    MetadataCompatReport report = reader.inspect(boundary_metadata(),
                                                 &normalized);

    // GPS:Latitude is expected as float[3] (degrees/minutes/seconds) but
    // the newer writer emits a single scalar float: nested shape changed.
    const MetadataCompatRow* gps = row_for(report, "GPS:Latitude");
    if (gps) {
        OIIO_CHECK_EQUAL(gps->action, MetadataCompatAction::NestedChanged);
        OIIO_CHECK_EQUAL(gps->expected_type, TypeDesc(TypeDesc::FLOAT, 3));
        OIIO_CHECK_EQUAL(gps->actual_type, TypeDesc::FLOAT);
        OIIO_CHECK_EQUAL(std::string(gps->action_name()), "nested-changed");
    }
    const ParamValue* gps_pv = normalized.find_pv("GPS:Latitude");
    OIIO_CHECK_ASSERT(gps_pv != nullptr);
    if (gps_pv) {
        OIIO_CHECK_EQUAL(gps_pv->type(), TypeDesc(TypeDesc::FLOAT, 3));
        const float* components = gps_pv->as_cspan<float>().data();
        OIIO_CHECK_EQUAL_THRESH(components[0], 31.5f, 1e-6f);
        OIIO_CHECK_EQUAL_THRESH(components[1], 0.0f, 1e-6f);
        OIIO_CHECK_EQUAL_THRESH(components[2], 0.0f, 1e-6f);
    }

    // A shorter array (float[2] vs expected float[3]) is reshaped and the
    // missing trailing component is zero-filled.
    ParamValueList short_array;
    float two[2] = { 1.0f, 2.0f };
    short_array.attribute("GPS:Latitude", TypeDesc(TypeDesc::FLOAT, 2), 1,
                          cspan<float>(two));
    ParamValueList reshaped;
    MetadataCompatReport r2       = reader.inspect(short_array, &reshaped);
    const MetadataCompatRow* row2 = r2.find("GPS:Latitude");
    OIIO_CHECK_ASSERT(row2 != nullptr);
    if (row2)
        OIIO_CHECK_EQUAL(row2->action, MetadataCompatAction::NestedChanged);
    const ParamValue* pv2 = reshaped.find_pv("GPS:Latitude");
    if (pv2) {
        OIIO_CHECK_EQUAL(pv2->type(), TypeDesc(TypeDesc::FLOAT, 3));
        const float* c = pv2->as_cspan<float>().data();
        OIIO_CHECK_EQUAL_THRESH(c[0], 1.0f, 1e-6f);
        OIIO_CHECK_EQUAL_THRESH(c[1], 2.0f, 1e-6f);
        OIIO_CHECK_EQUAL_THRESH(c[2], 0.0f, 1e-6f);
    }

    // With reshaping disabled the original structured value is retained and
    // the row is degraded rather than reshaped.
    MetadataCompatOptions options;
    options.reshape_nested = false;
    reader.set_options(options);
    ParamValueList retained;
    MetadataCompatReport r3 = reader.inspect(short_array, &retained);
    OIIO_CHECK_EQUAL(r3.find("GPS:Latitude")->action,
                     MetadataCompatAction::Degraded);
    OIIO_CHECK_EQUAL(retained.find_pv("GPS:Latitude")->type(),
                     TypeDesc(TypeDesc::FLOAT, 2));
}


static void
test_image_spec_overload()
{
    MetadataCompatReader reader(boundary_schema());
    ImageSpec spec(16, 16, 3, TypeDesc::UINT8);
    spec.extra_attribs = boundary_metadata();
    ImageSpec normalized;
    MetadataCompatReport report = reader.inspect(spec, &normalized);
    OIIO_CHECK_ASSERT(report.find("Artist") != nullptr);
    OIIO_CHECK_ASSERT(normalized.find_attribute("Future:NewField") == nullptr);
    const ParamValue* artist = normalized.find_attribute("Artist");
    OIIO_CHECK_ASSERT(artist != nullptr);
    if (artist)
        OIIO_CHECK_EQUAL(artist->type(), TypeDesc::STRING);
    // Pixel description fields are untouched.
    OIIO_CHECK_EQUAL(normalized.width, 16);
    OIIO_CHECK_EQUAL(normalized.nchannels, 3);
}


static void
test_schema_file_loading()
{
    std::string dir         = Filesystem::temp_directory_path();
    std::string schema_path = dir + "/oiio_metadata_compat_schema_test.tsv";
    {
        FILE* f = std::fopen(schema_path.c_str(), "wb");
        OIIO_CHECK_ASSERT(f != nullptr);
        if (f) {
            std::fputs("# field expected_type policy required\n", f);
            std::fputs("Title        string  coerce  1\n", f);
            std::fputs("Count        int     exact   0\n", f);
            std::fputs("Tags         string  keep    0\n", f);
            std::fclose(f);
        }
    }

    MetadataCompatSchema schema(std::vector<MetadataCompatField> {});
    std::string error;
    OIIO_CHECK_ASSERT(
        MetadataCompatSchema::load_file(schema_path, schema, &error));
    OIIO_CHECK_EQUAL(schema.fields().size(), 3);
    const MetadataCompatField* title = schema.find("Title");
    OIIO_CHECK_ASSERT(title != nullptr);
    if (title) {
        OIIO_CHECK_EQUAL(title->expected_type, TypeDesc::STRING);
        OIIO_CHECK_ASSERT(title->required);
        OIIO_CHECK_EQUAL(title->policy, MetadataCompatPolicy::Coerce);
    }
    OIIO_CHECK_EQUAL(schema.find("Count")->policy, MetadataCompatPolicy::Exact);
    OIIO_CHECK_EQUAL(schema.find("Tags")->policy, MetadataCompatPolicy::Keep);

    MetadataCompatReader reader(std::move(schema));
    ParamValueList params;
    params.attribute("Count", "seven");  // exact policy + string mismatch
    MetadataCompatReport report = reader.inspect(params);
    OIIO_CHECK_EQUAL(report.counts().missing, 1);  // Title required absent
    const MetadataCompatRow* count = report.find("Count");
    OIIO_CHECK_ASSERT(count != nullptr);
    if (count)
        OIIO_CHECK_EQUAL(count->action, MetadataCompatAction::Degraded);

    // Malformed schema files are reported, not fatal to the process.
    std::string bad_path = dir + "/oiio_metadata_compat_bad_schema.tsv";
    {
        FILE* f = std::fopen(bad_path.c_str(), "wb");
        if (f) {
            std::fputs("OnlyName\n", f);
            std::fclose(f);
        }
    }
    MetadataCompatSchema bad(std::vector<MetadataCompatField> {});
    std::string bad_error;
    OIIO_CHECK_FALSE(
        MetadataCompatSchema::load_file(bad_path, bad, &bad_error));
    OIIO_CHECK_ASSERT(!bad_error.empty());

    std::remove(schema_path.c_str());
    std::remove(bad_path.c_str());
}


static void
test_real_exr_file_roundtrip()
{
    std::string dir  = Filesystem::temp_directory_path();
    std::string path = dir + "/oiio_metadata_compat_test.exr";

    {
        auto out = ImageOutput::create(path);
        OIIO_CHECK_ASSERT(out != nullptr);
        if (!out)
            return;
        ImageSpec spec(8, 8, 3, TypeDesc::UINT8);
        spec.attribute("Artist", 12345);
        spec.attribute("Orientation", "6");
        spec.attribute("Compat:Ratio", 9);
        spec.attribute("GPS:Latitude", 31.5f);
        spec.attribute("Future:NewField", "brand-new");
        OIIO_CHECK_ASSERT(out->open(path, spec));
        std::vector<unsigned char> pixels(size_t(8) * 8 * 3, 128);
        OIIO_CHECK_ASSERT(out->write_image(TypeDesc::UINT8, pixels.data()));
        out->close();
    }

    MetadataCompatSchema schema(std::vector<MetadataCompatField> {
        { ustring("Artist"), TypeDesc::STRING, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("Orientation"), TypeDesc::INT, MetadataCompatPolicy::Coerce,
          false, nullptr },
        { ustring("Compat:Ratio"), TypeDesc::FLOAT,
          MetadataCompatPolicy::Coerce, false, nullptr },
        { ustring("GPS:Latitude"), TypeDesc(TypeDesc::FLOAT, 3),
          MetadataCompatPolicy::Coerce, false, nullptr },
        { ustring("Copyright"), TypeDesc::STRING, MetadataCompatPolicy::Coerce,
          true, nullptr },
    });
    MetadataCompatReader reader(std::move(schema));
    std::string error;
    ImageSpec normalized;
    MetadataCompatReport report = reader.inspect_file(path, &normalized,
                                                      &error);
    OIIO_CHECK_ASSERT(error.empty());

    OIIO_CHECK_EQUAL(row_for(report, "Artist")->action,
                     MetadataCompatAction::Coerced);
    OIIO_CHECK_EQUAL(row_for(report, "Orientation")->action,
                     MetadataCompatAction::Coerced);
    OIIO_CHECK_EQUAL(row_for(report, "Compat:Ratio")->action,
                     MetadataCompatAction::Coerced);
    OIIO_CHECK_EQUAL(row_for(report, "GPS:Latitude")->action,
                     MetadataCompatAction::NestedChanged);
    OIIO_CHECK_EQUAL(row_for(report, "Future:NewField")->action,
                     MetadataCompatAction::SkippedUnknown);
    OIIO_CHECK_EQUAL(row_for(report, "Copyright")->action,
                     MetadataCompatAction::Missing);
    // The normalized spec is a readable legacy-compatible metadata set.
    OIIO_CHECK_ASSERT(normalized.find_attribute("Future:NewField") == nullptr);
    const ParamValue* artist = normalized.find_attribute("Artist");
    OIIO_CHECK_ASSERT(artist != nullptr);
    if (artist)
        OIIO_CHECK_EQUAL(artist->type(), TypeDesc::STRING);

    std::remove(path.c_str());
}


static void
test_performance_10000_images()
{
    // Build 10000 realistic image metadata blocks (the metadata read path of
    // 10000 images) and run the table-driven judgment on every block. The
    // acceptance gate is 500 ms total.
    const int image_count = 10000;
    std::vector<ParamValueList> images(image_count);
    for (int i = 0; i < image_count; ++i) {
        ParamValueList& p = images[i];
        p.attribute("Artist", "Studio");
        p.attribute("Copyright", "Example");
        p.attribute("ImageDescription", "A test image");
        p.attribute("Make", "Camera");
        p.attribute("Model", "Model X");
        p.attribute("Software", "OpenImageIO");
        p.attribute("DateTime", "2026:12:08 00:00:00");
        p.attribute("Compression", "zip");
        p.attribute("ResolutionUnit", "in");
        p.attribute("Orientation", i % 8 + 1);
        p.attribute("XResolution", 72.0f);
        p.attribute("YResolution", 72.0f);
        p.attribute("PixelAspectRatio", 1.0f);
        float gps[3] = { 31.0f, 13.0f, 0.0f };
        p.attribute("GPS:Latitude", TypeDesc(TypeDesc::FLOAT, 3), 1,
                    cspan<float>(gps));
        p.attribute("GPS:Longitude", TypeDesc(TypeDesc::FLOAT, 3), 1,
                    cspan<float>(gps));
        p.attribute("GPS:Altitude", 12.5f);
        p.attribute("Future:NewField", i);  // unknown, type varies
        if (i % 100 == 0)
            p.attribute("Orientation", "6");  // occasional mismatch
    }

    MetadataCompatReader reader;
    int sink = 0;
    Timer timer;
    for (int i = 0; i < image_count; ++i) {
        MetadataCompatReport report = reader.inspect(images[i]);
        sink += report.counts().total;
    }
    double seconds = timer.stop();
    print("metadata compatibility scan: {} images, {} rows, {:.1f} ms "
          "({:.0f} images/s)\n",
          image_count, sink, seconds * 1000.0, image_count / seconds);
    OIIO_CHECK_GT(sink, image_count * 10);
    OIIO_CHECK_LT(seconds, 0.5);
}


int
main(int /*argc*/, char* /*argv*/[])
{
    test_builtin_table_structure();
    test_unknown_fields_skipped();
    test_type_mismatch_coercion_and_degrade();
    test_deleted_required_field();
    test_nested_structure_change();
    test_image_spec_overload();
    test_schema_file_loading();
    test_real_exr_file_roundtrip();
    test_performance_10000_images();

    if (unit_test_failures == 0)
        print("metadata_compat_test: all tests passed\n");
    return unit_test_failures;
}
