#pragma once
#include <stdbool.h>
#include <stddef.h>
#define BOOK_LINES 4
typedef struct {
    char title[128], lines[BOOK_LINES][96];
    unsigned percent;
    bool first,last;
} BookPage;
bool book_open(const char *path);
bool book_turn(int direction);
bool book_save(void);
void book_close(void);
const BookPage *book_page(void);
