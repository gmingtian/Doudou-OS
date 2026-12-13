#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char name[256];
    bool folder;
    uint64_t bytes;
} FileEntry;
typedef struct {
    char path[512];
    FileEntry rows[4];
    unsigned total, cursor, top;
    bool accessible;
} FileBrowser;
enum {FILES_ALL,FILES_BOOKS,FILES_UPDATES,FILES_REMOTES,FILES_RECORDINGS,FILES_NOTES,FILES_PLAYLISTS};
void files_open_root(unsigned mode);
void files_refresh(void);
void files_focus(const char *leaf);
int files_delete_start(const char *path);
bool files_delete_result(int *error,bool *changed);
void files_move(int direction);
bool files_parent(void);
bool files_enter(void);
const FileBrowser *files_view(void);
const FileEntry *files_selected(void);
bool files_path(char *out,unsigned size);
