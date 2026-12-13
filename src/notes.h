#pragma once
#include "interface.h"
const char *note_open(const char *path,bool english);
const char *note_save_close(void);
const char *input_name_open(bool english);
const char *input_name_prefill(const char *name,size_t bytes);
const char *input_name_text(void);
bool input_name_composing(void);
void input_name_close(void);
const char *note_rename_begin(const char *path,bool english);
const char *note_rename_commit(char *leaf,size_t cap);
void note_key(char key);
void note_view(PlayerView *v);
void notes_recover(void);
