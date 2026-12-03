/*
 * sharkive.c — Checkpoint cheat manager (Switch)
 *
 * Recreates the cheats feature Checkpoint used to embed, as a script:
 *   - downloads the cheat database (switch.json) from Sharkive's latest release
 *     and lets you update it later from the menu,
 *   - lists your installed games that have cheats,
 *   - resolves the build id (nested in the database, or typed in for a flat one),
 *   - lets you tick the cheats you want (already-enabled ones are pre-checked),
 *   - writes /atmosphere/contents/<TITLEID>/cheats/<BUILDID>.txt for Atmosphere.
 *
 * The database lives at sdmc:/switch/Checkpoint/cheats.json — the same path the
 * old built-in feature used, so an existing hand-made file keeps working. No
 * hash check is done: "Update" always fetches the latest Sharkive build, and
 * you may drop in your own cheats.json instead.
 *
 * Database shapes (uppercase 16-hex title ids):
 *   sharkive switch DB (preferred, carries the build id):
 *     { "<TITLEID>": { "<BUILDID>": { "<cheat name>": ["line", ...] } } }
 *   flat DB (build id asked via keyboard):
 *     { "<TITLEID>": { "<cheat name>": ["line", ...] } }
 *
 * The build id must match the running executable's (first 8 bytes of the main
 * NSO build id, 16 hex chars) or Atmosphere ignores the file.
 */

#include <checkpoint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHEATS_JSON "sdmc:/switch/Checkpoint/cheats.json"
#define CHEATS_TMP  "sdmc:/switch/Checkpoint/cheats.json.tmp"
#define SHARKIVE_URL "https://github.com/FlagBrew/Sharkive/releases/latest/download/switch.json"

char* readWholeFile(char* path)
{
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    int size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        return NULL;
    }

    char* buf = malloc(size + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    int got = fread(buf, 1, size, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

/* Reads and validates the database. Returns a JSON object, or NULL when the
 * file is missing or not a JSON object. */
struct JSON* loadDatabase()
{
    char* data = readWholeFile(CHEATS_JSON);
    if (data == NULL) {
        return NULL;
    }
    struct JSON* root = json_new();
    json_parse(root, data);
    free(data);
    if (!json_is_valid(root) || !json_is_object(root)) {
        json_delete(root);
        script_log("cheats.json이 올바른 치트 데이터베이스가 아님");
        return NULL;
    }
    char line[64];
    sprintf(line, "데이터베이스 불러옴: 타이틀 %d개", json_array_size(root));
    script_log(line);
    return root;
}

/* Fetches the latest switch.json from Sharkive and replaces the local database.
 * The download is validated as a JSON object before it overwrites a file that
 * may already be good, and it is written to a temp file then renamed so a
 * half-finished write never clobbers the database. Returns 1 on success. */
int downloadDatabase()
{
    gui_status("Sharkive에서 치트를 다운로드하는 중...");
    char line[128];
    sprintf(line, "GET %s", SHARKIVE_URL);
    script_log(line);

    char* body = NULL;
    int size   = 0;
    int status = web_get(&body, &size, SHARKIVE_URL);
    sprintf(line, "http %d, %d KB", status, size / 1024);
    script_log(line);

    if (status != 200 || body == NULL || size == 0) {
        char msg[192];
        if (status < 0) {
            sprintf(msg, "다운로드에 실패했습니다 (네트워크 오류 %d).\nWi-Fi 연결을 확인한 뒤 다시 시도하십시오.", status);
        }
        else {
            sprintf(msg, "다운로드에 실패했습니다 (서버 응답 HTTP %d).\n잠시 후 다시 시도하십시오.", status);
        }
        if (body != NULL) {
            free(body);
        }
        script_log(msg);
        gui_message(msg);
        return 0;
    }

    gui_status("받은 파일을 확인하는 중...");
    struct JSON* check = json_new();
    json_parse(check, body);
    int valid = json_is_valid(check) && json_is_object(check);
    json_delete(check);
    if (!valid) {
        free(body);
        script_log("받은 파일이 치트 데이터베이스가 아니어서 기존 파일을 유지함");
        gui_message("받은 파일이 올바른 치트 데이터베이스가 아닙니다.\n기존 데이터베이스를 그대로 유지했습니다.");
        return 0;
    }

    gui_status("SD 카드에 저장하는 중...");
    FILE* f = fopen(CHEATS_TMP, "wb");
    if (f == NULL) {
        free(body);
        gui_message("SD 카드에 쓸 수 없습니다.");
        return 0;
    }
    int wrote = fwrite(body, 1, size, f);
    fclose(f);
    free(body);
    if (wrote != size) {
        remove(CHEATS_TMP);
        script_log("SD 카드에 일부만 기록됨");
        gui_message("쓰기에 실패했습니다 (SD 카드 용량 부족?).\n기존 데이터베이스를 그대로 유지했습니다.");
        return 0;
    }

    remove(CHEATS_JSON);
    if (rename(CHEATS_TMP, CHEATS_JSON) != 0) {
        remove(CHEATS_TMP);
        gui_message("기존 데이터베이스 파일을 교체할 수 없습니다.");
        return 0;
    }
    sprintf(line, "데이터베이스 업데이트 완료 (%d KB 기록)", wrote / 1024);
    script_log(line);
    return 1;
}

/* Marks selected[k] = 1 for every cheat whose "[name]" header appears in an
 * already-written cheat file, so re-running preserves earlier picks. */
void preselectFromExisting(char* outPath, char** names, int count, int* selected)
{
    FILE* f = fopen(outPath, "r");
    if (f == NULL) {
        return;
    }
    char line[512];
    while (fgets(line, 512, f) != NULL) {
        int len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            len = len - 1;
            line[len] = '\0';
        }
        if (len > 1 && line[0] == '[' && line[len - 1] == ']') {
            line[len - 1] = '\0';
            /* drop the leading '[' by shifting in place: picoc rejects
             * pointer arithmetic on an array (`line + 1` = invalid operation) */
            int x;
            for (x = 1; x < len; x++) {
                line[x - 1] = line[x];
            }
            int k;
            for (k = 0; k < count; k++) {
                if (strcmp(names[k], line) == 0) {
                    selected[k] = 1;
                }
            }
        }
    }
    fclose(f);
}

/* Writes the picked cheats to the Atmosphere cheat file. With nothing picked
 * the file is removed so Atmosphere stops loading stale cheats for that game. */
void writeCheatFile(char* outDir, char* outPath, struct JSON* titleCheats, char** cheatNames, int* selected, int count)
{
    gui_status("치트를 기록하는 중...");
    char line[224];
    sprintf(line, "기록 중: %s", outPath);
    script_log(line);

    if (sd_mkdirs(outDir) != 0) {
        script_log("치트 폴더를 만들 수 없음");
        gui_message("/atmosphere/contents 아래에 치트 폴더를 만들 수 없습니다.");
        return;
    }
    FILE* f = fopen(outPath, "w");
    if (f == NULL) {
        script_log("치트 파일을 쓰기용으로 열 수 없음");
        gui_message("치트 파일을 쓰기용으로 열 수 없습니다.");
        return;
    }
    int written = 0;
    int k;
    for (k = 0; k < count; k++) {
        if (selected[k] == 0) {
            continue;
        }
        fprintf(f, "[%s]\n", cheatNames[k]);
        struct JSON* lines = json_object_element(titleCheats, cheatNames[k]);
        int m              = json_array_size(lines);
        int j;
        for (j = 0; j < m; j++) {
            struct JSON* el = json_array_element(lines, j);
            if (json_is_string(el)) {
                char* s = json_get_string(el);
                fprintf(f, "%s\n", s);
                free(s);
            }
        }
        fprintf(f, "\n");
        written = written + 1;
    }
    fclose(f);

    if (written == 0) {
        remove(outPath);
        script_log("선택한 치트가 없어 치트 파일을 삭제함");
        gui_message("이 게임의 치트를 모두 껐습니다.");
        return;
    }
    sprintf(line, "치트 %d/%d개 기록함", written, count);
    script_log(line);

    char msg[224];
    sprintf(msg, "치트 %d개를 저장했습니다.", written);
    gui_message(msg);
}

/* One pass of the apply flow: pick a game, resolve the build id, tick cheats. */
void applyCheats(struct JSON* root)
{
    gui_status("설치된 게임과 대조하는 중...");
    int total    = titles_count();
    char** ids   = malloc(sizeof(char*) * total);
    char** names = malloc(sizeof(char*) * total);
    char* sel    = selected_title();
    int n        = 0;
    int i;
    for (i = 0; i < total; i++) {
        char* id = title_id(i);
        if (json_object_contains(root, id)) {
            /* the Switch catalog repeats a title once per user profile;
             * keep the first occurrence only */
            int dup = 0;
            int d;
            for (d = 0; d < n; d++) {
                if (strcmp(ids[d], id) == 0) {
                    dup = 1;
                }
            }
            if (dup) {
                free(id);
                continue;
            }
            ids[n]   = id;
            names[n] = title_name(i);
            /* offer the game highlighted in Checkpoint first */
            if (n > 0 && sel != NULL && strcmp(id, sel) == 0) {
                char* t  = ids[n];
                ids[n]   = ids[0];
                ids[0]   = t;
                t        = names[n];
                names[n] = names[0];
                names[0] = t;
            }
            n = n + 1;
        }
        else {
            free(id);
        }
    }
    if (sel != NULL) {
        free(sel);
    }

    char line[320];
    sprintf(line, "치트가 있는 타이틀 %d개 (설치된 타이틀 %d개 중)", n, total);
    script_log(line);

    if (n == 0) {
        gui_message("설치된 게임 중 데이터베이스에 치트가 있는 게임이 없습니다.");
        free(ids);
        free(names);
        return;
    }

    int pick = gui_pick_one("게임 선택", names, n);
    if (pick >= 0) {
        sprintf(line, "> %s [%s]", names[pick], ids[pick]);
        script_log(line);
        char* id                = ids[pick];
        struct JSON* titleEntry = json_object_element(root, id);
        int entryCount          = json_array_size(titleEntry);
        if (entryCount == 0) {
            gui_message("데이터베이스에 이 게임의 치트가 없습니다.");
        }
        else {
            /* resolve the build id level. sharkive switch DB nests
             * titleid -> buildid -> cheats; a flat DB goes straight to cheats
             * (values are arrays of lines), so the build id is asked instead. */
            struct JSON* titleCheats;
            char buildId[64];
            char* firstKey    = json_object_key(titleEntry, 0);
            struct JSON* first = json_object_element(titleEntry, firstKey);
            free(firstKey);
            int ok = 1;

            if (json_is_object(first)) {
                int b = 0;
                if (entryCount > 1) {
                    char** buildIds = malloc(sizeof(char*) * entryCount);
                    int q;
                    for (q = 0; q < entryCount; q++) {
                        buildIds[q] = json_object_key(titleEntry, q);
                    }
                    b = gui_pick_one("빌드 ID 선택 (게임 버전과 일치해야 함)", buildIds, entryCount);
                    for (q = 0; q < entryCount; q++) {
                        free(buildIds[q]);
                    }
                    free(buildIds);
                    if (b < 0) {
                        ok = 0;
                    }
                }
                if (ok) {
                    char* key = json_object_key(titleEntry, b);
                    sprintf(buildId, "%s", key);
                    titleCheats = json_object_element(titleEntry, key);
                    free(key);
                    sprintf(line, "  빌드 ID %s (데이터베이스에 %d개)", buildId, entryCount);
                    script_log(line);
                }
            }
            else {
                buildId[0] = '\0';
                gui_keyboard(buildId, "빌드 ID (16자리 16진수)", 33);
                if (strlen(buildId) == 0) {
                    gui_message("빌드 ID가 필요합니다. Atmosphere는 치트 파일 이름을 실행 중인 게임과 대조합니다.");
                    ok = 0;
                }
                titleCheats = titleEntry;
            }

            if (ok) {
                int count = json_array_size(titleCheats);
                if (count == 0) {
                    gui_message("데이터베이스에 이 빌드의 치트가 없습니다.");
                }
                else {
                    char** cheatNames = malloc(sizeof(char*) * count);
                    int* selected     = malloc(sizeof(int) * count);
                    int k;
                    for (k = 0; k < count; k++) {
                        cheatNames[k] = json_object_key(titleCheats, k);
                        selected[k]   = 0;
                    }
                    char outDir[128];
                    char outPath[160];
                    sprintf(outDir, "sdmc:/atmosphere/contents/%s/cheats", id);
                    sprintf(outPath, "%s/%s.txt", outDir, buildId);
                    preselectFromExisting(outPath, cheatNames, count, selected);
                    if (gui_pick_many("치트 선택 (이미 켜진 치트는 체크되어 있음)", cheatNames, count, selected) == 1) {
                        writeCheatFile(outDir, outPath, titleCheats, cheatNames, selected, count);
                    }
                    for (k = 0; k < count; k++) {
                        free(cheatNames[k]);
                    }
                    free(cheatNames);
                    free(selected);
                }
            }
        }
    }

    int j;
    for (j = 0; j < n; j++) {
        free(ids[j]);
        free(names[j]);
    }
    free(ids);
    free(names);
}

int main(int argc, char** argv)
{
    struct JSON* root = loadDatabase();
    if (root == NULL) {
        if (gui_confirm("치트 데이터베이스가 없습니다.\n지금 Sharkive에서 최신 치트를 다운로드하시겠습니까?\n(약 1 MB, Wi-Fi 필요)") == 0) {
            return 0;
        }
        if (!downloadDatabase()) {
            return 1;
        }
        root = loadDatabase();
        if (root == NULL) {
            gui_message("데이터베이스를 다운로드했지만 읽을 수 없습니다.");
            return 1;
        }
    }

    while (1) {
        char* menu[3];
        menu[0]     = "게임에 치트 적용";
        menu[1]     = "치트 데이터베이스 업데이트";
        menu[2]     = "종료";
        int choice = gui_pick_one("Sharkive 치트", menu, 3);

        if (choice < 0 || choice == 2) {
            json_delete(root);
            return 0;
        }
        if (choice == 1) {
            if (downloadDatabase()) {
                json_delete(root);
                root = loadDatabase();
                if (root == NULL) {
                    gui_message("업데이트는 저장했지만 데이터베이스를 다시 불러올 수 없습니다.");
                    return 1;
                }
                gui_message("치트 데이터베이스를 최신 Sharkive 릴리스로 업데이트했습니다.");
            }
            continue;
        }
        applyCheats(root);
    }
}
