#ifndef SRB2_MODEL7Z_H
#define SRB2_MODEL7Z_H

#include <stddef.h>

typedef struct model7z_s model7z_t;

model7z_t *R_OpenModel7z(const char *path);
void R_CloseModel7z(model7z_t *archive);
size_t R_Model7zCount(const model7z_t *archive);
const char *R_Model7zName(const model7z_t *archive, size_t index);
unsigned char *R_ReadModel7z(model7z_t *archive, size_t index, size_t limit, size_t *size);

#endif
