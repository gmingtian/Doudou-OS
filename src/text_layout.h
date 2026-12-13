#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
enum { TEXT_CELLS=28, TEXT_LOOKAHEAD=TEXT_CELLS*4+2 };
size_t text_glyph(const char *s,size_t size,uint32_t *code);
unsigned text_width(uint32_t code);
size_t text_line(const char *s,size_t size,char *out,unsigned *cells);
