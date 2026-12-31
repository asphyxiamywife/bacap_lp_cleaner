#include <ctype.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

#define JSON_LOAD_FLAGS (JSON_DECODE_ANY | JSON_ALLOW_NUL)

#define LAST_LEGACY_FORMAT 64

static char *strip_json_extensions(const char *input, size_t len, size_t *out_len) {
    char *output = malloc(len + 1);
    if (!output) return NULL;

    size_t read = 0;
    size_t write = 0;
    int in_string = 0;
    int escaped = 0;

    while (read < len) {
        char c = input[read];

        if (in_string) {
            if ((unsigned char)c < 0x20) {
                if (escaped) {
                    output[write++] = c == '\t' ? 't' : c == '\r' ? 'r' : 'n';
                    escaped = 0;
                } else {
                    output[write++] = ' ';
                }
                if (c == '\r' && read + 1 < len && input[read + 1] == '\n') read++;
                read++;
                continue;
            }
            output[write++] = c;
            if (escaped) {
                escaped = 0;
            } else if (c == '\\') {
                escaped = 1;
            } else if (c == '"') {
                in_string = 0;
            }
            read++;
            continue;
        }

        if (c == '"') {
            in_string = 1;
            output[write++] = c;
            read++;
            continue;
        }

        if (c == '#' || (c == '/' && read + 1 < len && input[read + 1] == '/')) {
            while (read < len && input[read] != '\n') read++;
            continue;
        }

        if (c == '/' && read + 1 < len && input[read + 1] == '*') {
            read += 2;
            while (read + 1 < len && !(input[read] == '*' && input[read + 1] == '/')) {
                if (input[read] == '\n') output[write++] = '\n';
                read++;
            }
            if (read + 1 < len) read += 2;
            continue;
        }

        if (c == ',') {
            size_t next = read + 1;
            while (next < len && isspace((unsigned char)input[next])) next++;
            if (next < len && (input[next] == '}' || input[next] == ']')) {
                read++;
                continue;
            }
        }

        output[write++] = c;
        read++;
    }

    output[write] = '\0';
    *out_len = write;
    return output;
}

static int ends_json_value(char c) {
    return c == '"' || c == '}' || c == ']' || c == 'e' || c == 'l' ||
           c == 'E' || isdigit((unsigned char)c);
}

static int starts_json_value(char c) {
    return c == '"' || c == '{' || c == '[' || c == '-' || c == 't' ||
           c == 'f' || c == 'n' || isdigit((unsigned char)c);
}

static char *remove_trailing_commas(const char *input, size_t len, size_t *out_len) {
    char *output = malloc(len + 1);
    if (!output) return NULL;

    size_t write = 0;
    int in_string = 0;
    int escaped = 0;
    for (size_t read = 0; read < len; read++) {
        char c = input[read];
        if (in_string) {
            output[write++] = c;
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == '"') in_string = 0;
            continue;
        }
        if (c == '"') {
            in_string = 1;
            output[write++] = c;
            continue;
        }
        if (c == ',') {
            size_t next = read + 1;
            while (next < len && isspace((unsigned char)input[next])) next++;
            if (next < len && (input[next] == '}' || input[next] == ']')) continue;
        }
        output[write++] = c;
    }

    output[write] = '\0';
    *out_len = write;
    return output;
}

/*
 * Recover a common hand-edited JSON error: a missing comma between values on
 * adjacent lines. JSON strings cannot contain literal newlines, so doing this
 * only at line boundaries keeps the repair conservative and deterministic.
 */
static char *insert_missing_commas(const char *input, size_t len, size_t *out_len) {
    char *output = malloc(len * 2 + 1);
    if (!output) return NULL;

    size_t write = 0;
    size_t line_start = 0;
    char previous = '\0';

    while (line_start < len) {
        size_t line_end = line_start;
        while (line_end < len && input[line_end] != '\n') line_end++;

        size_t first = line_start;
        while (first < line_end && isspace((unsigned char)input[first])) first++;
        if (previous && first < line_end && ends_json_value(previous) &&
            starts_json_value(input[first])) {
            output[write++] = ',';
        }

        for (size_t i = line_start; i < line_end; i++) output[write++] = input[i];
        if (line_end < len) output[write++] = '\n';

        size_t last = line_end;
        while (last > line_start && isspace((unsigned char)input[last - 1])) last--;
        if (last > line_start) previous = input[last - 1];
        line_start = line_end + (line_end < len ? 1 : 0);
    }

    output[write] = '\0';
    *out_len = write;
    return output;
}

static int starts_strict_json_value(char c) {
    return c == '"' || c == '{' || c == '[' || c == '-' || c == 't' ||
           c == 'f' || c == 'n' || isdigit((unsigned char)c);
}

/* Repair a missing opening quote on a string value written on one line. */
static char *quote_unquoted_line_values(const char *input, size_t len,
                                        size_t *out_len) {
    char *output = malloc(len * 2 + 1);
    if (!output) return NULL;

    size_t write = 0;
    size_t line_start = 0;
    while (line_start < len) {
        size_t line_end = line_start;
        while (line_end < len && input[line_end] != '\n') line_end++;

        size_t colon = line_end;
        int in_string = 0;
        int escaped = 0;
        for (size_t i = line_start; i < line_end; i++) {
            char c = input[i];
            if (in_string) {
                if (escaped) escaped = 0;
                else if (c == '\\') escaped = 1;
                else if (c == '"') in_string = 0;
            } else if (c == '"') {
                in_string = 1;
            } else if (c == ':') {
                colon = i;
                break;
            }
        }

        size_t value = colon < line_end ? colon + 1 : line_end;
        while (value < line_end && isspace((unsigned char)input[value])) value++;
        int needs_quotes = value < line_end &&
                           !starts_strict_json_value(input[value]);

        if (!needs_quotes) {
            for (size_t i = line_start; i < line_end; i++) output[write++] = input[i];
        } else {
            size_t value_end = line_end;
            while (value_end > value && isspace((unsigned char)input[value_end - 1])) {
                value_end--;
            }
            int has_comma = value_end > value && input[value_end - 1] == ',';
            if (has_comma) value_end--;
            while (value_end > value && isspace((unsigned char)input[value_end - 1])) {
                value_end--;
            }
            while (value_end > value && input[value_end - 1] == '"') value_end--;
            while (value_end > value && isspace((unsigned char)input[value_end - 1])) {
                value_end--;
            }

            for (size_t i = line_start; i < value; i++) output[write++] = input[i];
            output[write++] = '"';
            for (size_t i = value; i < value_end; i++) {
                if (input[i] == '"') output[write++] = '\\';
                output[write++] = input[i];
            }
            output[write++] = '"';
            if (has_comma) output[write++] = ',';
        }

        if (line_end < len) output[write++] = '\n';
        line_start = line_end + (line_end < len ? 1 : 0);
    }

    output[write] = '\0';
    *out_len = write;
    return output;
}

static char *deserialize_json(const char *input, size_t len, size_t *out_len,
                              const char *name) {
    size_t stripped_len = 0;
    char *stripped = strip_json_extensions(input, len, &stripped_len);
    if (!stripped) return NULL;

    size_t without_trailing_len = 0;
    char *without_trailing = remove_trailing_commas(
        stripped, stripped_len, &without_trailing_len
    );
    free(stripped);
    if (!without_trailing) return NULL;

    size_t repaired_len = 0;
    char *repaired = insert_missing_commas(
        without_trailing, without_trailing_len, &repaired_len
    );
    free(without_trailing);
    if (!repaired) return NULL;

    size_t quoted_len = 0;
    char *quoted = quote_unquoted_line_values(repaired, repaired_len, &quoted_len);
    free(repaired);
    if (!quoted) return NULL;

    json_error_t error;
    json_t *root = json_loadb(quoted, quoted_len, JSON_LOAD_FLAGS, &error);

    if (!root) {
        if (strstr(error.text, "real number overflow")) {
            fprintf(stderr,
                    "Preserving out-of-range JSON numbers without reformatting: %s\n",
                    name);
            *out_len = quoted_len;
            return quoted;
        }
        fprintf(stderr, "Invalid JSON in %s at line %d, column %d: %s\n",
                name, error.line, error.column, error.text);
        free(quoted);
        return NULL;
    }
    free(quoted);

    char *output = json_dumps(root, JSON_INDENT(2) | JSON_ENSURE_ASCII);
    json_decref(root);
    if (!output) return NULL;

    *out_len = strlen(output);
    return output;
}

static int is_json_file(const char *name) {
    size_t len = strlen(name);
    return (len >= 5 && strcmp(name + len - 5, ".json") == 0) ||
           (len >= 7 && strcmp(name + len - 7, ".mcmeta") == 0);
}

typedef struct {
    char *name;
    char *contents;
    size_t size;
} PackEntry;

typedef struct {
    PackEntry *items;
    size_t count;
    size_t capacity;
} PackEntries;

static void free_entries(PackEntries *entries) {
    for (size_t i = 0; i < entries->count; i++) {
        free(entries->items[i].name);
        free(entries->items[i].contents);
    }
    free(entries->items);
}

static PackEntry *find_entry(PackEntries *entries, const char *name) {
    for (size_t i = 0; i < entries->count; i++) {
        if (strcmp(entries->items[i].name, name) == 0) return &entries->items[i];
    }
    return NULL;
}

static int add_entry(PackEntries *entries, const char *name,
                     char *contents, size_t size) {
    if (entries->count == entries->capacity) {
        size_t capacity = entries->capacity ? entries->capacity * 2 : 64;
        PackEntry *items = realloc(entries->items, capacity * sizeof(*items));
        if (!items) return -1;
        entries->items = items;
        entries->capacity = capacity;
    }

    size_t name_len = strlen(name);
    char *name_copy = malloc(name_len + 1);
    if (!name_copy) return -1;
    memcpy(name_copy, name, name_len + 1);

    entries->items[entries->count++] = (PackEntry){name_copy, contents, size};
    return 0;
}

/* Merge overlay into base. Values from the later pack have higher priority. */
static json_t *merge_json_values(json_t *base, const json_t *overlay) {
    if (json_is_object(base) && json_is_object(overlay)) {
        const char *key;
        json_t *value;
        json_object_foreach((json_t *)overlay, key, value) {
            json_t *current = json_object_get(base, key);
            if (current) {
                json_t *merged = merge_json_values(current, value);
                if (!merged || json_object_set_new(base, key, merged) != 0) {
                    json_decref(merged);
                    return NULL;
                }
            } else if (json_object_set(base, key, value) != 0) {
                return NULL;
            }
        }
        json_incref(base);
        return base;
    }

    if (json_is_array(base) && json_is_array(overlay)) {
        size_t index;
        json_t *value;
        json_array_foreach((json_t *)overlay, index, value) {
            int duplicate = 0;
            for (size_t i = 0; i < json_array_size(base); i++) {
                if (json_equal(json_array_get(base, i), value)) {
                    duplicate = 1;
                    break;
                }
            }
            if (!duplicate && json_array_append(base, value) != 0) return NULL;
        }
        json_incref(base);
        return base;
    }

    return json_deep_copy(overlay);
}

static int format_number(const json_t *value, json_int_t *number) {
    if (json_is_integer(value)) {
        *number = json_integer_value(value);
        return 1;
    }
    if (json_is_real(value)) {
        *number = (json_int_t)json_real_value(value);
        return 1;
    }
    if (json_is_array(value) && json_array_size(value) > 0) {
        return format_number(json_array_get(value, 0), number);
    }
    return 0;
}

static int pack_bound(const json_t *pack, const char *key, json_int_t *number) {
    if (!json_is_object(pack)) return 0;
    if (format_number(json_object_get(pack, key), number)) return 1;

    json_t *supported = json_object_get(pack, "supported_formats");
    if (json_is_array(supported) && json_array_size(supported) >= 2) {
        size_t index = strcmp(key, "min_format") == 0 ? 0 : 1;
        if (format_number(json_array_get(supported, index), number)) return 1;
    }
    return format_number(json_object_get(pack, "pack_format"), number);
}

static int overlay_minimum(const json_t *entry, json_int_t *minimum) {
    if (format_number(json_object_get(entry, "min_format"), minimum)) return 1;
    json_t *formats = json_object_get(entry, "formats");
    return format_number(json_is_object(formats)
                             ? json_object_get(formats, "min_inclusive")
                             : formats,
                         minimum);
}

static void normalize_overlay_entries(json_t *root) {
    json_t *overlays = json_object_get(root, "overlays");
    json_t *entries = json_is_object(overlays)
                          ? json_object_get(overlays, "entries")
                          : NULL;
    if (!json_is_array(entries)) return;

    size_t index;
    json_t *entry;
    int supports_legacy = 0;
    json_array_foreach(entries, index, entry) {
        json_int_t minimum = 0;
        if (overlay_minimum(entry, &minimum) && minimum <= LAST_LEGACY_FORMAT) {
            supports_legacy = 1;
        }
    }

    json_array_foreach(entries, index, entry) {
        if (!json_is_object(entry)) continue;

        json_t *formats = json_object_get(entry, "formats");
        json_int_t minimum = 0;
        json_int_t maximum = 0;
        int has_min = format_number(json_object_get(entry, "min_format"), &minimum);
        int has_max = format_number(json_object_get(entry, "max_format"), &maximum);

        if (json_is_object(formats)) {
            if (!has_min) {
                has_min = format_number(
                    json_object_get(formats, "min_inclusive"), &minimum
                );
            }
            if (!has_max) {
                has_max = format_number(
                    json_object_get(formats, "max_inclusive"), &maximum
                );
            }
        }

        if (!has_min || !has_max) continue;
        json_object_set_new(entry, "min_format", json_integer(minimum));
        json_object_set_new(entry, "max_format", json_integer(maximum));

        if (!supports_legacy) {
            json_object_del(entry, "formats");
            continue;
        }

        if (!json_is_object(formats)) {
            formats = json_object();
            if (!formats) continue;
            json_object_set_new(entry, "formats", formats);
        }
        json_object_set_new(formats, "min_inclusive", json_integer(minimum));
        json_object_set_new(formats, "max_inclusive", json_integer(maximum));
    }
}

static void normalize_pack_metadata(json_t *merged, const json_t *base,
                                    const json_t *overlay) {
    json_t *merged_pack = json_object_get(merged, "pack");
    json_t *base_pack = json_object_get(base, "pack");
    json_t *overlay_pack = json_object_get(overlay, "pack");
    if (!json_is_object(merged_pack)) return;

    json_int_t base_min, overlay_min, base_max, overlay_max;
    int has_base_min = pack_bound(base_pack, "min_format", &base_min);
    int has_overlay_min = pack_bound(overlay_pack, "min_format", &overlay_min);
    int has_base_max = pack_bound(base_pack, "max_format", &base_max);
    int has_overlay_max = pack_bound(overlay_pack, "max_format", &overlay_max);

    if (has_base_min || has_overlay_min) {
        json_int_t minimum = !has_base_min ? overlay_min
                             : !has_overlay_min ? base_min
                             : base_min < overlay_min ? base_min : overlay_min;
        json_object_set_new(merged_pack, "min_format", json_integer(minimum));
    }
    if (has_base_max || has_overlay_max) {
        json_int_t maximum = !has_base_max ? overlay_max
                             : !has_overlay_max ? base_max
                             : base_max > overlay_max ? base_max : overlay_max;
        json_object_set_new(merged_pack, "max_format", json_integer(maximum));
    }

    json_int_t base_format = 0;
    json_int_t overlay_format = 0;
    int has_base_format = format_number(
        json_is_object(base_pack) ? json_object_get(base_pack, "pack_format") : NULL,
        &base_format
    );
    int has_overlay_format = format_number(
        json_is_object(overlay_pack) ? json_object_get(overlay_pack, "pack_format") : NULL,
        &overlay_format
    );
    json_int_t pack_format = !has_base_format ? overlay_format
                             : !has_overlay_format ? base_format
                             : base_format > overlay_format ? base_format : overlay_format;
    if (has_base_format || has_overlay_format) {
        json_object_set_new(merged_pack, "pack_format", json_integer(pack_format));
    }

    json_t *description = json_is_object(overlay_pack)
                              ? json_object_get(overlay_pack, "description")
                              : NULL;
    if (description) json_object_set(merged_pack, "description", description);

    json_int_t minimum = 0;
    json_int_t maximum = 0;
    if (format_number(json_object_get(merged_pack, "min_format"), &minimum) &&
        format_number(json_object_get(merged_pack, "max_format"), &maximum)) {
        if (minimum > LAST_LEGACY_FORMAT) {
            json_object_del(merged_pack, "supported_formats");
        } else {
            json_object_set_new(merged_pack, "supported_formats",
                                json_pack("[I, I]", minimum, maximum));
        }
    }
    normalize_overlay_entries(merged);
}

static int is_item_definition(const char *name) {
    const char *items = strstr(name, "/items/");
    const char *assets = strncmp(name, "assets/", 7) == 0 ? name : strstr(name, "/assets/");
    return items && assets && !strstr(name, "/models/") && !strstr(name, "/textures/");
}

static json_t *merge_item_definitions(const json_t *base, const json_t *overlay) {
    json_t *merged = json_deep_copy(overlay);
    json_t *base_model = json_object_get(base, "model");
    json_t *parent = merged;
    const char *key = "model";
    json_t *node = json_object_get(merged, key);
    while (json_is_object(json_object_get(node, "fallback"))) {
        parent = node;
        key = "fallback";
        node = json_object_get(node, key);
    }

    if (!base_model || parent == merged ||
        json_object_set_new(parent, key, json_deep_copy(base_model)) != 0) {
        json_decref(merged);
        return NULL;
    }
    return merged;
}

static char *merge_json_documents(const PackEntry *base, const char *overlay,
                                  size_t overlay_size, size_t *out_size,
                                  const char *name) {
    json_error_t error;
    json_t *base_root = json_loadb(base->contents, base->size, JSON_LOAD_FLAGS, &error);
    if (!base_root) return NULL;
    json_t *overlay_root = json_loadb(overlay, overlay_size, JSON_LOAD_FLAGS, &error);
    if (!overlay_root) {
        json_decref(base_root);
        return NULL;
    }

    json_t *metadata_base = strcmp(name, "pack.mcmeta") == 0
                                ? json_deep_copy(base_root)
                                : NULL;
    json_t *merged = is_item_definition(name)
                         ? merge_item_definitions(base_root, overlay_root)
                         : merge_json_values(base_root, overlay_root);
    if (merged && metadata_base) {
        normalize_pack_metadata(merged, metadata_base, overlay_root);
    }
    json_decref(metadata_base);
    json_decref(base_root);
    json_decref(overlay_root);
    if (!merged) return NULL;

    char *output = json_dumps(merged, JSON_INDENT(2) | JSON_ENSURE_ASCII);
    json_decref(merged);
    if (output) *out_size = strlen(output);
    return output;
}

static int load_archive(PackEntries *entries, const char *archive, int merging) {
    int err = 0;
    zip_t *za = zip_open(archive, 0, &err);
    if (!za) {
        fprintf(stderr, "Cannot open ZIP: %s\n", archive);
        return -1;
    }

    int failed = 0;
    zip_int64_t num_entries = zip_get_num_entries(za, 0);
    for (zip_int64_t i = 0; i < num_entries; i++) {
        struct zip_stat st;
        if (zip_stat_index(za, (zip_uint64_t)i, 0, &st) != 0) {
            failed = 1;
            break;
        }

        zip_file_t *zf = zip_fopen_index(za, (zip_uint64_t)i, 0);
        if (!zf) {
            fprintf(stderr, "Cannot read %s from %s\n", st.name, archive);
            failed = 1;
            break;
        }

        char *buf = malloc((size_t)st.size + 1);
        if (!buf) {
            zip_fclose(zf);
            failed = 1;
            break;
        }

        zip_int64_t bytes_read = zip_fread(zf, buf, st.size);
        zip_fclose(zf);
        if (bytes_read < 0 || (zip_uint64_t)bytes_read != st.size) {
            fprintf(stderr, "Cannot fully read %s from %s\n", st.name, archive);
            free(buf);
            failed = 1;
            break;
        }

        char *contents = buf;
        size_t contents_len = (size_t)st.size;
        if (is_json_file(st.name)) {
            contents = deserialize_json(buf, (size_t)st.size, &contents_len, st.name);
            free(buf);
            if (!contents) {
                failed = 1;
                break;
            }
        }

        PackEntry *existing = find_entry(entries, st.name);
        if (!existing) {
            if (add_entry(entries, st.name, contents, contents_len) != 0) {
                free(contents);
                failed = 1;
                break;
            }
            continue;
        }

        if (existing->size == contents_len &&
            memcmp(existing->contents, contents, contents_len) == 0) {
            free(contents);
            continue;
        }

        if (is_json_file(st.name)) {
            size_t merged_size = 0;
            char *merged = merge_json_documents(existing, contents, contents_len,
                                                &merged_size, st.name);
            if (!merged) {
                fprintf(stderr,
                        "Replacing JSON conflict that cannot be merged with later "
                        "pack: %s\n",
                        st.name);
                free(existing->contents);
                existing->contents = contents;
                existing->size = contents_len;
                continue;
            }
            free(contents);
            free(existing->contents);
            existing->contents = merged;
            existing->size = merged_size;
        } else {
            if (merging && st.name[strlen(st.name) - 1] != '/') {
                fprintf(stderr, "Replacing non-JSON conflict with later pack: %s\n",
                        st.name);
            }
            free(existing->contents);
            existing->contents = contents;
            existing->size = contents_len;
        }
    }

    zip_close(za);
    return failed ? -1 : 0;
}

static int write_archive(PackEntries *entries, const char *output_name) {
    int err = 0;
    zip_t *output = zip_open(output_name, ZIP_CREATE | ZIP_TRUNCATE, &err);
    if (!output) {
        fprintf(stderr, "Cannot create output ZIP: %s\n", output_name);
        return -1;
    }

    for (size_t i = 0; i < entries->count; i++) {
        PackEntry *entry = &entries->items[i];
        zip_source_t *source = zip_source_buffer(
            output, entry->contents, entry->size, 0
        );
        if (!source || zip_file_add(output, entry->name, source, ZIP_FL_OVERWRITE) < 0) {
            fprintf(stderr, "Cannot write ZIP entry: %s\n", entry->name);
            if (source) zip_source_free(source);
            zip_discard(output);
            remove(output_name);
            return -1;
        }
    }

    if (zip_close(output) != 0) {
        fprintf(stderr, "Cannot finalize output ZIP: %s\n", output_name);
        remove(output_name);
        return -1;
    }
    return 0;
}

int main(int argc, char *argv[]) {
    int merging = argc >= 2 && strcmp(argv[1], "--merge") == 0;
    if ((!merging && argc != 2) || (merging && argc < 4)) {
        fprintf(stderr,
                "Usage:\n  %s input.zip\n"
                "  %s --merge first.zip second.zip [more.zip ...]\n"
                "  %s --merge --output merged.zip first.zip second.zip "
                "[more.zip ...]\n",
                argv[0], argv[0], argv[0]);
        return 1;
    }
    if (merging && strcmp(argv[2], "--output") == 0 && argc < 6) {
        fprintf(stderr,
                "Usage: %s --merge --output merged.zip first.zip second.zip "
                "[more.zip ...]\n",
                argv[0]);
        return 1;
    }

    char clean_output[512];
    char merge_output[1024];
    const char *output_name;
    int first_input;
    if (merging) {
        if (strcmp(argv[2], "--output") == 0) {
            output_name = argv[3];
            first_input = 4;
        } else {
            first_input = 2;
            size_t input_len = strlen(argv[first_input]);
            size_t stem_len = input_len >= 4 &&
                              strcmp(argv[first_input] + input_len - 4, ".zip") == 0
                                  ? input_len - 4
                                  : input_len;
            if (stem_len + strlen(".merged.zip") >= sizeof(merge_output)) {
                fprintf(stderr, "First input path is too long\n");
                return 1;
            }
            memcpy(merge_output, argv[first_input], stem_len);
            strcpy(merge_output + stem_len, ".merged.zip");
            output_name = merge_output;
        }
    } else {
        snprintf(clean_output, sizeof(clean_output), "%s.cleaned.zip", argv[1]);
        output_name = clean_output;
        first_input = 1;
    }

    for (int i = first_input; i < argc; i++) {
        if (strcmp(output_name, argv[i]) == 0) {
            fprintf(stderr, "Output ZIP must be different from every input ZIP\n");
            return 1;
        }
    }

    PackEntries entries = {0};
    int failed = 0;
    for (int i = first_input; i < argc; i++) {
        if (load_archive(&entries, argv[i], merging) != 0) {
            failed = 1;
            break;
        }
    }

    if (failed || write_archive(&entries, output_name) != 0) {
        free_entries(&entries);
        return 1;
    }

    free_entries(&entries);
    printf("Wrote %s archive: %s\n", merging ? "merged" : "cleaned", output_name);
    return 0;
}
