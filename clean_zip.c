#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

int is_comment_line(const char *line) {
    while (*line == ' ' || *line == '\t') line++;
    return *line == '#' || (line[0] == '/' && line[1] == '/');
}

int is_empty_line(const char *line) {
    while (*line == ' ' || *line == '\t' || *line == '\r') line++;
    return *line == '\0';
}

char* remove_comments_from_buffer(const char *input, zip_uint64_t len, zip_uint64_t *out_len) {
    char *copy = malloc(len + 1);
    memcpy(copy, input, len);
    copy[len] = '\0';

    char *output = malloc(len + 1);
    output[0] = '\0';

    char *line = strtok(copy, "\n");
    while (line) {
        if (!is_comment_line(line) && !is_empty_line(line)) {
            strcat(output, line);
            strcat(output, "\n");
        }
        line = strtok(NULL, "\n");
    }

    *out_len = strlen(output);
    free(copy);
    return output;
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printf("Usage: %s input.zip\n", argv[0]);
        return 1;
    }

    int err = 0;
    zip_t *za = zip_open(argv[1], 0, &err);
    if (!za) {
        printf("Cannot open ZIP: %s\n", argv[1]);
        return 1;
    }

    char out_name[512];
    snprintf(out_name, sizeof(out_name), "%s.cleaned.zip", argv[1]);

    zip_t *zb = zip_open(out_name, ZIP_CREATE | ZIP_TRUNCATE, &err);
    if (!zb) {
        printf("Cannot create output ZIP\n");
        zip_close(za);
        return 1;
    }

    zip_int64_t num_entries = zip_get_num_entries(za, 0);
    for (zip_uint64_t i = 0; i < num_entries; i++) {
        struct zip_stat st;
        zip_stat_index(za, i, 0, &st);

        zip_file_t *zf = zip_fopen_index(za, i, 0);
        if (!zf) continue;

        char *buf = malloc(st.size);
        zip_fread(zf, buf, st.size);
        zip_fclose(zf);

        zip_source_t *src = NULL;

        if (strstr(st.name, ".json")) {
            zip_uint64_t cleaned_len;
            char *cleaned = remove_comments_from_buffer(buf, st.size, &cleaned_len);
            src = zip_source_buffer(zb, cleaned, cleaned_len, 1);
        } else {
            src = zip_source_buffer(zb, buf, st.size, 1);
        }

        if (src) {
            zip_file_add(zb, st.name, src, ZIP_FL_OVERWRITE);
        } else {
            free(buf);
        }
    }

    zip_close(za);
    zip_close(zb);

    printf("Wrote cleaned archive: %s\n", out_name);
    return 0;
}
