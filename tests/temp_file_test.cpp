// temp_file.h: a temporary file in a folder of our own (hosts with no writable /tmp), gone when closed.
#include "temp_file.h"

#include <cstdio>
#include <cstring>
#include <string>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failed = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), g_failed++)))

static int entries(const std::string& dir) {
    DIR* d = opendir(dir.c_str());
    if (!d) return -1;
    int n = 0;
    while (dirent* e = readdir(d))
        if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) n++;
    closedir(d);
    return n;
}

int main() {
    char base[] = "temp_file_test.XXXXXX";  // in the build folder, not /tmp
    if (!mkdtemp(base)) {
        std::printf("FAIL: no test folder\n");
        return 1;
    }
    const std::string root = base;
    const std::string dir = root + "/tmp";

    // The folder is made, the file is read and written, and nothing of it is left in the folder.
    FILE* f = nx::temp_file_in(dir);
    CHECK(f != nullptr);
    struct stat st{};
    CHECK(stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(entries(dir) == 0);
    if (f) {
        const char text[] = "a virtual file";
        CHECK(std::fwrite(text, 1, sizeof text, f) == sizeof text);
        CHECK(std::fflush(f) == 0);
        CHECK(std::fseek(f, 0, SEEK_SET) == 0);
        char back[sizeof text] = {};
        CHECK(std::fread(back, 1, sizeof back, f) == sizeof back && std::memcmp(back, text, sizeof text) == 0);
        std::fclose(f);
    }

    // Again, with the folder already there; several open at once.
    FILE* a = nx::temp_file_in(dir);
    FILE* b = nx::temp_file_in(dir);
    CHECK(a && b && a != b);
    if (a) std::fclose(a);
    if (b) std::fclose(b);
    CHECK(entries(dir) == 0);

    // No folder to put it in: nullptr, nothing made.
    CHECK(nx::temp_file_in("") == nullptr);
    CHECK(nx::temp_file_in(root + "/missing/tmp") == nullptr);
    CHECK(entries(root) == 1);

    rmdir(dir.c_str());
    rmdir(root.c_str());
    if (g_failed) return 1;
    std::printf("temp_file: ok\n");
    return 0;
}
