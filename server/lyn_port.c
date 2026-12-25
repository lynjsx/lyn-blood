/* What this port has of its own around the server */
#include <stdio.h>
#include <string.h>

extern int lynb_main(int argc, char **argv);
int main(int argc, char **argv) { return lynb_main(argc, argv); }

/* The namespace of the files in a folder: ui/pages is ui.pages */
void lynb_package_of(const char *dir, char *name, size_t cap) {
    const char *b = strstr(dir, "/ui/");
    snprintf(name, cap, "%s", b ? b + 1 : strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir);
    for (char *p = name; *p; p++) if (*p == '/') *p = '.'; else if (*p == '-') *p = '_';
}
